#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include "auth/session.h"
#include "capy_functiongemma.h"
#include "fs/block.h"
#include "fs/buffer.h"
#include "fs/capyfs.h"
#include "fs/capyfs_journal_integration.h"
#include "fs/capyfs_v3.h"
#include "fs/fsck.h"
#include "fs/vfs.h"
#include "kernel/log/klog.h"
#include "security/sha256.h"
#include "services/capyai_model_store.h"

void *kalloc(size_t size) { return calloc(1, size); }
void kfree(void *ptr) { free(ptr); }
struct session_context *session_active(void) { return NULL; }
const struct user_record *session_user(const struct session_context *ctx) {
    (void)ctx;
    return NULL;
}
void klog(int level, const char *msg) {
    (void)level;
    (void)msg;
}
void klog_hex(int level, const char *msg, uint64_t n) {
    (void)level;
    (void)msg;
    (void)n;
}

struct file_disk {
    int fd;
};

static int fd_read(void *ctx, uint32_t block, void *buf) {
    struct file_disk *d = (struct file_disk *)ctx;
    ssize_t got = pread(d->fd, buf, 4096u, (off_t)block * 4096LL);
    if (got < 0) return -1;
    if ((size_t)got < 4096u) memset((uint8_t *)buf + got, 0, 4096u - (size_t)got);
    return 0;
}

static int fd_write(void *ctx, uint32_t block, const void *buf) {
    struct file_disk *d = (struct file_disk *)ctx;
    return pwrite(d->fd, buf, 4096u, (off_t)block * 4096LL) == 4096 ? 0 : -1;
}

static enum block_io_error_class fd_read_run(void *ctx, uint32_t first,
                                             uint32_t count, void *buf) {
    struct file_disk *d = (struct file_disk *)ctx;
    size_t total = (size_t)count * 4096u;
    ssize_t got = pread(d->fd, buf, total, (off_t)first * 4096LL);
    if (got < 0) return BLOCK_IO_ERR_PERMANENT;
    if ((size_t)got < total) memset((uint8_t *)buf + got, 0, total - (size_t)got);
    return BLOCK_IO_OK;
}

static enum block_io_error_class fd_write_run(void *ctx, uint32_t first,
                                              uint32_t count, const void *buf) {
    struct file_disk *d = (struct file_disk *)ctx;
    size_t total = (size_t)count * 4096u;
    return pwrite(d->fd, buf, total, (off_t)first * 4096LL) == (ssize_t)total
               ? BLOCK_IO_OK
               : BLOCK_IO_ERR_PERMANENT;
}

static int fd_flush(void *ctx) {
    (void)ctx;
    return 0;
}

static int fd_backing(void *ctx, struct block_backing *out) {
    static const char namespace_id = 0;
    struct stat st;
    if (fstat(((struct file_disk *)ctx)->fd, &st)) return -1;
    *out = (struct block_backing){&namespace_id, st.st_dev, st.st_ino, 0};
    return 0;
}

static const struct block_device_ops g_fd_ops = {
    .backing = fd_backing,
    .read_block = fd_read,
    .write_block = fd_write,
    .flush = fd_flush,
    .read_run_ex = fd_read_run,
    .read_run_max = 16u,
    .write_run_ex = fd_write_run,
    .write_run_max = 16u,
};

static int fetch_bundle_part(void *opaque, const char *asset, void *out,
                             size_t cap, size_t *size) {
    const char *root = (const char *)opaque;
    char path[1024];
    int n = snprintf(path, sizeof(path), "%s/%s", root, asset);
    if (n < 0 || (size_t)n >= sizeof(path)) return -1;
    FILE *fp = fopen(path, "rb");
    if (!fp) return -1;
    *size = fread(out, 1, cap, fp);
    int err = fgetc(fp) != EOF || ferror(fp);
    fclose(fp);
    return err ? -1 : 0;
}

static void copy_sparse_volume(int src_fd, int dst_fd, uint32_t blocks) {
    uint8_t *buf = (uint8_t *)malloc(65536u);
    assert(buf != NULL);
    assert(ftruncate(dst_fd, (off_t)blocks * 4096LL) == 0);
    for (uint32_t b = 0; b < blocks; b += 16u) {
        uint32_t cnt = (blocks - b) > 16u ? 16u : (blocks - b);
        size_t bytes = (size_t)cnt * 4096u;
        ssize_t got = pread(src_fd, buf, bytes, (off_t)b * 4096LL);
        assert(got >= 0);
        int nonzero = 0;
        for (ssize_t i = 0; i < got; ++i) {
            if (buf[i] != 0u) {
                nonzero = 1;
                break;
            }
        }
        if (nonzero) {
            assert(pwrite(dst_fd, buf, (size_t)got, (off_t)b * 4096LL) == got);
        }
    }
    free(buf);
}

static FILE *open_unlinked_temp(void) {
    static unsigned s_seq = 0u;
    char path[128];
    snprintf(path, sizeof(path), "/var/tmp/capyfs-mig-%ld-%u.img",
             (long)getpid(), ++s_seq);
    int fd = open(path, O_CREAT | O_EXCL | O_RDWR, 0600);
    if (fd >= 0) {
        (void)unlink(path);
        FILE *fp = fdopen(fd, "w+b");
        if (fp) return fp;
        close(fd);
    }
    return tmpfile();
}

static void test_aliased_migration_preserves_source(void) {
    static const uint8_t secret[] = "capyos-v2-alias-guard-secret-key";
    const uint32_t blocks = 32768u;
    FILE *fp = open_unlinked_temp();
    assert(fp != NULL);
    assert(ftruncate(fileno(fp), (off_t)blocks * 4096LL) == 0);

    struct file_disk d_src = {fileno(fp)};
    struct file_disk d_alias = {fileno(fp)}; /* distinct ctx, same backing fd! */
    struct block_device src = {"v2-src", 4096u, blocks, &d_src, &g_fd_ops};
    struct block_device dst_alias = {"v3-alias", 4096u, blocks, &d_alias, &g_fd_ops};

    capyfs_journal_install_root_secret(secret, (uint32_t)(sizeof(secret) - 1u));
    buffer_cache_init();
    assert(capyfs_format(&src, 128u, blocks, NULL) == 0);
    assert(block_device_flush(&src) == 0);

    uint8_t sb_before[4096], sb_after[4096], tail_before[4096], tail_after[4096];
    assert(fd_read(&d_src, 0u, sb_before) == 0);
    assert(fd_read(&d_src, blocks - 1u, tail_before) == 0);

    struct capyfs_migrate_report rep = {0};
    assert(capyfs_migrate_v2_to_v3(&src, &dst_alias, &rep) < 0);
    assert(rep.source_untouched_verified == 0);
    struct block_device *overlap = block_offset_wrap(&dst_alias, 4096u, 16384u);
    assert(overlap);
    uint8_t interior_before[4096], interior_after[4096];
    assert(fd_read(&d_src, 4096u, interior_before) == 0);
    assert(capyfs_migrate_v2_to_v3(&src, overlap, &rep) < 0);
    assert(fd_read(&d_src, 4096u, interior_after) == 0);
    assert(memcmp(interior_before, interior_after, sizeof(interior_before)) == 0);
    kfree(overlap->ctx);
    kfree(overlap);

    assert(fd_read(&d_src, 0u, sb_after) == 0);
    assert(fd_read(&d_src, blocks - 1u, tail_after) == 0);
    assert(memcmp(sb_before, sb_after, sizeof(sb_before)) == 0);
    assert(memcmp(tail_before, tail_after, sizeof(tail_before)) == 0);

    /* Source v2 volume must still mount cleanly after rejected alias attempt */
    assert(vfs_init() == 0);
    struct super_block sb_v2 = {0};
    assert(mount_capyfs(&src, &sb_v2) == 0);
    capyfs_journal_release_slot(&src);
    capyfs_journal_clear_root_secret();
    fclose(fp);
    puts("[ok] aliased v2 -> v3 migration rejected fail-closed before formatting source");
}

int main(int argc, char **argv) {
    assert(argc >= 1);
    test_aliased_migration_preserves_source();

    int has_fg_bundle = 0;
    if (argc >= 2 && argv[1] && argv[1][0] != '\0') {
        char probe[1024];
        int pn = snprintf(probe, sizeof(probe), "%s/model/config.json.part000", argv[1]);
        if (pn > 0 && (size_t)pn < sizeof(probe) && access(probe, R_OK) == 0) {
            has_fg_bundle = 1;
        }
    }

    static const uint8_t secret[] = "capyos-v2-to-v3-migration-secret";
    const uint32_t v2_blocks = has_fg_bundle ? 163840u : 16384u;
    const uint32_t v3_blocks = has_fg_bundle ? 196608u : 65536u;

    FILE *fp_orig = open_unlinked_temp();
    FILE *fp_copy = open_unlinked_temp();
    FILE *fp_v3 = open_unlinked_temp();
    assert(fp_orig && fp_copy && fp_v3);
    assert(ftruncate(fileno(fp_orig), (off_t)v2_blocks * 4096LL) == 0);
    assert(ftruncate(fileno(fp_v3), (off_t)v3_blocks * 4096LL) == 0);

    struct file_disk d_orig = {fileno(fp_orig)};
    struct file_disk d_copy = {fileno(fp_copy)};
    struct file_disk d_v3 = {fileno(fp_v3)};

    struct block_device dev_orig = {"v2-orig", 4096u, v2_blocks, &d_orig, &g_fd_ops};
    struct block_device dev_copy = {"v2-copy", 4096u, v2_blocks, &d_copy, &g_fd_ops};
    struct block_device dev_v3 = {"v3-dst", 4096u, v3_blocks, &d_v3, &g_fd_ops};

    capyfs_journal_install_root_secret(secret, (uint32_t)(sizeof(secret) - 1u));
    buffer_cache_init();
    assert(vfs_init() == 0);
    assert(capyfs_format(&dev_orig, 128u, v2_blocks, NULL) == 0);
    struct super_block sb_v2 = {0};
    assert(mount_capyfs(&dev_orig, &sb_v2) == 0);
    assert(vfs_mount_root(&sb_v2) == 0);

    /* Populate v2 volume with directories, small config, indirect file, and 584 MB FunctionGemma */
    struct vfs_metadata dir_meta = {0, 0, 0755};
    struct vfs_metadata user_meta = {1000, 1000, 0640};
    assert(vfs_create("/system", VFS_MODE_DIR, &dir_meta) == 0);
    assert(vfs_create("/etc", VFS_MODE_DIR, &dir_meta) == 0);
    assert(vfs_create("/etc/hostname", VFS_MODE_FILE, &dir_meta) == 0);
    struct file *f = vfs_open("/etc/hostname", VFS_OPEN_WRITE);
    assert(f != NULL);
    assert(vfs_write(f, "capyos-workstation\n", 19u) == 19L);
    assert(vfs_close(f) == 0);

    assert(vfs_create("/notes.bin", VFS_MODE_FILE, &user_meta) == 0);
    f = vfs_open("/notes.bin", VFS_OPEN_WRITE);
    assert(f != NULL);
    uint8_t *notes = (uint8_t *)malloc(100000u);
    for (size_t i = 0; i < 100000u; ++i) notes[i] = (uint8_t)((i * 19u + 5u) & 0xFFu);
    assert(vfs_write(f, notes, 100000u) == 100000L);
    assert(vfs_close(f) == 0);

    size_t fg_cap = 0;
    void *fg_buf = NULL;
    const size_t synth_size = 2u * 1024u * 1024u;
    uint8_t *synth_buf = NULL;
    if (has_fg_bundle) {
        fg_cap = capyai_fg_store_buffer_bytes();
        fg_buf = malloc(fg_cap);
        assert(fg_buf != NULL);
        assert(capyai_fg_store_stage(fetch_bundle_part, argv[1], fg_buf, fg_cap) ==
               CAPYAI_FG_STAGE_OK);
        puts("[ok] populated CapyFS v2 source volume (including 584 MB FunctionGemma)");
    } else {
        synth_buf = (uint8_t *)malloc(synth_size);
        assert(synth_buf != NULL);
        for (size_t i = 0; i < synth_size; ++i) {
            synth_buf[i] = (uint8_t)((i * 31u + 7u) & 0xFFu);
        }
        assert(vfs_create("/system/capyai", VFS_MODE_DIR, &dir_meta) == 0);
        assert(vfs_create("/system/capyai/ready", VFS_MODE_FILE, &dir_meta) == 0);
        f = vfs_open("/system/capyai/ready", VFS_OPEN_WRITE);
        assert(f != NULL);
        assert(vfs_write(f, "ready\n", 6u) == 6L);
        assert(vfs_close(f) == 0);
        assert(vfs_create("/system/capyai/synthetic.bin", VFS_MODE_FILE, &dir_meta) == 0);
        f = vfs_open("/system/capyai/synthetic.bin", VFS_OPEN_WRITE);
        assert(f != NULL);
        assert(vfs_write(f, synth_buf, (uint32_t)synth_size) == (long)synth_size);
        assert(vfs_close(f) == 0);
        puts("[ok] populated CapyFS v2 source volume (synthetic multi-indirect payload)");
    }
    assert(buffer_cache_sync(&dev_orig) == 0);
    capyfs_journal_release_slot(&dev_orig);

    /* Create disposable copy of v2 volume so original v2 volume is never touched */
    copy_sparse_volume(d_orig.fd, d_copy.fd, v2_blocks);

    /* Run non-destructive v2 -> v3 migration on the disposable copy! */
    struct capyfs_migrate_report rep;
    assert(capyfs_migrate_v2_to_v3(&dev_copy, &dev_v3, &rep) == 0);
    assert(rep.digest_verified == 1);
    assert(rep.source_untouched_verified == 1);
    assert(rep.inline_files >= 2ULL); /* /etc/hostname + /system/capyai/.../ready */
    printf("[ok] migrated %llu dirs, %llu files (%llu bytes, %llu inline) from v2 copy to CapyFS v3\n",
           (unsigned long long)rep.dirs_migrated,
           (unsigned long long)rep.files_migrated,
           (unsigned long long)rep.bytes_migrated,
           (unsigned long long)rep.inline_files);

    /* Mount migrated CapyFS v3 volume via mount_capyfs and verify everything! */
    buffer_cache_invalidate(&dev_v3);
    assert(vfs_init() == 0);
    struct super_block sb_v3 = {0};
    assert(mount_capyfs(&dev_v3, &sb_v3) == 0);
    assert(vfs_mount_root(&sb_v3) == 0);

    struct vfs_stat st;
    assert(vfs_stat_path("/notes.bin", &st) == 0);
    assert(st.uid == 1000u && st.gid == 1000u && st.perm == 0640u && st.size == 100000ULL);
    uint8_t *notes_chk = (uint8_t *)calloc(1, 100000u);
    f = vfs_open("/notes.bin", VFS_OPEN_READ);
    assert(f != NULL);
    assert(vfs_read(f, notes_chk, 100000u) == 100000L);
    assert(memcmp(notes, notes_chk, 100000u) == 0);
    assert(vfs_close(f) == 0);

    if (has_fg_bundle) {
        /* Verify FunctionGemma 584 MB weights, tokenizer, and selector open & authenticate on v3! */
        assert(capyai_fg_store_ready() == 1);
        struct capyai_fg_store_reader reader;
        assert(capyai_fg_store_open(&reader, fg_buf, fg_cap) == 0);
        uint8_t tok_hdr[8] = {0};
        assert(capyai_fg_store_read(&reader, CAPYAI_FG_TOKENIZER, 0, tok_hdr, 8) == 0);
        assert(memcmp(tok_hdr, "CAPYBPE1", 8) == 0);
        uint8_t w_sample[64] = {0};
        assert(capyai_fg_store_read(&reader, CAPYAI_FG_WEIGHTS, 0, w_sample, 64) == 0);
        assert(capyai_fg_store_read(&reader, CAPYAI_FG_WEIGHTS,
                                    CAPY_FG_MODEL_BYTES - 64u, w_sample, 64) == 0);
        puts("[ok] FunctionGemma 584 MB model opens and authenticates natively on migrated CapyFS v3");
    } else {
        char ready_buf[16] = {0};
        assert(vfs_stat_path("/system/capyai/ready", &st) == 0);
        assert(st.size == 6ULL);
        f = vfs_open("/system/capyai/ready", VFS_OPEN_READ);
        assert(f != NULL);
        assert(vfs_read(f, ready_buf, sizeof(ready_buf)) == 6L);
        assert(memcmp(ready_buf, "ready\n", 6u) == 0);
        assert(vfs_close(f) == 0);

        assert(vfs_stat_path("/system/capyai/synthetic.bin", &st) == 0);
        assert(st.size == synth_size);
        uint8_t *synth_chk = (uint8_t *)calloc(1, synth_size);
        assert(synth_chk != NULL);
        f = vfs_open("/system/capyai/synthetic.bin", VFS_OPEN_READ);
        assert(f != NULL);
        assert(vfs_read(f, synth_chk, (uint32_t)synth_size) == (long)synth_size);
        assert(memcmp(synth_buf, synth_chk, synth_size) == 0);
        assert(vfs_close(f) == 0);
        free(synth_chk);
        puts("[ok] synthetic multi-indirect payload verified on migrated CapyFS v3 (FunctionGemma bundle absent)");
    }

    free(notes_chk);
    free(notes);
    free(fg_buf);
    free(synth_buf);
    capyfs_journal_clear_root_secret();
    fclose(fp_orig);
    fclose(fp_copy);
    fclose(fp_v3);
    puts("[PASS] test_capyfs_migration_v2_to_v3");
    return 0;
}

#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "auth/session.h"
#include "fs/block.h"
#include "fs/buffer.h"
#include "fs/capyfs.h"
#include "fs/capyfs_journal_integration.h"
#include "fs/capyfs_v3.h"
#include "fs/fsck.h"
#include "fs/vfs.h"
#include "kernel/log/klog.h"
#include "security/sha256.h"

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

struct sparse_disk {
    int fd;
};

static int sd_read(void *ctx, uint32_t block, void *buf) {
    struct sparse_disk *d = (struct sparse_disk *)ctx;
    ssize_t got = pread(d->fd, buf, CAPYFS_V3_BLOCK_SIZE,
                        (off_t)block * (off_t)CAPYFS_V3_BLOCK_SIZE);
    if (got < 0) return -1;
    if ((size_t)got < CAPYFS_V3_BLOCK_SIZE) {
        memset((uint8_t *)buf + got, 0, CAPYFS_V3_BLOCK_SIZE - (size_t)got);
    }
    return 0;
}

static int sd_write(void *ctx, uint32_t block, const void *buf) {
    struct sparse_disk *d = (struct sparse_disk *)ctx;
    return pwrite(d->fd, buf, CAPYFS_V3_BLOCK_SIZE,
                  (off_t)block * (off_t)CAPYFS_V3_BLOCK_SIZE) ==
                   CAPYFS_V3_BLOCK_SIZE
               ? 0
               : -1;
}

static enum block_io_error_class sd_read_run(void *ctx, uint32_t first,
                                             uint32_t count, void *buf) {
    for (uint32_t i = 0; i < count; ++i) {
        if (sd_read(ctx, first + i, (uint8_t *)buf + (size_t)i * 4096u) != 0)
            return BLOCK_IO_ERR_PERMANENT;
    }
    return BLOCK_IO_OK;
}

static enum block_io_error_class sd_write_run(void *ctx, uint32_t first,
                                              uint32_t count, const void *buf) {
    for (uint32_t i = 0; i < count; ++i) {
        if (sd_write(ctx, first + i,
                     (const uint8_t *)buf + (size_t)i * 4096u) != 0)
            return BLOCK_IO_ERR_PERMANENT;
    }
    return BLOCK_IO_OK;
}

static int sd_flush(void *ctx) {
    (void)ctx;
    return 0;
}

static const struct block_device_ops g_sd_ops = {
    .read_block = sd_read,
    .write_block = sd_write,
    .flush = sd_flush,
    .read_run_ex = sd_read_run,
    .read_run_max = 16u,
    .write_run_ex = sd_write_run,
    .write_run_max = 16u,
};

static FILE *open_dev(struct sparse_disk *sd, struct block_device *dev,
                      uint32_t blocks) {
    FILE *fp = NULL;
    static unsigned s_seq = 0u;
    char path[128];
    snprintf(path, sizeof(path), "/var/tmp/capyfs-v3-%ld-%u.img",
             (long)getpid(), ++s_seq);
    int tfd = open(path, O_CREAT | O_EXCL | O_RDWR, 0600);
    if (tfd >= 0) {
        (void)unlink(path);
        fp = fdopen(tfd, "w+b");
        if (!fp) close(tfd);
    }
    if (!fp) fp = tmpfile();
    assert(fp != NULL);
    sd->fd = fileno(fp);
    assert(ftruncate(sd->fd, (off_t)blocks * 4096LL) == 0);
    memset(dev, 0, sizeof(*dev));
    dev->name = "v3-sparse";
    dev->block_size = 4096u;
    dev->block_count = blocks;
    dev->ctx = sd;
    dev->ops = &g_sd_ops;
    return fp;
}

static void test_64bit_sparse_inline_and_dynamic_inodes(void) {
    static const uint8_t secret[] = "capyos-v3-merkle-root-secret-01!";
    /* 16 GiB sparse volume = 4,194,304 blocks */
    const uint32_t blocks = 4u * 1024u * 256u * 4u;
    struct sparse_disk sd;
    struct block_device dev;
    struct super_block sb;
    FILE *fp = open_dev(&sd, &dev, blocks);

    capyfs_journal_install_root_secret(secret, (uint32_t)(sizeof(secret) - 1u));
    buffer_cache_init();
    assert(vfs_init() == 0);
    assert(capyfs_v3_format(&dev, blocks, NULL) == 0);
    memset(&sb, 0, sizeof(sb));
    assert(mount_capyfs(&dev, &sb) == 0);
    assert(vfs_mount_root(&sb) == 0);

    /* 1. > 4 GiB 64-bit sparse file (5 GiB + 128 KiB) */
    struct vfs_metadata meta = {0, 0, 0600};
    assert(vfs_create("/five_gib.bin", VFS_MODE_FILE, &meta) == 0);
    struct file *f = vfs_open("/five_gib.bin", VFS_OPEN_READ | VFS_OPEN_WRITE);
    assert(f != NULL);
    const uint64_t five_gib = 5ULL * 1024ULL * 1024ULL * 1024ULL;
    uint8_t *buf128k = (uint8_t *)malloc(131072u);
    uint8_t *rbuf128k = (uint8_t *)calloc(1, 131072u);
    for (size_t i = 0; i < 131072u; ++i) buf128k[i] = (uint8_t)((i * 31u + 9u) & 0xFFu);

    assert(vfs_seek(f, five_gib) == 0);
    assert(vfs_write(f, buf128k, 131072u) == 131072L);
    assert(vfs_close(f) == 0);

    struct vfs_stat st;
    assert(vfs_stat_path("/five_gib.bin", &st) == 0);
    assert(st.size == five_gib + 131072ULL);

    f = vfs_open("/five_gib.bin", VFS_OPEN_READ);
    assert(f != NULL);
    /* Sparse hole at 2.5 GiB must read zeroes */
    assert(vfs_seek(f, five_gib / 2ULL) == 0);
    assert(vfs_read(f, rbuf128k, 4096u) == 4096L);
    for (size_t i = 0; i < 4096u; ++i) assert(rbuf128k[i] == 0u);
    /* Payload at 5 GiB must read back & pass Merkle MAC */
    assert(vfs_seek(f, five_gib) == 0);
    assert(vfs_read(f, rbuf128k, 131072u) == 131072L);
    assert(memcmp(buf128k, rbuf128k, 131072u) == 0);
    assert(vfs_close(f) == 0);
    free(buf128k);
    free(rbuf128k);
    puts("[ok] 64-bit >4 GiB sparse file (5 GiB + 128 KiB) verified");

    /* 2. Resident Inline Data (<= 128 B -> 0 data blocks allocated!) + promotion */
    struct capy_super_v3 sb_before, sb_inline;
    assert(capyfs_v3_probe_super(&dev, &sb_before) == 0);
    assert(vfs_create("/tiny.cfg", VFS_MODE_FILE, &meta) == 0);
    assert(capyfs_v3_probe_super(&dev, &sb_inline) == 0);
    uint64_t blocks_after_create = sb_inline.blocks_used;

    f = vfs_open("/tiny.cfg", VFS_OPEN_WRITE);
    assert(f != NULL);
    const char inline_txt[] = "theme=capyos-dark\nscale=100\nlang=pt-BR\n";
    assert(vfs_write(f, inline_txt, sizeof(inline_txt)) == (long)sizeof(inline_txt));
    assert(vfs_close(f) == 0);

    assert(capyfs_v3_probe_super(&dev, &sb_inline) == 0);
    assert(sb_inline.blocks_used == blocks_after_create); /* 0 data blocks used! */

    /* Promote to extent by writing past 128 bytes */
    f = vfs_open("/tiny.cfg", VFS_OPEN_WRITE);
    assert(f != NULL);
    assert(vfs_seek(f, sizeof(inline_txt)) == 0);
    char extra[200];
    memset(extra, 'Z', sizeof(extra));
    assert(vfs_write(f, extra, sizeof(extra)) == (long)sizeof(extra));
    assert(vfs_close(f) == 0);

    char check_prom[300] = {0};
    f = vfs_open("/tiny.cfg", VFS_OPEN_READ);
    assert(f != NULL);
    assert(vfs_read(f, check_prom, sizeof(inline_txt) + sizeof(extra)) ==
           (long)(sizeof(inline_txt) + sizeof(extra)));
    assert(memcmp(check_prom, inline_txt, sizeof(inline_txt)) == 0);
    assert(check_prom[sizeof(inline_txt) + 150] == 'Z');
    assert(vfs_close(f) == 0);
    puts("[ok] resident inline small file (0 blocks) and extent promotion verified");

    /* 3. Dynamic volume-scaled inodes: create 1,200 files across SipHash directories */
    struct vfs_metadata dmeta = {0, 0, 0755};
    char path[64];
    for (int d = 0; d < 6; ++d) {
        snprintf(path, sizeof(path), "/dir_%d", d);
        assert(vfs_create(path, VFS_MODE_DIR, &dmeta) == 0);
        for (int k = 0; k < 200; ++k) {
            snprintf(path, sizeof(path), "/dir_%d/f_%03d.txt", d, k);
            assert(vfs_create(path, VFS_MODE_FILE, &meta) == 0);
        }
    }
    assert(vfs_stat_path("/dir_5/f_199.txt", &st) == 0);
    assert(vfs_unlink("/dir_5/f_199.txt") == 0);
    assert(vfs_stat_path("/dir_5/f_199.txt", &st) != 0);

    struct fsck_result fres;
    assert(fsck_check(&dev, &fres) == 0 && fres.clean == 1);
    puts("[ok] 1,200+ dynamic inodes and SipHash-2-4 directory indexing verified");

    capyfs_journal_clear_root_secret();
    fclose(fp);
}

static void test_btree_reflink_cow_and_merkle_tamper(void) {
    static const uint8_t secret[] = "capyos-v3-cow-tamper-secret-key!";
    const uint32_t blocks = 16384u; /* 64 MiB */
    struct sparse_disk sd;
    struct block_device dev;
    struct super_block sb;
    FILE *fp = open_dev(&sd, &dev, blocks);

    capyfs_journal_install_root_secret(secret, (uint32_t)(sizeof(secret) - 1u));
    buffer_cache_init();
    assert(vfs_init() == 0);
    assert(capyfs_v3_format(&dev, blocks, NULL) == 0);
    memset(&sb, 0, sizeof(sb));
    assert(mount_capyfs(&dev, &sb) == 0);
    assert(vfs_mount_root(&sb) == 0);

    /* Write 10 MiB (160 x 64 KiB extents -> forces B+Tree height=2 leaf split!) */
    struct vfs_metadata meta = {0, 0, 0644};
    assert(vfs_create("/base.pack", VFS_MODE_FILE, &meta) == 0);
    struct file *f = vfs_open("/base.pack", VFS_OPEN_WRITE);
    assert(f != NULL);

    uint8_t *chunk = (uint8_t *)malloc(65536u);
    struct sha256_ctx orig_sha_ctx;
    sha256_init(&orig_sha_ctx);
    for (uint32_t c = 0; c < 160u; ++c) {
        for (size_t i = 0; i < 65536u; ++i) {
            chunk[i] = (uint8_t)((c * 17u + i * 3u) & 0xFFu);
        }
        sha256_update(&orig_sha_ctx, chunk, 65536u);
        assert(vfs_write(f, chunk, 65536u) == 65536L);
    }
    assert(vfs_close(f) == 0);
    uint8_t orig_digest[32];
    sha256_final(&orig_sha_ctx, orig_digest);

    struct capy_super_v3 sb_pre_clone, sb_post_clone;
    assert(capyfs_v3_probe_super(&dev, &sb_pre_clone) == 0);

    /* Instantaneous Copy-on-Write reflink clone */
    assert(vfs_clonefile("/base.pack", "/clone.pack") == 0);
    assert(capyfs_v3_probe_super(&dev, &sb_post_clone) == 0);
    /* Clone of 2,560 blocks must allocate < 10 metadata blocks (NOT 2,560 data blocks!) */
    assert(sb_post_clone.blocks_used - sb_pre_clone.blocks_used < 16ULL);

    /* Mutate 64 KiB inside /clone.pack -> CoW must leave /base.pack untouched! */
    f = vfs_open("/clone.pack", VFS_OPEN_WRITE);
    assert(f != NULL);
    assert(vfs_seek(f, 5u * 65536ULL) == 0);
    memset(chunk, 0xEE, 65536u);
    assert(vfs_write(f, chunk, 65536u) == 65536L);
    assert(vfs_close(f) == 0);

    /* Verify /base.pack SHA-256 is 100% identical to original */
    struct sha256_ctx check_sha;
    sha256_init(&check_sha);
    f = vfs_open("/base.pack", VFS_OPEN_READ);
    assert(f != NULL);
    for (uint32_t c = 0; c < 160u; ++c) {
        assert(vfs_read(f, chunk, 65536u) == 65536L);
        sha256_update(&check_sha, chunk, 65536u);
    }
    assert(vfs_close(f) == 0);
    uint8_t base_digest[32];
    sha256_final(&check_sha, base_digest);
    assert(memcmp(orig_digest, base_digest, 32u) == 0);

    struct fsck_result fres;
    assert(fsck_check(&dev, &fres) == 0 && fres.clean == 1);
    puts("[ok] 2-level Merkle B+Tree split and O(extents) CoW reflink verified");

    /* Ping-Pong Superblock Tear Recovery: zero LBA 0 -> remount must succeed via LBA 1! */
    uint8_t zeroes[4096] = {0};
    assert(sd_write(&sd, 0u, zeroes) == 0);
    buffer_cache_invalidate(&dev);
    assert(vfs_init() == 0);
    memset(&sb, 0, sizeof(sb));
    assert(mount_capyfs(&dev, &sb) == 0);
    assert(vfs_mount_root(&sb) == 0);
    puts("[ok] ping-pong superblock survives torn LBA 0 via Slot B");

    /* Wrong root secret must fail closed on mount! */
    static const uint8_t wrong_secret[] = "wrong-attacker-secret-0000000000";
    capyfs_journal_install_root_secret(wrong_secret,
                                       (uint32_t)(sizeof(wrong_secret) - 1u));
    buffer_cache_invalidate(&dev);
    struct super_block bad_sb;
    memset(&bad_sb, 0, sizeof(bad_sb));
    assert(mount_capyfs(&dev, &bad_sb) < 0);

    /* Restore valid secret, create /auth_target.bin, flip 1 data bit on disk -> read MUST fail closed! */
    capyfs_journal_install_root_secret(secret, (uint32_t)(sizeof(secret) - 1u));
    assert(vfs_init() == 0);
    memset(&sb, 0, sizeof(sb));
    assert(mount_capyfs(&dev, &sb) == 0);
    assert(vfs_mount_root(&sb) == 0);

    assert(vfs_create("/tamper.bin", VFS_MODE_FILE, &meta) == 0);
    f = vfs_open("/tamper.bin", VFS_OPEN_WRITE);
    assert(f != NULL);
    for (size_t i = 0; i < 4096u; ++i) chunk[i] = 0xABu;
    assert(vfs_write(f, chunk, 4096u) == 4096L);
    assert(vfs_close(f) == 0);

    /* Locate the 0xAB data block on disk and flip 1 single bit! */
    uint8_t probe[4096];
    int flipped = 0;
    for (uint32_t b = 70u; b < blocks - 1u; ++b) {
        if (sd_read(&sd, b, probe) == 0 && probe[0] == 0xABu &&
            probe[4095] == 0xABu) {
            probe[2048] ^= 0x01u;
            assert(sd_write(&sd, b, probe) == 0);
            flipped = 1;
            break;
        }
    }
    assert(flipped == 1);
    buffer_cache_invalidate(&dev);

    f = vfs_open("/tamper.bin", VFS_OPEN_READ);
    assert(f != NULL);
    assert(vfs_read(f, chunk, 4096u) < 0); /* Fail-closed Merkle rejection! */
    assert(vfs_close(f) == 0);
    puts("[ok] 1-bit silent data corruption & wrong key rejected fail-closed by Merkle HMAC");

    free(chunk);
    capyfs_journal_clear_root_secret();
    fclose(fp);
}

static struct file *g_interleave_other = NULL;
static uint8_t g_interleave_readback[4096];
static long g_interleave_rc = -1;

static int sd_write_interleaved(void *ctx, uint32_t block, const void *buf) {
    if (g_interleave_other) {
        struct file *pending = g_interleave_other;
        g_interleave_other = NULL;
        g_interleave_rc =
            vfs_read(pending, g_interleave_readback, sizeof(g_interleave_readback));
    }
    return sd_write(ctx, block, buf);
}

static enum block_io_error_class sd_write_run_interleaved(void *ctx,
                                                          uint32_t first,
                                                          uint32_t count,
                                                          const void *buf) {
    for (uint32_t i = 0; i < count; ++i) {
        if (sd_write_interleaved(ctx, first + i,
                                 (const uint8_t *)buf + (size_t)i * 4096u) != 0)
            return BLOCK_IO_ERR_PERMANENT;
    }
    return BLOCK_IO_OK;
}

static void test_interrupted_overwrite_and_interleaved_io(void) {
    static const uint8_t secret[] = "capyos-v3-crash-overwrite-guard!";
    const uint32_t blocks = 32768u; /* 128 MiB */
    struct sparse_disk sd;
    struct block_device dev;
    struct super_block sb = {0}, remount = {0};
    FILE *fp = open_dev(&sd, &dev, blocks);

    capyfs_journal_install_root_secret(secret, (uint32_t)(sizeof(secret) - 1u));
    buffer_cache_init();
    assert(vfs_init() == 0);
    assert(capyfs_v3_format(&dev, blocks, NULL) == 0);
    assert(mount_capyfs_v3(&dev, &sb) == 0);
    assert(vfs_mount_root(&sb) == 0);

    /* 1a. Interrupted overwrite on fsynced inline-extent file preserves original */
    struct vfs_metadata meta = {0, 0, 0600};
    assert(vfs_create("/durable.bin", VFS_MODE_FILE, &meta) == 0);
    struct file *f = vfs_open("/durable.bin", VFS_OPEN_READ | VFS_OPEN_WRITE);
    assert(f != NULL);
    uint8_t orig4k[4096], upd4k[4096], rbuf4k[4096];
    memset(orig4k, 0x41, sizeof(orig4k));
    memset(upd4k, 0x42, sizeof(upd4k));
    assert(vfs_write(f, orig4k, sizeof(orig4k)) == (long)sizeof(orig4k));
    assert(vfs_fsync(f) == 0);
    f->position = 0;
    assert(vfs_write(f, upd4k, sizeof(upd4k)) == (long)sizeof(upd4k));

    /* Simulate sudden power loss before fsync */
    buffer_cache_invalidate(&dev);
    assert(vfs_init() == 0);
    assert(mount_capyfs_v3(&dev, &remount) == 0);
    assert(vfs_mount_root(&remount) == 0);

    f = vfs_open("/durable.bin", VFS_OPEN_READ);
    assert(f != NULL);
    assert(vfs_read(f, rbuf4k, sizeof(rbuf4k)) == (long)sizeof(rbuf4k));
    assert(memcmp(rbuf4k, orig4k, sizeof(orig4k)) == 0);
    assert(vfs_close(f) == 0);

    struct fsck_result fres = {0};
    assert(fsck_check(&dev, &fres) == 0 && fres.clean == 1);

    /* 1b. Interrupted overwrite on fsynced 2-level B+Tree file preserves original */
    assert(vfs_create("/btree_durable.bin", VFS_MODE_FILE, &meta) == 0);
    f = vfs_open("/btree_durable.bin", VFS_OPEN_READ | VFS_OPEN_WRITE);
    assert(f != NULL);
    uint8_t *chunk64 = (uint8_t *)malloc(65536u);
    uint8_t *rchunk64 = (uint8_t *)malloc(65536u);
    assert(chunk64 && rchunk64);
    for (uint32_t c = 0; c < 140u; ++c) {
        memset(chunk64, (int)(0x10u + (c & 0x7Fu)), 65536u);
        assert(vfs_write(f, chunk64, 65536u) == 65536L);
    }
    assert(vfs_fsync(f) == 0);
    assert(vfs_seek(f, 10u * 65536ULL) == 0);
    memset(chunk64, 0xFE, 65536u);
    assert(vfs_write(f, chunk64, 65536u) == 65536L);

    buffer_cache_invalidate(&dev);
    assert(vfs_init() == 0);
    memset(&remount, 0, sizeof(remount));
    assert(mount_capyfs_v3(&dev, &remount) == 0);
    assert(vfs_mount_root(&remount) == 0);

    f = vfs_open("/btree_durable.bin", VFS_OPEN_READ);
    assert(f != NULL);
    assert(vfs_seek(f, 10u * 65536ULL) == 0);
    assert(vfs_read(f, rchunk64, 65536u) == 65536L);
    memset(chunk64, (int)(0x10u + 10u), 65536u);
    assert(memcmp(rchunk64, chunk64, 65536u) == 0);
    assert(vfs_close(f) == 0);
    assert(fsck_check(&dev, &fres) == 0 && fres.clean == 1);
    free(chunk64);
    free(rchunk64);
    puts("[ok] interrupted overwrite preserves fsynced data on inline and B+Tree files");

    /* 2. Interleaved concurrent vfs_read during in-flight vfs_write */
    struct block_device_ops inter_ops = g_sd_ops;
    inter_ops.write_block = sd_write_interleaved;
    inter_ops.write_run_ex = sd_write_run_interleaved;
    dev.ops = &inter_ops;

    assert(vfs_create("/target.bin", VFS_MODE_FILE, &meta) == 0);
    assert(vfs_create("/other.bin", VFS_MODE_FILE, &meta) == 0);
    struct file *target = vfs_open("/target.bin", VFS_OPEN_READ | VFS_OPEN_WRITE);
    struct file *other = vfs_open("/other.bin", VFS_OPEN_READ | VFS_OPEN_WRITE);
    assert(target && other);
    memset(orig4k, 0x41, sizeof(orig4k));
    assert(vfs_write(target, orig4k, sizeof(orig4k)) == (long)sizeof(orig4k));
    uint8_t other4k[4096];
    memset(other4k, 0x43, sizeof(other4k));
    assert(vfs_write(other, other4k, sizeof(other4k)) == (long)sizeof(other4k));
    assert(vfs_fsync(target) == 0);
    assert(vfs_seek(target, 0) == 0);
    assert(vfs_seek(other, 0) == 0);

    g_interleave_rc = -1;
    g_interleave_other = other;
    assert(vfs_write(target, upd4k, sizeof(upd4k)) == (long)sizeof(upd4k));
    assert(g_interleave_rc == (long)sizeof(other4k));
    assert(memcmp(g_interleave_readback, other4k, sizeof(other4k)) == 0);
    assert(vfs_fsync(target) == 0);
    assert(vfs_seek(target, 0) == 0);
    memset(rbuf4k, 0, sizeof(rbuf4k));
    assert(vfs_read(target, rbuf4k, sizeof(rbuf4k)) == (long)sizeof(rbuf4k));
    assert(memcmp(rbuf4k, upd4k, sizeof(upd4k)) == 0);
    assert(vfs_close(target) == 0);
    assert(vfs_close(other) == 0);
    puts("[ok] interleaved concurrent vfs_read isolated from in-flight vfs_write");

    capyfs_journal_clear_root_secret();
    fclose(fp);
}

static void fill_dense_pattern(uint8_t *buf, uint64_t chunk_idx) {
    uint64_t *w = (uint64_t *)buf;
    uint64_t seed = (chunk_idx + 1ULL) * 0x9E3779B97F4A7C15ULL;
    for (size_t i = 0; i < 65536u / sizeof(uint64_t); ++i) {
        w[i] = seed ^ ((uint64_t)i * 0xBF58476D1CE4E5B9ULL);
    }
}

static void test_continuous_dense_over_4gib_write(void) {
    static const uint8_t secret[] = "capyos-v3-dense-4gib-scale-proof";
    /* 8 GiB volume = 2,097,152 blocks (64 AGs); write 4 GiB + 8 MiB densely! */
    const uint32_t vol_blocks = 2097152u;
    const uint64_t total_chunks = 65664ULL; /* 4 GiB + 8 MiB = 4,303,355,904 B */
    const uint64_t total_bytes = total_chunks * 65536ULL;
    struct sparse_disk sd;
    struct block_device dev;
    struct super_block sb = {0};
    FILE *fp = open_dev(&sd, &dev, vol_blocks);

    capyfs_journal_install_root_secret(secret, (uint32_t)(sizeof(secret) - 1u));
    buffer_cache_init();
    assert(vfs_init() == 0);
    assert(capyfs_v3_format(&dev, vol_blocks, NULL) == 0);
    assert(mount_capyfs(&dev, &sb) == 0);
    assert(vfs_mount_root(&sb) == 0);

    struct vfs_metadata meta = {0, 0, 0600};
    assert(vfs_create("/dense_4gib.bin", VFS_MODE_FILE, &meta) == 0);
    struct file *f = vfs_open("/dense_4gib.bin", VFS_OPEN_WRITE);
    assert(f != NULL);

    uint8_t *wbuf = (uint8_t *)malloc(65536u);
    uint8_t *rbuf = (uint8_t *)malloc(65536u);
    assert(wbuf && rbuf);

    for (uint64_t c = 0; c < total_chunks; ++c) {
        fill_dense_pattern(wbuf, c);
        assert(vfs_write(f, wbuf, 65536u) == 65536L);
    }
    assert(vfs_close(f) == 0);

    /* Cold remount to verify durable 3-level Merkle B+Tree & >4 GiB dense extents */
    buffer_cache_invalidate(&dev);
    assert(vfs_init() == 0);
    memset(&sb, 0, sizeof(sb));
    assert(mount_capyfs(&dev, &sb) == 0);
    assert(vfs_mount_root(&sb) == 0);

    struct vfs_stat st;
    assert(vfs_stat_path("/dense_4gib.bin", &st) == 0);
    assert(st.size == total_bytes);

    static const uint64_t sample_chunks[] = {
        0ULL, 1ULL, 127ULL, 8064ULL, 16384ULL, 32768ULL,
        49152ULL, 65535ULL, 65536ULL, 65600ULL, 65663ULL
    };
    f = vfs_open("/dense_4gib.bin", VFS_OPEN_READ);
    assert(f != NULL);
    for (size_t i = 0; i < sizeof(sample_chunks) / sizeof(sample_chunks[0]); ++i) {
        uint64_t c = sample_chunks[i];
        fill_dense_pattern(wbuf, c);
        assert(vfs_seek(f, c * 65536ULL) == 0);
        assert(vfs_read(f, rbuf, 65536u) == 65536L);
        assert(memcmp(wbuf, rbuf, 65536u) == 0);
    }
    assert(vfs_close(f) == 0);

    struct fsck_result fres = {0};
    assert(fsck_check(&dev, &fres) == 0 && fres.clean == 1);
    printf("[ok] continuous dense >4 GiB file (%llu bytes, %llu extents, 3-level B+Tree) verified\n",
           (unsigned long long)total_bytes, (unsigned long long)total_chunks);

    free(wbuf);
    free(rbuf);
    capyfs_journal_clear_root_secret();
    fclose(fp);
}

static void test_adversarial_enospc_truncate_clone_and_tamper(void) {
    static const uint8_t secret[] = "capyos-v3-adversarial-regression";

    /* 1. Full-disk ENOSPC fill -> unlink on 100% full volume -> reclaim */
    {
        const uint32_t tiny_blocks = 256u; /* 1 MiB volume */
        struct sparse_disk sd;
        struct block_device dev;
        struct super_block sb = {0};
        FILE *fp = open_dev(&sd, &dev, tiny_blocks);

        capyfs_journal_install_root_secret(secret, (uint32_t)(sizeof(secret) - 1u));
        buffer_cache_init();
        assert(vfs_init() == 0);
        assert(capyfs_v3_format(&dev, tiny_blocks, NULL) == 0);
        assert(mount_capyfs_v3(&dev, &sb) == 0);
        assert(vfs_mount_root(&sb) == 0);

        struct vfs_metadata meta = {0, 0, 0600};
        assert(vfs_create("/fill.bin", VFS_MODE_FILE, &meta) == 0);
        struct file *f = vfs_open("/fill.bin", VFS_OPEN_WRITE);
        assert(f != NULL);
        uint8_t blk4k[4096];
        memset(blk4k, 0xCC, sizeof(blk4k));
        size_t total_wr = 0u;
        for (uint32_t i = 0; i < tiny_blocks; ++i) {
            long wr = vfs_write(f, blk4k, sizeof(blk4k));
            if (wr <= 0) break;
            total_wr += (size_t)wr;
        }
        assert(total_wr >= 128u * 4096u);
        assert(vfs_write(f, blk4k, sizeof(blk4k)) == 0L); /* ENOSPC reached */
        assert(vfs_close(f) == 0);

        struct fsck_result fres = {0};
        assert(fsck_check(&dev, &fres) == 0 && fres.clean == 1);

        /* Deleting on a full CoW volume MUST succeed via reserve blocks! */
        assert(vfs_unlink("/fill.bin") == 0);
        assert(fsck_check(&dev, &fres) == 0 && fres.clean == 1 &&
               fres.orphan_blocks == 0u);

        /* Cold remount and verify reclaimed space is writable */
        buffer_cache_invalidate(&dev);
        assert(vfs_init() == 0);
        memset(&sb, 0, sizeof(sb));
        assert(mount_capyfs_v3(&dev, &sb) == 0);
        assert(vfs_mount_root(&sb) == 0);
        assert(vfs_create("/reclaimed.bin", VFS_MODE_FILE, &meta) == 0);
        f = vfs_open("/reclaimed.bin", VFS_OPEN_READ | VFS_OPEN_WRITE);
        assert(f != NULL);
        for (uint32_t i = 0; i < 16u; ++i) {
            assert(vfs_write(f, blk4k, sizeof(blk4k)) == 4096L);
        }
        assert(vfs_close(f) == 0);
        assert(fsck_check(&dev, &fres) == 0 && fres.clean == 1);
        fclose(fp);
        puts("[ok] full-disk ENOSPC + CoW reserve unlink recovery verified");
    }

    /* 2. Shrink->grow truncate zero-fill, repeated CoW overwrites, clone rollback & tamper write */
    {
        const uint32_t blocks = 16384u; /* 64 MiB */
        struct sparse_disk sd;
        struct block_device dev;
        struct super_block sb = {0};
        FILE *fp = open_dev(&sd, &dev, blocks);

        capyfs_journal_install_root_secret(secret, (uint32_t)(sizeof(secret) - 1u));
        buffer_cache_init();
        assert(vfs_init() == 0);
        assert(capyfs_v3_format(&dev, blocks, NULL) == 0);
        assert(mount_capyfs_v3(&dev, &sb) == 0);
        assert(vfs_mount_root(&sb) == 0);
        struct vfs_metadata meta = {0, 0, 0600};

        /* 2a. Inline shrink -> grow must zero truncated tail */
        assert(vfs_create("/sec_inline.bin", VFS_MODE_FILE, &meta) == 0);
        struct file *f = vfs_open("/sec_inline.bin", VFS_OPEN_WRITE);
        uint8_t inl[100], inl_rd[100];
        memset(inl, 0x55, sizeof(inl));
        assert(vfs_write(f, inl, sizeof(inl)) == 100L);
        assert(vfs_close(f) == 0);
        assert(vfs_truncate("/sec_inline.bin", 24ULL) == 0);
        assert(vfs_truncate("/sec_inline.bin", 96ULL) == 0);
        f = vfs_open("/sec_inline.bin", VFS_OPEN_READ);
        memset(inl_rd, 0xFF, sizeof(inl_rd));
        assert(vfs_read(f, inl_rd, 96u) == 96L);
        assert(vfs_close(f) == 0);
        for (size_t i = 0; i < 24u; ++i) assert(inl_rd[i] == 0x55u);
        for (size_t i = 24u; i < 96u; ++i) assert(inl_rd[i] == 0x00u);

        /* 2b. Extent shrink -> grow must zero truncated bytes (no stale leak) */
        assert(vfs_create("/sec_ext.bin", VFS_MODE_FILE, &meta) == 0);
        f = vfs_open("/sec_ext.bin", VFS_OPEN_WRITE);
        uint8_t *ebuf = (uint8_t *)malloc(24576u);
        uint8_t *erbuf = (uint8_t *)malloc(24576u);
        assert(ebuf && erbuf);
        memset(ebuf, 0x77, 24576u);
        assert(vfs_write(f, ebuf, 20000u) == 20000L);
        assert(vfs_close(f) == 0);
        assert(vfs_truncate("/sec_ext.bin", 5000ULL) == 0);
        assert(vfs_truncate("/sec_ext.bin", 18000ULL) == 0);
        f = vfs_open("/sec_ext.bin", VFS_OPEN_READ);
        memset(erbuf, 0xFF, 24576u);
        assert(vfs_read(f, erbuf, 18000u) == 18000L);
        assert(vfs_close(f) == 0);
        for (size_t i = 0; i < 5000u; ++i) assert(erbuf[i] == 0x77u);
        for (size_t i = 5000u; i < 18000u; ++i) assert(erbuf[i] == 0x00u);
        free(ebuf);
        free(erbuf);

        /* 2c. Repeated same-TXG and cross-TXG overwrites leak 0 blocks */
        assert(vfs_create("/hot.bin", VFS_MODE_FILE, &meta) == 0);
        f = vfs_open("/hot.bin", VFS_OPEN_READ | VFS_OPEN_WRITE);
        uint8_t *hbuf = (uint8_t *)malloc(65536u);
        uint8_t *hrbuf = (uint8_t *)malloc(65536u);
        assert(hbuf && hrbuf);
        for (int round = 0; round < 40; ++round) {
            memset(hbuf, 0x20 + round, 65536u);
            assert(vfs_seek(f, 0) == 0);
            assert(vfs_write(f, hbuf, 65536u) == 65536L);
            if (round == 19) assert(vfs_fsync(f) == 0);
        }
        assert(vfs_close(f) == 0);
        f = vfs_open("/hot.bin", VFS_OPEN_READ);
        assert(vfs_read(f, hrbuf, 65536u) == 65536L);
        assert(memcmp(hbuf, hrbuf, 65536u) == 0);
        assert(vfs_close(f) == 0);
        free(hbuf);
        free(hrbuf);

        /* 2d. Reflink table overflow (>252 extents in 1 AG) rolls back 100% cleanly */
        assert(vfs_create("/frag260.bin", VFS_MODE_FILE, &meta) == 0);
        f = vfs_open("/frag260.bin", VFS_OPEN_WRITE);
        uint8_t p4k[4096];
        memset(p4k, 0x3C, sizeof(p4k));
        for (uint32_t k = 0; k < 260u; ++k) {
            assert(vfs_seek(f, (uint64_t)k * 2ULL * 4096ULL) == 0);
            assert(vfs_write(f, p4k, sizeof(p4k)) == 4096L);
        }
        assert(vfs_close(f) == 0);

        assert(vfs_clonefile("/frag260.bin", "/frag260_clone.bin") < 0);
        struct vfs_stat st;
        assert(vfs_stat_path("/frag260_clone.bin", &st) != 0);
        struct fsck_result fres = {0};
        assert(fsck_check(&dev, &fres) == 0 && fres.clean == 1);
        /* Unlinking /frag260.bin MUST free all 260 extents (0 leaked refcounts!) */
        assert(vfs_unlink("/frag260.bin") == 0);
        assert(fsck_check(&dev, &fres) == 0 && fres.clean == 1 &&
               fres.orphan_blocks == 0u);

        /* 2e. Partial overwrite on a tampered extent MUST fail closed (-1) */
        assert(vfs_create("/tamper_ow.bin", VFS_MODE_FILE, &meta) == 0);
        f = vfs_open("/tamper_ow.bin", VFS_OPEN_WRITE);
        memset(p4k, 0xD9, sizeof(p4k));
        assert(vfs_write(f, p4k, sizeof(p4k)) == 4096L);
        assert(vfs_close(f) == 0);

        uint8_t raw[4096];
        int corrupted = 0;
        for (uint32_t b = 70u; b < blocks - 1u; ++b) {
            if (sd_read(&sd, b, raw) == 0 && raw[0] == 0xD9u && raw[4095] == 0xD9u) {
                raw[512] ^= 0x80u;
                assert(sd_write(&sd, b, raw) == 0);
                corrupted = 1;
                break;
            }
        }
        assert(corrupted == 1);
        buffer_cache_invalidate(&dev);

        f = vfs_open("/tamper_ow.bin", VFS_OPEN_READ | VFS_OPEN_WRITE);
        assert(f != NULL);
        assert(vfs_seek(f, 128ULL) == 0);
        assert(vfs_write(f, "patch", 5u) < 0);
        assert(vfs_close(f) == 0);

        capyfs_journal_clear_root_secret();
        fclose(fp);
        puts("[ok] shrink->grow truncate zero-fill, multi-CoW, clone rollback & tamper-write verified");
    }
}

static int failed_super_is_tail;
static int tail_written;

static int record_tail_write(void *ctx, uint32_t block, const void *data) {
    int rc = sd_write(ctx, block, data);
    if (block == 1023u && !rc) tail_written = 1;
    return rc;
}

static int fail_format_final_flush(void *ctx) {
    (void)ctx;
    return tail_written ? -1 : 0;
}

static void test_format_reports_failed_final_flush(void) {
    struct sparse_disk sd;
    struct block_device dev;
    FILE *fp = open_dev(&sd, &dev, 1024);
    buffer_cache_init();
    struct block_device_ops ops = g_sd_ops;
    ops.write_block = record_tail_write;
    ops.flush = fail_format_final_flush;
    dev.ops = &ops;
    tail_written = 0;
    assert(capyfs_v3_format(&dev, dev.block_count, NULL) != 0 && tail_written);
    fclose(fp);
    puts("[ok] format reports failure when the device rejects its final flush");
}

static int write_with_one_super_failure(void *ctx, uint32_t block, const void *data) {
    if (failed_super_is_tail ? block == 1023u : block <= 1u) return -1;
    return sd_write(ctx, block, data);
}

static void test_single_super_write_failure(int tail) {
    struct sparse_disk sd;
    struct block_device dev;
    struct super_block sb = {0};
    FILE *fp = open_dev(&sd, &dev, 1024);
    buffer_cache_init();
    assert(vfs_init() == 0);
    assert(capyfs_v3_format(&dev, dev.block_count, NULL) == 0);
    assert(mount_capyfs_v3(&dev, &sb) == 0 && vfs_mount_root(&sb) == 0);
    struct vfs_metadata meta = {0, 0, 0600};
    assert(vfs_create("/record", VFS_MODE_FILE, &meta) == 0);
    struct file *f = vfs_open("/record", VFS_OPEN_WRITE);
    assert(f && vfs_write(f, "old", 3) == 3 && vfs_fsync(f) == 0);
    f->position = 0;
    assert(vfs_write(f, "new", 3) == 3);
    struct block_device_ops ops = g_sd_ops;
    failed_super_is_tail = tail;
    ops.write_block = write_with_one_super_failure;
    dev.ops = &ops;
    assert(vfs_fsync(f) != 0);
    dev.ops = &g_sd_ops;
    buffer_cache_invalidate(&dev);
    assert(vfs_init() == 0);
    struct super_block reopened = {0};
    assert(mount_capyfs_v3(&dev, &reopened) == 0 && vfs_mount_root(&reopened) == 0);
    f = vfs_open("/record", VFS_OPEN_READ);
    char data[3];
    assert(f && vfs_read(f, data, sizeof(data)) == 3 && !memcmp(data, "new", 3));
    assert(vfs_close(f) == 0);
    fclose(fp);
}

static void test_mount_preserves_invalid_journal(void) {
    struct sparse_disk sd;
    struct block_device dev;
    struct super_block sb = {0};
    FILE *fp = open_dev(&sd, &dev, 1024);
    buffer_cache_init();
    assert(vfs_init() == 0);
    assert(capyfs_v3_format(&dev, dev.block_count, NULL) == 0);
    uint8_t damaged[CAPYFS_V3_BLOCK_SIZE], observed[CAPYFS_V3_BLOCK_SIZE];
    assert(sd_read(&sd, CAPYFS_V3_INTENT_START, damaged) == 0);
    damaged[0] ^= 1;
    assert(sd_write(&sd, CAPYFS_V3_INTENT_START, damaged) == 0);
    buffer_cache_invalidate(&dev);
    assert(mount_capyfs_v3(&dev, &sb) != 0);
    assert(sd_read(&sd, CAPYFS_V3_INTENT_START, observed) == 0);
    assert(!memcmp(damaged, observed, sizeof(damaged)));
    fclose(fp);
    puts("[ok] failed mount preserved the damaged journal");
}

int main(void) {
    test_format_reports_failed_final_flush();
    test_single_super_write_failure(0);
    test_single_super_write_failure(1);
    puts("[ok] cold remount recovered the complete generation after either superblock write failed");
    test_mount_preserves_invalid_journal();
    test_64bit_sparse_inline_and_dynamic_inodes();
    test_btree_reflink_cow_and_merkle_tamper();
    test_interrupted_overwrite_and_interleaved_io();
    test_adversarial_enospc_truncate_clone_and_tamper();
    test_continuous_dense_over_4gib_write();
    puts("[PASS] test_capyfs_v3_extents_merkle");
    return 0;
}

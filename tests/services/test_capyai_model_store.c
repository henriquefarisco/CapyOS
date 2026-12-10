#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "auth/session.h"
#include "capy_functiongemma.h"
#include "fs/buffer.h"
#include "fs/capyfs.h"
#include "fs/fsck.h"
#include "kernel/log/klog.h"
#include "security/sha256.h"
#include "services/capyai_model_store.h"

#include <string.h>

void *kalloc(size_t size) { return malloc(size); }
void kfree(void *ptr) { free(ptr); }
struct session_context *session_active(void) { return NULL; }
const struct user_record *session_user(const struct session_context *ctx) { (void)ctx; return NULL; }
void klog(int level, const char *msg) { (void)level; (void)msg; }
void klog_hex(int level, const char *msg, uint64_t n) { (void)level; (void)msg; (void)n; }

struct disk_context {
    int fd;
    size_t flushes;
    size_t fail_flush;
    size_t writes;
    size_t fail_write;
};

static int disk_read(void *ctx, uint32_t block, void *data)
{
    const int fd = ((const struct disk_context *)ctx)->fd;
    return pread(fd, data, CAPYFS_BLOCK_SIZE, (off_t)block * CAPYFS_BLOCK_SIZE) == CAPYFS_BLOCK_SIZE ? 0 : -1;
}

static int disk_write(void *ctx, uint32_t block, const void *data)
{
    struct disk_context *disk = ctx;
    if (++disk->writes == disk->fail_write)
        return -1;
    return pwrite(disk->fd, data, CAPYFS_BLOCK_SIZE, (off_t)block * CAPYFS_BLOCK_SIZE) == CAPYFS_BLOCK_SIZE ? 0 : -1;
}

static int disk_flush(void *ctx)
{
    struct disk_context *disk = ctx;
    if (++disk->flushes == disk->fail_flush)
        return -1;
    return fsync(disk->fd);
}

struct fetch_context {
    const char *root;
    size_t requests;
    size_t corrupt_at;
    struct disk_context *interrupt_once;
};

static int fetch(void *opaque, const char *asset, void *out, size_t cap, size_t *size)
{
    struct fetch_context *ctx = opaque;
    char path[1024];
    int count = snprintf(path, sizeof(path), "%s/%s", ctx->root, asset);
    if (count < 0 || (size_t)count >= sizeof(path))
        return -1;
    FILE *part = fopen(path, "rb");
    if (!part)
        return -1;
    *size = fread(out, 1, cap, part);
    int error = fgetc(part) != EOF || ferror(part);
    fclose(part);
    ctx->requests++;
    if (*size && ctx->corrupt_at == ctx->requests)
        ((uint8_t *)out)[0] ^= 1;
    if (ctx->interrupt_once) {
        ctx->interrupt_once->fail_write = ctx->interrupt_once->writes + 32;
        ctx->interrupt_once = NULL;
    }
    return error ? -1 : 0;
}

static void create_volume(struct block_device *disk, struct super_block *mount, uint32_t inodes)
{
    assert(capyfs_format(disk, inodes, disk->block_count, NULL) == 0);
    assert(mount_capyfs(disk, mount) == 0);
    assert(vfs_mount_root(mount) == 0);
}

static void remount_volume(struct block_device *disk, struct super_block *mount)
{
    buffer_cache_invalidate(disk);
    assert(mount_capyfs(disk, mount) == 0);
    assert(vfs_mount_root(mount) == 0);
}

static const char existing_data[] = "Existing user data from the 128-inode CapyFS installation.";
static const uint32_t legacy_limit = (12 + CAPYFS_BLOCK_SIZE / sizeof(uint32_t)) * CAPYFS_BLOCK_SIZE;

static void verify_existing_data(void)
{
    char actual[sizeof(existing_data)];
    struct file *file = vfs_open("/existing.txt", VFS_OPEN_READ);
    assert(file);
    assert(vfs_read(file, actual, sizeof(actual)) == (long)sizeof(actual));
    assert(memcmp(actual, existing_data, sizeof(actual)) == 0);
    file->position = legacy_limit - 1;
    assert(vfs_read(file, actual, 1) == 1 && actual[0] == 'L');
    assert(vfs_close(file) == 0);
}

static void verify_weights(struct capyai_fg_store_reader *reader, uint8_t *output)
{
    struct sha256_ctx sha;
    uint8_t digest[32];
    char hex[65];
    sha256_init(&sha);
    /* Deliberately unaligned ranges also exercise reads across part boundaries. */
    for (uint32_t offset = 0; offset < CAPY_FG_MODEL_BYTES;) {
        uint32_t count = CAPY_FG_MODEL_BYTES - offset;
        if (count > 127 * 1024)
            count = 127 * 1024;
        assert(capyai_fg_store_read(reader, CAPYAI_FG_WEIGHTS, offset, output, count) == 0);
        sha256_update(&sha, output, count);
        offset += count;
    }
    sha256_final(&sha, digest);
    sha256_hex(digest, hex);
    assert(strcmp(hex, CAPY_FG_MODEL_SHA256) == 0);
}

static int find_revision(const char *name, uint16_t mode, void *out)
{
    if (mode == VFS_MODE_DIR && strncmp(name, "fg-", 3) == 0)
        memcpy(out, name, strlen(name) + 1);
    return 0;
}

static FILE *open_unlinked_model_temp(void)
{
    static unsigned s_seq = 0u;
    char path[128];
    snprintf(path, sizeof(path), "/var/tmp/capyai-store-%ld-%u.img",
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

int main(int argc, char **argv)
{
    assert(argc == 2);
    FILE *image = open_unlinked_model_temp();
    assert(image);
    int fd = fileno(image);
    enum { DISK_BLOCKS = (640 * 1024 * 1024) / CAPYFS_BLOCK_SIZE };
    assert(ftruncate(fd, (off_t)DISK_BLOCKS * CAPYFS_BLOCK_SIZE) == 0);
    static const struct block_device_ops ops = {
        .read_block = disk_read, .write_block = disk_write, .flush = disk_flush,
    };
    struct disk_context backing = {.fd = fd};
    struct block_device disk = {"model test", CAPYFS_BLOCK_SIZE, DISK_BLOCKS, &backing, &ops};
    struct super_block legacy = {0}, before = {0}, interrupted = {0}, reopened = {0};
    struct fetch_context source = {.root = argv[1], .corrupt_at = 3};
    const size_t capacity = capyai_fg_store_buffer_bytes();
    void *buffer = malloc(capacity);
    uint8_t *output = malloc(CAPY_FG_SELECTOR_BYTES > 127u * 1024u
                             ? CAPY_FG_SELECTOR_BYTES : 127u * 1024u);
    assert(buffer && output);
    assert(vfs_init() == 0);
    buffer_cache_init();

    create_volume(&disk, &legacy, 128);
    assert(vfs_create("/system", VFS_MODE_DIR, NULL) == 0);
    const struct vfs_metadata private = {0, 0, 0600};
    assert(vfs_create("/existing.txt", VFS_MODE_FILE, &private) == 0);
    struct file *existing = vfs_open("/existing.txt", VFS_OPEN_WRITE);
    assert(existing);
    assert(vfs_write(existing, existing_data, sizeof(existing_data)) == (long)sizeof(existing_data));
    assert(capyfs_enable_bulk_file(existing) != 0);
    existing->position = legacy_limit - 1;
    assert(vfs_write(existing, "L", 1) == 1);
    assert(vfs_write(existing, "X", 1) == 0);
    assert(vfs_close(existing) == 0);
    assert(buffer_cache_sync(&disk) == 0);
    uint8_t super_before[CAPYFS_BLOCK_SIZE], super_after[CAPYFS_BLOCK_SIZE];
    assert(disk_read(&backing, 0, super_before) == 0);
    remount_volume(&disk, &before);
    verify_existing_data();

    /* Reserve a 128 MiB allocation group in this disposable v2 image. */
    struct capy_super geometry;
    memcpy(&geometry, super_before, sizeof(geometry));
    const uint32_t busy_map = geometry.bmap_start + 3u;
    uint8_t saved_map[CAPYFS_BLOCK_SIZE], full_map[CAPYFS_BLOCK_SIZE];
    assert(buffer_cache_sync(&disk) == 0);
    assert(disk_read(&backing, busy_map, saved_map) == 0);
    memset(full_map, 0xff, sizeof(full_map));
    assert(disk_write(&backing, busy_map, full_map) == 0);
    buffer_cache_invalidate_range(&disk, busy_map, 1u);
    assert(capyai_fg_store_stage(fetch, &source, buffer, capacity) == CAPYAI_FG_STAGE_CAPACITY);
    assert(source.requests == 0 && !capyai_fg_store_ready());
    assert(disk_write(&backing, busy_map, saved_map) == 0);
    buffer_cache_invalidate_range(&disk, busy_map, 1u);
    puts("[ok] insufficient free blocks rejected before first download");

    assert(capyai_fg_store_stage(fetch, &source, buffer, capacity) == CAPYAI_FG_STAGE_INTEGRITY);
    struct capyai_fg_store_reader reader;
    assert(capyai_fg_store_open(&reader, buffer, capacity) != 0);
    puts("[ok] corrupted transfer leaves the model inactive");

    source.corrupt_at = 0;
    source.requests = 0;
    source.interrupt_once = &backing;
    assert(capyai_fg_store_stage(fetch, &source, buffer, capacity) == CAPYAI_FG_STAGE_STORAGE);
    assert(source.requests == 1);
    assert(capyai_fg_store_open(&reader, buffer, capacity) != 0);
    remount_volume(&disk, &interrupted);
    verify_existing_data();
    puts("[ok] interrupted pack write preserves the original volume and stays inactive");

    source.requests = 0;
    backing.fail_flush = backing.flushes + 2;
    assert(capyai_fg_store_stage(fetch, &source, buffer, capacity) == CAPYAI_FG_STAGE_STORAGE);
    assert(capyai_fg_store_open(&reader, buffer, capacity) != 0);
    puts("[ok] commit flush failure leaves the model inactive");
    backing.fail_flush = 0;
    assert(capyai_fg_store_stage(fetch, &source, buffer, capacity) == CAPYAI_FG_STAGE_OK);
    assert(source.requests == 147);
    puts("[ok] full sidecar staged on the original 128-inode filesystem and valid parts were reused");

    /* The repair path must retain all three levels of the bulk index and
     * the ordinary single-indirect file in the reconstructed bitmap. */
    buffer_cache_invalidate(&disk);
    struct fsck_result checked = {0};
    assert(fsck_check(&disk, &checked) == 0);
    assert(checked.cross_linked == 0);
    assert(fsck_repair(&disk, &checked) == 0 && checked.repaired);
    assert(fsck_check(&disk, &checked) == 0 && checked.clean);
    puts("[ok] fsck preserves bulk assets and legacy files when rebuilding bitmaps");

    remount_volume(&disk, &reopened);
    verify_existing_data();
    assert(disk_read(&backing, 0, super_after) == 0);
    assert(memcmp(super_after, super_before, sizeof(super_after)) == 0);
    assert(capyai_fg_store_open(&reader, buffer, capacity) == 0);
    verify_weights(&reader, output);
    assert(capyai_fg_store_read(&reader, CAPYAI_FG_WEIGHTS, CAPY_FG_MODEL_BYTES, output, 1) != 0);
    assert(capyai_fg_store_read(&reader, CAPYAI_FG_TOKENIZER, 0, output, 8) == 0);
    assert(memcmp(output, "CAPYBPE1", 8) == 0);
    assert(capyai_fg_store_read(&reader, CAPYAI_FG_SELECTOR, 0, output, CAPY_FG_SELECTOR_BYTES) == 0);
    puts("[ok] weights, tokenizer and selector authenticated after a cold remount");

    char revision[VFS_NAME_MAX] = {0}, path[96];
    assert(vfs_listdir("/system/capyai", find_revision, revision) == 0);
    assert(snprintf(path, sizeof(path), "/system/capyai/%s/capyai_model.elf", revision) < (int)sizeof(path));
    size_t worker_size = 0;
    assert(capyai_fg_read_worker(buffer, capacity, &worker_size) == 0 && worker_size > 4);
    assert(memcmp(buffer, "\177ELF", 4) == 0);
    assert(vfs_unlink(path) == 0);
    assert(!capyai_fg_store_ready());
    unsigned requests_before_repair = source.requests;
    assert(capyai_fg_store_stage(fetch, &source, buffer, capacity) == CAPYAI_FG_STAGE_OK);
    assert(source.requests == requests_before_repair);
    assert(capyai_fg_read_worker(buffer, capacity, &worker_size) == 0);
    puts("[ok] missing disk runtime restored without downloading weights again");
    int count = snprintf(path, sizeof(path), "/system/capyai/%s/weights.pack", revision);
    assert(revision[0] && count > 0 && (size_t)count < sizeof(path));
    struct file *file = vfs_open(path, VFS_OPEN_WRITE);
    assert(file);
    file->position = (uint32_t)capacity; /* Component 0 starts at pack slot 1. */
    output[0] = 0; /* The real safetensors header starts with a nonzero byte. */
    assert(vfs_write(file, output, 1) == 1);
    assert(vfs_close(file) == 0);
    assert(capyai_fg_store_read(&reader, CAPYAI_FG_WEIGHTS, 0, output, 1) != 0);
    /* Simulate a full disposable volume after the already-active pack was
     * damaged. Rebuild the allocation map from live inodes after the check. */
    assert(buffer_cache_sync(&disk) == 0);
    for (uint32_t block = geometry.bmap_start; block < geometry.imap_start; ++block) {
        assert(disk_write(&backing, block, full_map) == 0);
        buffer_cache_invalidate_range(&disk, block, 1u);
    }
    assert(capyai_fg_store_stage(fetch, &source, buffer, capacity) == CAPYAI_FG_STAGE_CAPACITY);
    assert(source.requests == requests_before_repair);
    assert(!capyai_fg_store_ready());
    assert(fsck_repair(&disk, &checked) == 0 && checked.repaired);
    assert(capyai_fg_store_stage(fetch, &source, buffer, capacity) == CAPYAI_FG_STAGE_OK);
    assert(source.requests == 148);
    assert(capyai_fg_store_open(&reader, buffer, capacity) == 0);
    assert(capyai_fg_store_read(&reader, CAPYAI_FG_WEIGHTS, 0, output, 1) == 0);
    puts("[ok] corrupt persistent bytes were refused and the single bad part was repaired");

    free(output);
    free(buffer);
    assert(fclose(image) == 0);
    return 0;
}

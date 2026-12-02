#include "services/capyai_model_store.h"
#ifndef UNIT_TEST
#include "kernel/scheduler.h"
#include "kernel/task.h"
#endif

#include "capy_functiongemma.h"
#include "fs/buffer.h"
#include "fs/capyfs.h"
#include "fs/vfs.h"
#include "security/sha256.h"

#include <string.h>

struct capyai_fg_asset {
    const char *path;
    uint32_t bytes;
    char sha256[65];
};

#include "capy_functiongemma_catalog.inc"

#define STORE_PARENT "/system/capyai"
#define STORE_ROOT STORE_PARENT "/" CAPY_FG_CATALOG_DIR
#define STORE_READY STORE_ROOT "/ready"
#define STORE_STAGING STORE_ROOT "/incoming"
#define STORE_PACK STORE_ROOT "/weights.pack"
#define ASSET_COUNT (sizeof(capyai_fg_assets) / sizeof(capyai_fg_assets[0]))

_Static_assert((uint64_t)ASSET_COUNT * CAPY_FG_PART_BYTES < UINT32_MAX,
               "FunctionGemma pack positions fit the CapyFS file offset");
_Static_assert(CAPY_FG_PART_BYTES % CAPYFS_BLOCK_SIZE == 0, "Pack parts cannot share disk blocks");
_Static_assert(CAPY_FG_WEIGHTS_SIZE == CAPY_FG_MODEL_BYTES, "Mismatch in weight layout");
_Static_assert(CAPY_FG_TOKENIZER_SIZE == CAPY_FG_TOKENIZER_BYTES, "Mismatch in tokenizer layout");
_Static_assert(CAPY_FG_SELECTOR_SIZE == CAPY_FG_SELECTOR_BYTES, "Mismatch in selector layout");

static unsigned char stage_lock;

static uint32_t part_position(size_t index)
{
    return (uint32_t)(index * CAPY_FG_PART_BYTES);
}

static uint32_t pack_size(void)
{
    return part_position(ASSET_COUNT - 1) + capyai_fg_assets[ASSET_COUNT - 1].bytes;
}

static int matches_digest(const void *bytes, size_t length, const char *expected)
{
    uint8_t digest[SHA256_DIGEST_SIZE];
    char hex[65];
    sha256_hash(bytes, length, digest);
    sha256_hex(digest, hex);
    return memcmp(hex, expected, sizeof(hex)) == 0;
}

static int read_exact(const char *path, void *out, size_t bytes)
{
    struct vfs_stat stat;
    if (vfs_stat_path(path, &stat) != 0 || stat.mode != VFS_MODE_FILE ||
        stat.size != bytes)
        return -1;
    struct file *file = vfs_open(path, VFS_OPEN_READ);
    if (!file)
        return -1;
    long count = vfs_read(file, out, bytes);
    char trailing;
    int rc = (count == (long)bytes && vfs_read(file, &trailing, 1) == 0) ? 0 : -1;
    if (vfs_close(file) != 0)
        return -1;
    return rc;
}

static int transfer_part(struct file *file, void *buffer, size_t length, int writing)
{
    uint8_t *cursor = buffer;
    while (length) {
        /* Each new bulk block can write data and allocation metadata before
         * yielding. Limit the guarded work to the rest of one CapyFS block. */
        const size_t block_room = CAPYFS_BLOCK_SIZE - file->position % CAPYFS_BLOCK_SIZE;
        const size_t chunk = length > block_room ? block_room : length;
#ifndef UNIT_TEST
        scheduler_preempt_disable();
#endif
        const long transferred = writing ? vfs_write(file, cursor, chunk)
                                         : vfs_read(file, cursor, chunk);
#ifndef UNIT_TEST
        scheduler_preempt_enable();
#endif
        if (transferred != (long)chunk)
            return -1;
        cursor += chunk;
        length -= chunk;
#ifndef UNIT_TEST
        if (length && !scheduler_preempt_disabled()) task_yield();
#endif
    }
    return 0;
}

static int load_asset(struct file *file, size_t part, void *buffer)
{
    const struct capyai_fg_asset *asset = &capyai_fg_assets[part];
    file->position = part_position(part);
    if (transfer_part(file, buffer, asset->bytes, 0) != 0)
        return -1;
    return matches_digest(buffer, asset->bytes, asset->sha256) ? 0 : -1;
}

int capyai_fg_store_ready(void)
{
    char id[sizeof(CAPY_FG_CATALOG_ID) - 1];
    if (read_exact(STORE_READY, id, sizeof(id)) != 0 ||
        memcmp(id, CAPY_FG_CATALOG_ID, sizeof(id)) != 0)
        return 0;
    struct vfs_stat stat;
    if (vfs_stat_path(STORE_PACK, &stat) != 0 || stat.size != pack_size())
        return 0;
    struct file *file = vfs_open(STORE_PACK, VFS_OPEN_READ);
    if (!file)
        return 0;
    const int bulk = capyfs_is_bulk_file(file);
    return vfs_close(file) == 0 && bulk;
}

static int ensure_directory(const char *path)
{
    static const struct vfs_metadata metadata = {0, 0, 0700};
    struct vfs_stat stat;
    if (vfs_stat_path(path, &stat) == 0)
        return stat.mode == VFS_MODE_DIR && stat.uid == 0 && !(stat.perm & 0022) ? 0 : -1;
    return vfs_last_error() == VFS_ERR_NOT_FOUND ? vfs_create(path, VFS_MODE_DIR, &metadata) : -1;
}

static int remove_file_if_present(const char *path)
{
    struct vfs_stat stat;
    if (vfs_stat_path(path, &stat) != 0)
        return vfs_last_error() == VFS_ERR_NOT_FOUND ? 0 : -1;
    return stat.mode == VFS_MODE_FILE ? vfs_unlink(path) : -1;
}

static int publish_file(const char *path, const void *buffer, size_t bytes)
{
    static const struct vfs_metadata metadata = {0, 0, 0600};
    if (remove_file_if_present(STORE_STAGING) != 0 ||
        vfs_create(STORE_STAGING, VFS_MODE_FILE, &metadata) != 0)
        return -1;
    struct file *file = vfs_open(STORE_STAGING, VFS_OPEN_WRITE);
    if (!file)
        return -1;
    long count = vfs_write(file, buffer, bytes);
    if (vfs_close(file) != 0 || count != (long)bytes)
        return -1;
    if (remove_file_if_present(path) != 0)
        return -1;
    return vfs_rename(STORE_STAGING, path);
}

static int sync_root(void)
{
    struct super_block *root = vfs_root();
    if (!root || !root->bdev || buffer_cache_sync(root->bdev) != 0)
        return -1;
    return block_device_supports_flush(root->bdev) ? block_device_flush(root->bdev) : 0;
}

static struct file *open_pack_for_staging(void)
{
    static const struct vfs_metadata metadata = {0, 0, 0600};
    struct vfs_stat stat;
    if (vfs_stat_path(STORE_PACK, &stat) == 0) {
        if (stat.mode != VFS_MODE_FILE || stat.size > pack_size())
            return NULL;
    } else if (vfs_last_error() != VFS_ERR_NOT_FOUND ||
               vfs_create(STORE_PACK, VFS_MODE_FILE, &metadata) != 0) {
        return NULL;
    }
    struct file *pack = vfs_open(STORE_PACK, VFS_OPEN_READ | VFS_OPEN_WRITE);
    if (pack && capyfs_enable_bulk_file(pack) != 0) {
        (void)vfs_close(pack);
        return NULL;
    }
    return pack;
}

static int write_assets(struct file *pack, capyai_fg_fetch_fn fetch, void *ctx,
                        void *buffer, int *ready)
{
    for (size_t part = 0; part < ASSET_COUNT; ++part) {
        if (load_asset(pack, part, buffer) == 0)
            continue;
        if (*ready) {
            if (remove_file_if_present(STORE_READY) != 0 || sync_root() != 0)
                return CAPYAI_FG_STAGE_STORAGE;
            *ready = 0;
        }
        const struct capyai_fg_asset *asset = &capyai_fg_assets[part];
        size_t bytes = 0;
        if (fetch(ctx, asset->path, buffer, asset->bytes, &bytes) != 0)
            return CAPYAI_FG_STAGE_FETCH;
        if (bytes != asset->bytes || !matches_digest(buffer, bytes, asset->sha256))
            return CAPYAI_FG_STAGE_INTEGRITY;
        pack->position = part_position(part);
        if (transfer_part(pack, buffer, bytes, 1) != 0 || load_asset(pack, part, buffer) != 0)
            return CAPYAI_FG_STAGE_STORAGE;
    }
    return CAPYAI_FG_STAGE_OK;
}

static int stage_assets(capyai_fg_fetch_fn fetch, void *ctx, void *buffer)
{
    const struct super_block *root = vfs_root();
    if (!root || !root->bdev || root->bdev->block_size != CAPYFS_BLOCK_SIZE)
        return CAPYAI_FG_STAGE_STORAGE;
    uint64_t asset_blocks = 0;
    for (size_t part = 0; part < ASSET_COUNT; ++part)
        asset_blocks += (capyai_fg_assets[part].bytes + CAPYFS_BLOCK_SIZE - 1) / CAPYFS_BLOCK_SIZE;
    if (root->bdev->block_count < asset_blocks)
        return CAPYAI_FG_STAGE_CAPACITY;
    if (ensure_directory(STORE_PARENT) != 0 || ensure_directory(STORE_ROOT) != 0)
        return CAPYAI_FG_STAGE_STORAGE;
    struct file *pack = open_pack_for_staging();
    if (!pack)
        return CAPYAI_FG_STAGE_STORAGE;
    int ready = capyai_fg_store_ready();
    if (!ready && remove_file_if_present(STORE_READY) != 0) {
        (void)vfs_close(pack);
        return CAPYAI_FG_STAGE_STORAGE;
    }
    const int written = write_assets(pack, fetch, ctx, buffer, &ready);
    if (vfs_close(pack) != 0)
        return CAPYAI_FG_STAGE_STORAGE;
    if (written != CAPYAI_FG_STAGE_OK)
        return written;
    if (!ready) {
        if (sync_root() != 0 ||
            publish_file(STORE_READY, CAPY_FG_CATALOG_ID, sizeof(CAPY_FG_CATALOG_ID) - 1) != 0)
            return CAPYAI_FG_STAGE_STORAGE;
        if (sync_root() != 0) {
            (void)remove_file_if_present(STORE_READY);
            (void)sync_root();
            return CAPYAI_FG_STAGE_STORAGE;
        }
    }
    return CAPYAI_FG_STAGE_OK;
}

size_t capyai_fg_store_buffer_bytes(void)
{
    return CAPY_FG_PART_BYTES;
}

int capyai_fg_store_stage(capyai_fg_fetch_fn fetch, void *ctx, void *buffer,
                          size_t buffer_bytes)
{
    if (!fetch || !buffer || buffer_bytes < CAPY_FG_PART_BYTES)
        return CAPYAI_FG_STAGE_INVALID;
    if (__atomic_test_and_set(&stage_lock, __ATOMIC_ACQUIRE))
        return CAPYAI_FG_STAGE_BUSY;
    const int rc = stage_assets(fetch, ctx, buffer);
    __atomic_clear(&stage_lock, __ATOMIC_RELEASE);
    return rc;
}

int capyai_fg_store_open(struct capyai_fg_store_reader *reader, void *buffer,
                         size_t buffer_bytes)
{
    if (!reader)
        return -1;
    reader->buffer = NULL;
    reader->cached_part = ASSET_COUNT;
    if (!buffer || buffer_bytes < CAPY_FG_PART_BYTES ||
        __atomic_load_n(&stage_lock, __ATOMIC_ACQUIRE) || !capyai_fg_store_ready())
        return -1;
    reader->buffer = buffer;
    return 0;
}

int capyai_fg_store_read(struct capyai_fg_store_reader *reader,
                         enum capyai_fg_component component, uint32_t offset,
                         void *out, size_t bytes)
{
    static const struct {
        size_t first;
        uint32_t bytes;
    } components[] = {
        [CAPYAI_FG_WEIGHTS] = {CAPY_FG_WEIGHTS_FIRST, CAPY_FG_WEIGHTS_SIZE},
        [CAPYAI_FG_TOKENIZER] = {CAPY_FG_TOKENIZER_FIRST, CAPY_FG_TOKENIZER_SIZE},
        [CAPYAI_FG_SELECTOR] = {CAPY_FG_SELECTOR_FIRST, CAPY_FG_SELECTOR_SIZE},
    };
    const size_t index = (size_t)component;
    if (!reader || !reader->buffer || !out || index >= sizeof(components) / sizeof(*components) ||
        offset > components[index].bytes || bytes > components[index].bytes - offset)
        return -1;
    uint8_t *dest = out;
    while (bytes != 0) {
        const size_t part = components[index].first + offset / CAPY_FG_PART_BYTES;
        const uint32_t within = offset % CAPY_FG_PART_BYTES;
        if (part >= ASSET_COUNT || within >= capyai_fg_assets[part].bytes)
            return -1;
        if (part != reader->cached_part) {
            reader->cached_part = ASSET_COUNT;
            struct file *pack = vfs_open(STORE_PACK, VFS_OPEN_READ);
            if (!pack)
                return -1;
            const int rc = capyfs_is_bulk_file(pack) ? load_asset(pack, part, reader->buffer) : -1;
            if (vfs_close(pack) != 0 || rc != 0)
                return -1;
            reader->cached_part = part;
        }
        size_t count = capyai_fg_assets[part].bytes - within;
        if (count > bytes)
            count = bytes;
        memcpy(dest, reader->buffer + within, count);
        dest += count;
        offset += (uint32_t)count;
        bytes -= count;
    }
    return 0;
}

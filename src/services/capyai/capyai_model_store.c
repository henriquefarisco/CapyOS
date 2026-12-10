#include "services/capyai_model_store.h"
#ifndef UNIT_TEST
#include "kernel/scheduler.h"
#include "kernel/task.h"
#endif

#include "capy_functiongemma.h"
#include "fs/block.h"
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
#define STORE_WORKER STORE_ROOT "/capyai_model.elf"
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

#define STORE_BATCH_BYTES (16u * CAPYFS_BLOCK_SIZE)

static int transfer_part_observed(struct file *file, void *buffer, size_t length,
                                  int writing, size_t part,
                                  enum capyai_fg_stage_phase phase,
                                  capyai_fg_detail_progress_fn detail,
                                  void *detail_ctx)
{
    uint8_t *cursor = buffer;
    size_t done = 0;
    size_t rem = length;
    while (rem) {
        /* Coalesce block-aligned bulk transfers up to 64 KiB (16 blocks) so
         * underlying AES-XTS + chunk + StorVSC/AHCI layers issue a single
         * multi-page DMA transaction per guarded slice, then yield promptly. */
        const size_t unaligned = (size_t)(file->position % CAPYFS_BLOCK_SIZE);
        const size_t slice_cap = unaligned ? (CAPYFS_BLOCK_SIZE - unaligned)
                                           : STORE_BATCH_BYTES;
        const size_t chunk = rem > slice_cap ? slice_cap : rem;
        const long transferred = writing ? vfs_write(file, cursor, chunk)
                                         : vfs_read(file, cursor, chunk);
        if (transferred != (long)chunk)
            return -1;
        cursor += chunk;
        done += chunk;
        rem -= chunk;
        if (detail) detail(part, ASSET_COUNT, phase, done, length, detail_ctx);
        if (rem) block_device_yield();
    }
    return 0;
}

static int transfer_part(struct file *file, void *buffer, size_t length, int writing)
{
    return transfer_part_observed(file, buffer, length, writing, 0u,
                                  CAPYAI_FG_PHASE_CHECK, NULL, NULL);
}

static int load_asset(struct file *file, size_t part, void *buffer)
{
    const struct capyai_fg_asset *asset = &capyai_fg_assets[part];
    file->position = part_position(part);
    if (transfer_part(file, buffer, asset->bytes, 0) != 0)
        return -1;
    return matches_digest(buffer, asset->bytes, asset->sha256) ? 0 : -1;
}

#ifdef CAPYOS_HAVE_FUNCTIONGEMMA
extern const uint8_t _binary_capyai_model_elf_start[], _binary_capyai_model_elf_end[];

static size_t installed_worker_size(void)
{
    const size_t bytes = (uintptr_t)_binary_capyai_model_elf_end -
                         (uintptr_t)_binary_capyai_model_elf_start;
    struct vfs_stat st;
    if (vfs_stat_path(STORE_WORKER, &st) || st.mode != VFS_MODE_FILE ||
        st.uid != 0 || st.perm != 0500 || st.size != bytes)
        return 0;
    return bytes;
}

int capyai_fg_read_worker(void *buffer, size_t capacity, size_t *size)
{
    const size_t bytes = installed_worker_size();
    if (!buffer || !size || !bytes || bytes > capacity ||
        read_exact(STORE_WORKER, buffer, bytes) ||
        memcmp(buffer, _binary_capyai_model_elf_start, bytes)) return -1;
    *size = bytes;
    return 0;
}
#endif

int capyai_fg_store_ready(void)
{
#ifdef CAPYOS_HAVE_FUNCTIONGEMMA
    if (!installed_worker_size())
        return 0;
#endif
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

static int stage_capacity(struct file *pack, size_t first_missing, void *buffer)
{
    uint64_t available = 0, needed = 0;
    if (capyfs_bulk_free_blocks(pack, &available)) return CAPYAI_FG_STAGE_STORAGE;
    /* Leave eight MiB for filesystem metadata, CoW and activation. */
    const uint64_t reserve = (8u * 1024u * 1024u) / CAPYFS_BLOCK_SIZE;
    for (size_t i = first_missing; i < ASSET_COUNT; ++i)
        needed += (capyai_fg_assets[i].bytes + CAPYFS_BLOCK_SIZE - 1u) / CAPYFS_BLOCK_SIZE;
    if (needed + reserve <= available) return CAPYAI_FG_STAGE_OK;
    for (size_t i = first_missing + 1u; i < ASSET_COUNT; ++i) {
        if ((uint64_t)part_position(i) + capyai_fg_assets[i].bytes > pack->dentry->inode->size)
            break;
        if (load_asset(pack, i, buffer) == 0)
            needed -= (capyai_fg_assets[i].bytes + CAPYFS_BLOCK_SIZE - 1u) / CAPYFS_BLOCK_SIZE;
        if (needed + reserve <= available) return CAPYAI_FG_STAGE_OK;
    }
    return CAPYAI_FG_STAGE_CAPACITY;
}

static int write_assets(struct file *pack, capyai_fg_fetch_fn fetch, void *ctx,
                        void *buffer, int *ready, capyai_fg_progress_fn progress,
                        capyai_fg_detail_progress_fn detail, void *progress_ctx)
{
    int checked_capacity = 0;
    for (size_t part = 0; part < ASSET_COUNT; ++part) {
        if (progress) progress(part, ASSET_COUNT, progress_ctx);
        const struct capyai_fg_asset *asset = &capyai_fg_assets[part];
        const uint64_t part_end = (uint64_t)part_position(part) + asset->bytes;
        if (pack->dentry && pack->dentry->inode &&
            pack->dentry->inode->size >= part_end) {
            if (detail) {
                detail(part, ASSET_COUNT, CAPYAI_FG_PHASE_CHECK,
                       0u, asset->bytes, progress_ctx);
            }
            if (load_asset(pack, part, buffer) == 0)
                continue;
        }
        if (*ready) {
            if (remove_file_if_present(STORE_READY) != 0 || sync_root() != 0)
                return CAPYAI_FG_STAGE_STORAGE;
            *ready = 0;
        }
        if (!checked_capacity) {
            const int rc = stage_capacity(pack, part, buffer);
            if (rc != CAPYAI_FG_STAGE_OK) return rc;
            checked_capacity = 1;
        }
        if (detail) {
            detail(part, ASSET_COUNT, CAPYAI_FG_PHASE_DOWNLOAD,
                   0u, asset->bytes, progress_ctx);
        }
        size_t bytes = 0;
        if (fetch(ctx, asset->path, buffer, asset->bytes, &bytes) != 0)
            return CAPYAI_FG_STAGE_FETCH;
        if (detail) {
            detail(part, ASSET_COUNT, CAPYAI_FG_PHASE_VERIFY,
                   0u, asset->bytes, progress_ctx);
        }
        if (bytes != asset->bytes || !matches_digest(buffer, bytes, asset->sha256))
            return CAPYAI_FG_STAGE_INTEGRITY;
        pack->position = part_position(part);
        if (detail) {
            detail(part, ASSET_COUNT, CAPYAI_FG_PHASE_WRITE,
                   0u, bytes, progress_ctx);
        }
        if (transfer_part_observed(pack, buffer, bytes, 1, part,
                                   CAPYAI_FG_PHASE_WRITE, detail,
                                   progress_ctx) != 0)
            return CAPYAI_FG_STAGE_STORAGE;
    }
    return CAPYAI_FG_STAGE_OK;
}

static int stage_assets(capyai_fg_fetch_fn fetch, void *ctx, void *buffer,
                        capyai_fg_progress_fn progress,
                        capyai_fg_detail_progress_fn detail, void *progress_ctx)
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
#ifdef CAPYOS_HAVE_FUNCTIONGEMMA
    size_t runtime_bytes = 0;
    if (capyai_fg_read_worker(buffer, CAPY_FG_PART_BYTES, &runtime_bytes)) {
        static const struct vfs_metadata runtime_mode = {0, 0, 0500};
        runtime_bytes = (uintptr_t)_binary_capyai_model_elf_end -
                        (uintptr_t)_binary_capyai_model_elf_start;
        if (!runtime_bytes || runtime_bytes > CAPY_FG_PART_BYTES ||
            publish_file(STORE_WORKER, _binary_capyai_model_elf_start, runtime_bytes) ||
            vfs_set_metadata(STORE_WORKER, &runtime_mode) || sync_root() ||
            capyai_fg_read_worker(buffer, CAPY_FG_PART_BYTES, &runtime_bytes))
            return CAPYAI_FG_STAGE_STORAGE;
    }
#endif
    struct file *pack = open_pack_for_staging();
    if (!pack)
        return CAPYAI_FG_STAGE_STORAGE;
    int ready = capyai_fg_store_ready();
    if (!ready && remove_file_if_present(STORE_READY) != 0) {
        (void)vfs_close(pack);
        return CAPYAI_FG_STAGE_STORAGE;
    }
    const int written = write_assets(pack, fetch, ctx, buffer, &ready,
                                     progress, detail, progress_ctx);
    if (vfs_close(pack) != 0)
        return CAPYAI_FG_STAGE_STORAGE;
    if (written != CAPYAI_FG_STAGE_OK)
        return written;
    if (!ready) {
        if (detail) {
            detail(ASSET_COUNT, ASSET_COUNT, CAPYAI_FG_PHASE_SEAL,
                   0u, 0u, progress_ctx);
        }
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

int capyai_fg_store_stage_observed(capyai_fg_fetch_fn fetch, void *ctx, void *buffer,
                                   size_t buffer_bytes, capyai_fg_progress_fn progress,
                                   capyai_fg_detail_progress_fn detail,
                                   void *progress_ctx)
{
    if (!fetch || !buffer || buffer_bytes < CAPY_FG_PART_BYTES)
        return CAPYAI_FG_STAGE_INVALID;
    if (__atomic_test_and_set(&stage_lock, __ATOMIC_ACQUIRE))
        return CAPYAI_FG_STAGE_BUSY;
    const int rc = stage_assets(fetch, ctx, buffer, progress, detail, progress_ctx);
    if (rc == CAPYAI_FG_STAGE_OK && progress) progress(ASSET_COUNT, ASSET_COUNT, progress_ctx);
    __atomic_clear(&stage_lock, __ATOMIC_RELEASE);
    return rc;
}

int capyai_fg_store_stage_progress(capyai_fg_fetch_fn fetch, void *ctx, void *buffer,
                                   size_t buffer_bytes, capyai_fg_progress_fn progress,
                                   void *progress_ctx)
{
    return capyai_fg_store_stage_observed(fetch, ctx, buffer, buffer_bytes,
                                          progress, NULL, progress_ctx);
}

int capyai_fg_store_stage(capyai_fg_fetch_fn fetch, void *ctx, void *buffer, size_t bytes)
{
    return capyai_fg_store_stage_progress(fetch, ctx, buffer, bytes, NULL, NULL);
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

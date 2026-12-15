#include "fs/buffer.h"
#include "kernel/log/klog.h"

#ifndef BUFFER_HASH_SIZE
#define BUFFER_HASH_SIZE 512
#endif

#define BUFFER_RA_BATCH_MAX 8u
static uint8_t g_ra_batch_buf[BUFFER_RA_BATCH_MAX * BUFFER_BLOCK_SIZE];

static struct buffer_head buffer_cache[BUFFER_CACHE_MAX];
static struct buffer_head *hash_table[BUFFER_HASH_SIZE];
static struct buffer_head *lru_head;
static struct buffer_head *lru_tail;
static int cache_initialized = 0;
static uint32_t g_last_error_block_no = 0;
static int g_last_error_valid = 0;
static int g_last_error_code = 0;
static struct buffer_cache_stats g_buffer_cache_stats;

/* Slice 3E.4.C (2026-05-25) — local `dbg_putc`/`dbg_puts`/`dbg_hex32`
 * helpers removed. The diagnostic stream now routes through
 * `klog(KLOG_WARN, ...)` / `klog_hex(KLOG_WARN, ...)` so the trace
 * lands in the in-memory klog ring (persisted by the kernel logger
 * service) instead of the QEMU-only port 0xE9 debug console. */

static inline uint32_t buffer_hash(struct block_device *dev, uint32_t block_no) {
    uintptr_t key = (uintptr_t)dev;
    key ^= block_no * 2654435761u;
    return (uint32_t)(key % BUFFER_HASH_SIZE);
}

static void lru_remove(struct buffer_head *bh) {
    if (!bh) return;
    if (bh->lru_prev) {
        bh->lru_prev->lru_next = bh->lru_next;
    } else {
        lru_head = bh->lru_next;
    }
    if (bh->lru_next) {
        bh->lru_next->lru_prev = bh->lru_prev;
    } else {
        lru_tail = bh->lru_prev;
    }
    bh->lru_prev = bh->lru_next = NULL;
}

static void lru_insert_front(struct buffer_head *bh) {
    bh->lru_prev = NULL;
    bh->lru_next = lru_head;
    if (lru_head) {
        lru_head->lru_prev = bh;
    } else {
        lru_tail = bh;
    }
    lru_head = bh;
}

static struct buffer_head *hash_lookup(struct block_device *dev, uint32_t block_no) {
    uint32_t index = buffer_hash(dev, block_no);
    struct buffer_head *bh = hash_table[index];
    while (bh) {
        if (bh->dev == dev && bh->block_no == block_no) {
            return bh;
        }
        bh = bh->hash_next;
    }
    return NULL;
}

static void hash_remove(struct buffer_head *bh) {
    if (!bh) return;
    uint32_t index = buffer_hash(bh->dev, bh->block_no);
    struct buffer_head **link = &hash_table[index];
    while (*link) {
        if (*link == bh) {
            *link = bh->hash_next;
            bh->hash_next = NULL;
            return;
        }
        link = &(*link)->hash_next;
    }
}

static void hash_insert(struct buffer_head *bh) {
    uint32_t index = buffer_hash(bh->dev, bh->block_no);
    bh->hash_next = hash_table[index];
    hash_table[index] = bh;
}

static struct buffer_head *buffer_evict(void) {
    struct buffer_head *bh = lru_tail;
    while (bh && (bh->refcount || bh->wal_pinned)) {
        bh = bh->lru_prev;
    }
    if (!bh) {
        return NULL;
    }
    lru_remove(bh);
    if (bh->dirty && bh->valid) {
        buffer_write_back(bh);
    }
    if (bh->valid || bh->dev) {
        g_buffer_cache_stats.evictions++;
    }
    hash_remove(bh);
    bh->dev = NULL;
    bh->block_no = 0;
    bh->dirty = 0;
    bh->valid = 0;
    bh->wal_pinned = 0;
    return bh;
}

void buffer_cache_init(void) {
    if (cache_initialized) {
        return;
    }
    for (size_t i = 0; i < BUFFER_CACHE_MAX; ++i) {
        struct buffer_head *bh = &buffer_cache[i];
        bh->dev = NULL;
        bh->block_no = 0;
        bh->dirty = 0;
        bh->valid = 0;
        bh->wal_pinned = 0;
        bh->refcount = 0;
        bh->hash_next = NULL;
        bh->lru_prev = NULL;
        bh->lru_next = NULL;
        lru_insert_front(bh);
    }
    for (size_t i = 0; i < BUFFER_HASH_SIZE; ++i) {
        hash_table[i] = NULL;
    }
    g_buffer_cache_stats.capacity = BUFFER_CACHE_MAX;
    g_buffer_cache_stats.valid = 0;
    g_buffer_cache_stats.dirty = 0;
    g_buffer_cache_stats.pinned = 0;
    g_buffer_cache_stats.hits = 0;
    g_buffer_cache_stats.misses = 0;
    g_buffer_cache_stats.evictions = 0;
    g_buffer_cache_stats.writebacks = 0;
    g_buffer_cache_stats.read_errors = 0;
    g_buffer_cache_stats.write_errors = 0;
    g_buffer_cache_stats.readaheads = 0;
    g_buffer_cache_stats.writeback_passes = 0;
    cache_initialized = 1;
}

struct buffer_head *buffer_get(struct block_device *dev, uint32_t block_no) {
    if (!cache_initialized) {
        buffer_cache_init();
    }
    if (!dev || dev->block_size != BUFFER_BLOCK_SIZE) {
        return NULL;
    }

    struct buffer_head *bh = hash_lookup(dev, block_no);
    if (bh) {
        g_buffer_cache_stats.hits++;
        if (bh->refcount == 0) {
            lru_remove(bh);
        }
        bh->refcount++;
        return bh;
    }
    g_buffer_cache_stats.misses++;

    bh = buffer_evict();
    if (!bh) {
        klog(KLOG_WARN, "[buf] evict none");
        return NULL;
    }

    bh->dev = dev;
    bh->block_no = block_no;
    bh->refcount = 1;

    if (block_device_read(dev, block_no, bh->data) != 0) {
        g_buffer_cache_stats.read_errors++;
        /* Slice 3E.4.C audit: read-failure context, formerly emitted
         * as a single chained dbg_* line. The three values now land
         * as three separate klog_hex entries so each can be parsed
         * individually downstream. */
        klog_hex(KLOG_WARN, "[buf] read fail blk=", (uint64_t)block_no);
        klog_hex(KLOG_WARN, "[buf] read fail bsz=",
                 (uint64_t)dev->block_size);
        klog_hex(KLOG_WARN, "[buf] read fail bcnt=",
                 (uint64_t)dev->block_count);
        bh->dev = NULL;
        bh->refcount = 0;
        lru_insert_front(bh);
        return NULL;
    }

    bh->valid = 1;
    bh->dirty = 0;
    bh->wal_pinned = 0;
    hash_insert(bh);
    return bh;
}

void buffer_mark_dirty(struct buffer_head *bh) {
    if (bh) {
        bh->dirty = 1;
    }
}

int buffer_write_back(struct buffer_head *bh) {
    if (!bh || !bh->dev || !bh->dirty || !bh->valid) {
        return 0;
    }
    int rc = block_device_write(bh->dev, bh->block_no, bh->data);
    if (rc != 0) {
        g_buffer_cache_stats.write_errors++;
        return rc;
    }
    bh->dirty = 0;
    g_buffer_cache_stats.writebacks++;
    return 0;
}

void buffer_release(struct buffer_head *bh) {
    if (!bh || !bh->refcount) {
        return;
    }
    bh->refcount--;
    if (bh->refcount == 0) {
        lru_insert_front(bh);
    }
}

#define BUFFER_SYNC_RUN_BLOCKS 16u
static uint8_t g_sync_run_buf[BUFFER_SYNC_RUN_BLOCKS * BUFFER_BLOCK_SIZE];
static unsigned char g_sync_run_busy = 0;

static void buffer_copy_block(uint8_t *dst, const uint8_t *src) {
    uint64_t *d = (uint64_t *)(void *)dst;
    const uint64_t *s = (const uint64_t *)(const void *)src;
    for (size_t i = 0; i < BUFFER_BLOCK_SIZE / 8u; ++i) {
        d[i] = s[i];
    }
}

static int buffer_cache_sync_filtered(struct block_device *dev,
                                      int include_pinned,
                                      int track_last_error) {
    if (!cache_initialized) {
        buffer_cache_init();
    }
    if (track_last_error) {
        g_last_error_valid = 0;
        g_last_error_block_no = 0;
        g_last_error_code = 0;
    }
    if (!dev) {
        return 0;
    }
    struct buffer_head *dirty[BUFFER_CACHE_MAX];
    size_t count = 0u;
    for (size_t i = 0; i < BUFFER_CACHE_MAX; ++i) {
        struct buffer_head *bh = &buffer_cache[i];
        if (bh->dev == dev && bh->valid && bh->dirty &&
            (include_pinned || !bh->wal_pinned)) {
            dirty[count++] = bh;
        }
    }
    for (size_t i = 1u; i < count; ++i) {
        struct buffer_head *key = dirty[i];
        size_t j = i;
        while (j > 0u && dirty[j - 1u]->block_no > key->block_no) {
            dirty[j] = dirty[j - 1u];
            j--;
        }
        dirty[j] = key;
    }

    uint32_t max_run = 1u;
    if (dev->ops && dev->ops->write_run_ex && dev->ops->write_run_max >= 2u) {
        max_run = dev->ops->write_run_max;
        if (max_run > BUFFER_SYNC_RUN_BLOCKS) {
            max_run = BUFFER_SYNC_RUN_BLOCKS;
        }
    }

    int rc = 0;
    size_t single_ops = 0u;
    for (size_t idx = 0u; idx < count;) {
        uint32_t run_len = 1u;
        uint32_t base_blk = dirty[idx]->block_no;
        while (idx + run_len < count && run_len < max_run &&
               dirty[idx + run_len]->block_no == base_blk + run_len) {
            run_len++;
        }
        if (run_len >= 2u && max_run >= 2u &&
            !__atomic_test_and_set(&g_sync_run_busy, __ATOMIC_ACQUIRE)) {
            for (uint32_t k = 0u; k < run_len; ++k) {
                buffer_copy_block(
                    g_sync_run_buf + (size_t)k * BUFFER_BLOCK_SIZE,
                    dirty[idx + k]->data);
            }
            int run_rc = block_device_write_run(dev, base_blk, run_len,
                                                g_sync_run_buf);
            __atomic_clear(&g_sync_run_busy, __ATOMIC_RELEASE);
            if (run_rc == 0) {
                for (uint32_t k = 0u; k < run_len; ++k) {
                    dirty[idx + k]->dirty = 0;
                }
                g_buffer_cache_stats.writebacks += run_len;
                idx += run_len;
                if (idx < count) block_device_yield();
                continue;
            }
        }
        for (uint32_t k = 0u; k < run_len; ++k) {
            struct buffer_head *bh = dirty[idx + k];
            int wrc = buffer_write_back(bh);
            if (wrc != 0) {
                rc = -1;
                if (track_last_error && !g_last_error_valid) {
                    g_last_error_valid = 1;
                    g_last_error_block_no = bh->block_no;
                    g_last_error_code = wrc;
                }
            }
            if ((++single_ops & 3u) == 0u) block_device_yield();
        }
        idx += run_len;
    }
    return rc;
}

int buffer_cache_sync(struct block_device *dev) {
    return buffer_cache_sync_filtered(dev, 1, 1);
}

int buffer_cache_sync_range(struct block_device *dev, uint32_t first_block,
                            uint32_t count) {
    if (!dev || count == 0) {
        return 0;
    }
    int rc = 0;
    for (uint32_t i = 0; i < count; ++i) {
        struct buffer_head *bh = hash_lookup(dev, first_block + i);
        if (bh && bh->valid && bh->dirty) {
            if (buffer_write_back(bh) != 0) {
                rc = -1;
            }
        }
    }
    return rc;
}

void buffer_cache_invalidate_range(struct block_device *dev,
                                   uint32_t first_block, uint32_t count) {
    if (!dev || count == 0) {
        return;
    }
    for (uint32_t i = 0; i < count; ++i) {
        struct buffer_head *bh = hash_lookup(dev, first_block + i);
        if (!bh) {
            continue;
        }
        hash_remove(bh);
        if (bh->refcount == 0) {
            lru_remove(bh);
        }
        bh->dev = NULL;
        bh->block_no = 0;
        bh->dirty = 0;
        bh->valid = 0;
        bh->wal_pinned = 0;
        bh->hash_next = NULL;
        if (bh->refcount == 0) {
            lru_insert_front(bh);
        }
    }
}

void buffer_cache_invalidate(struct block_device *dev) {
    if (!dev) {
        return;
    }
    for (size_t i = 0; i < BUFFER_CACHE_MAX; ++i) {
        struct buffer_head *bh = &buffer_cache[i];
        if (bh->dev != dev) {
            continue;
        }
        hash_remove(bh);
        if (bh->refcount == 0) {
            lru_remove(bh);
        }
        bh->dev = NULL;
        bh->block_no = 0;
        bh->dirty = 0;
        bh->valid = 0;
        bh->wal_pinned = 0;
        bh->hash_next = NULL;
        if (bh->refcount == 0) {
            lru_insert_front(bh);
        }
    }
}

void buffer_cache_stats_get(struct buffer_cache_stats *out) {
    if (!out) {
        return;
    }
    if (!cache_initialized) {
        buffer_cache_init();
    }
    *out = g_buffer_cache_stats;
    out->capacity = BUFFER_CACHE_MAX;
    out->valid = 0;
    out->dirty = 0;
    out->pinned = 0;
    for (size_t i = 0; i < BUFFER_CACHE_MAX; ++i) {
        const struct buffer_head *bh = &buffer_cache[i];
        if (bh->valid) {
            out->valid++;
        }
        if (bh->dirty) {
            out->dirty++;
        }
        if (bh->refcount != 0 || bh->wal_pinned != 0) {
            out->pinned++;
        }
    }
}

int buffer_cache_last_error_block(uint32_t *out_block_no) {
    if (!out_block_no || !g_last_error_valid) {
        return -1;
    }
    *out_block_no = g_last_error_block_no;
    return 0;
}

int buffer_cache_last_error_code(void) { return g_last_error_code; }

uint32_t buffer_cache_readahead(struct block_device *dev,
                                uint32_t start_block, uint32_t count) {
    if (!cache_initialized) {
        buffer_cache_init();
    }
    if (!dev || dev->block_size != BUFFER_BLOCK_SIZE || count == 0) {
        return 0;
    }
    uint32_t loaded = 0;
    uint32_t i = 0;
    int can_batch = (dev->ops && dev->ops->read_run_ex != NULL) ? 1 : 0;
    while (i < count) {
        if (start_block + i < start_block) {
            break; /* overflow guard */
        }
        uint32_t blk = start_block + i;
        if (dev->block_count && blk >= dev->block_count) {
            break;
        }
        struct buffer_head *cached = hash_lookup(dev, blk);
        if (cached) {
            g_buffer_cache_stats.hits++;
            if (cached->refcount == 0) {
                lru_remove(cached);
                lru_insert_front(cached);
            }
            loaded++;
            i++;
            continue;
        }
        if (can_batch) {
            uint32_t run_len = 1u;
            while (run_len < BUFFER_RA_BATCH_MAX && (i + run_len) < count) {
                if (start_block + i + run_len < blk) break;
                uint32_t nblk = start_block + i + run_len;
                if (dev->block_count && nblk >= dev->block_count) break;
                if (hash_lookup(dev, nblk) != NULL) break;
                run_len++;
            }
            if (run_len > 1u &&
                block_device_read_run(dev, blk, run_len, g_ra_batch_buf) == 0) {
                uint32_t inserted = 0u;
                for (uint32_t k = 0u; k < run_len; ++k) {
                    struct buffer_head *bh = buffer_evict();
                    if (!bh) break;
                    bh->dev = dev;
                    bh->block_no = blk + k;
                    bh->refcount = 0;
                    bh->valid = 1;
                    bh->dirty = 0;
                    bh->wal_pinned = 0;
                    const uint64_t *src64 = (const uint64_t *)(const void *)
                        (g_ra_batch_buf + (size_t)k * BUFFER_BLOCK_SIZE);
                    uint64_t *dst64 = (uint64_t *)(void *)bh->data;
                    for (size_t w = 0; w < BUFFER_BLOCK_SIZE / sizeof(uint64_t); ++w) {
                        dst64[w] = src64[w];
                    }
                    hash_insert(bh);
                    lru_insert_front(bh);
                    g_buffer_cache_stats.misses++;
                    inserted++;
                    loaded++;
                }
                if (inserted < run_len) break;
                i += run_len;
                continue;
            }
        }
        struct buffer_head *bh = buffer_get(dev, blk);
        if (!bh) {
            break;
        }
        buffer_release(bh);
        loaded++;
        i++;
    }
    g_buffer_cache_stats.readaheads += loaded;
    return loaded;
}

uint32_t buffer_cache_writeback_pass(struct block_device *dev,
                                     uint32_t max_blocks) {
    if (!cache_initialized) {
        buffer_cache_init();
    }
    if (max_blocks == 0) {
        return 0;
    }
    uint32_t written = 0;
    /* Walk LRU from tail (least recently used) so frequently re-touched
     * blocks have a chance to coalesce more writes before being flushed. */
    struct buffer_head *bh = lru_tail;
    while (bh && written < max_blocks) {
        struct buffer_head *prev = bh->lru_prev;
        if (bh->valid && bh->dirty && !bh->wal_pinned && (!dev || bh->dev == dev)) {
            int rc = buffer_write_back(bh);
            if (rc != 0) {
                /* error already counted in stats by buffer_write_back */
                break;
            }
            written++;
            if (written < max_blocks) block_device_yield();
        }
        bh = prev;
    }
    if (written > 0) {
        g_buffer_cache_stats.writeback_passes++;
    }
    return written;
}

uint32_t buffer_cache_dirty_count(struct block_device *dev) {
    if (!cache_initialized) {
        buffer_cache_init();
    }
    uint32_t count = 0;
    for (size_t i = 0; i < BUFFER_CACHE_MAX; ++i) {
        const struct buffer_head *bh = &buffer_cache[i];
        if (!bh->valid || !bh->dirty) continue;
        if (dev && bh->dev != dev) continue;
        count++;
    }
    return count;
}

void buffer_mark_wal_pinned(struct buffer_head *bh) {
    if (bh) {
        bh->dirty = 1;
        bh->wal_pinned = 1;
    }
}

uint32_t buffer_cache_wal_pinned_count(struct block_device *dev) {
    if (!cache_initialized) {
        buffer_cache_init();
    }
    uint32_t count = 0;
    for (size_t i = 0; i < BUFFER_CACHE_MAX; ++i) {
        const struct buffer_head *bh = &buffer_cache[i];
        if (!bh->valid || !bh->wal_pinned) continue;
        if (dev && bh->dev != dev) continue;
        count++;
    }
    return count;
}

int buffer_cache_sync_unpinned(struct block_device *dev) {
    return buffer_cache_sync_filtered(dev, 0, 0);
}

void buffer_cache_unpin_wal_device(struct block_device *dev) {
    if (!cache_initialized || !dev) {
        return;
    }
    for (size_t i = 0; i < BUFFER_CACHE_MAX; ++i) {
        struct buffer_head *bh = &buffer_cache[i];
        if (bh->dev == dev) {
            bh->wal_pinned = 0;
        }
    }
}

void buffer_cache_discard_wal_pinned(struct block_device *dev) {
    if (!cache_initialized || !dev) {
        return;
    }
    for (size_t i = 0; i < BUFFER_CACHE_MAX; ++i) {
        struct buffer_head *bh = &buffer_cache[i];
        if (bh->dev != dev || !bh->wal_pinned) {
            continue;
        }
        hash_remove(bh);
        if (bh->refcount == 0) {
            lru_remove(bh);
        }
        bh->dev = NULL;
        bh->block_no = 0;
        bh->dirty = 0;
        bh->valid = 0;
        bh->wal_pinned = 0;
        bh->hash_next = NULL;
        if (bh->refcount == 0) {
            lru_insert_front(bh);
        }
    }
}

uint32_t buffer_cache_collect_wal_pinned(struct block_device *dev,
                                         struct buffer_head **out_list,
                                         uint32_t max_out) {
    if (!cache_initialized) {
        buffer_cache_init();
    }
    if (!dev || !out_list || max_out == 0) {
        return 0;
    }
    uint32_t count = 0;
    for (size_t i = 0; i < BUFFER_CACHE_MAX; ++i) {
        struct buffer_head *bh = &buffer_cache[i];
        if (bh->dev == dev && bh->valid && bh->wal_pinned && bh->dirty) {
            if (count < max_out) {
                out_list[count++] = bh;
            }
        }
    }
    for (uint32_t i = 1; i < count; ++i) {
        struct buffer_head *key = out_list[i];
        uint32_t j = i;
        while (j > 0 && out_list[j - 1]->block_no > key->block_no) {
            out_list[j] = out_list[j - 1];
            j--;
        }
        out_list[j] = key;
    }
    return count;
}

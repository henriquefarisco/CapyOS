#include "internal/capyfs_v3_internal.h"

#define CAPYFS_V3_EXTENT_CACHE_SLOTS 16u
#define CAPYFS_V3_RA_MAX_EXTENTS 4u
#define CAPYFS_V3_EXTENT_MAX_BYTES \
    ((size_t)CAPYFS_V3_MAX_EXTENT_BLOCKS * CAPYFS_V3_BLOCK_SIZE)

struct v3_extent_cache_slot {
    const struct capyfs_v3_mount *mnt;
    uint64_t phys_block;
    uint32_t block_count;
    uint8_t data_mac[8];
    uint64_t lru_tick;
    int valid;
    uint8_t *data;
};

struct v3_ra_tracker {
    const struct capyfs_v3_mount *mnt;
    uint64_t ino;
    uint64_t cur_ext_lblk;
    uint64_t next_expected_lblk;
    uint32_t seq_run;
};

static struct v3_extent_cache_slot g_ext_cache[CAPYFS_V3_EXTENT_CACHE_SLOTS];
static struct v3_ra_tracker g_ra_tracker;
static uint64_t g_ext_lru_clock = 0ULL;
static struct capyfs_v3_extent_cache_stats g_ext_stats;

static int v3_extent_slot_matches(const struct v3_extent_cache_slot *s,
                                  const struct capyfs_v3_mount *mnt,
                                  const struct capy_extent_v3 *ext) {
    if (!s->valid || !s->data || s->mnt != mnt || !ext) {
        return 0;
    }
    if (s->phys_block != ext->phys_block ||
        s->block_count != ext->block_count ||
        ext->block_count == 0u ||
        ext->block_count > CAPYFS_V3_MAX_EXTENT_BLOCKS) {
        return 0;
    }
    return v3_memcmp_ct(s->data_mac, ext->data_mac, 8u) == 0 ? 1 : 0;
}

static int v3_extent_cache_contains(const struct capyfs_v3_mount *mnt,
                                    const struct capy_extent_v3 *ext) {
    for (uint32_t i = 0u; i < CAPYFS_V3_EXTENT_CACHE_SLOTS; ++i) {
        if (v3_extent_slot_matches(&g_ext_cache[i], mnt, ext)) {
            return 1;
        }
    }
    return 0;
}

int v3_extent_cache_lookup(const struct capyfs_v3_mount *mnt,
                           const struct capy_extent_v3 *ext,
                           uint8_t *out_buf) {
    if (!mnt || !ext || !out_buf || ext->block_count == 0u ||
        ext->block_count > CAPYFS_V3_MAX_EXTENT_BLOCKS) {
        return 0;
    }
    for (uint32_t i = 0u; i < CAPYFS_V3_EXTENT_CACHE_SLOTS; ++i) {
        struct v3_extent_cache_slot *s = &g_ext_cache[i];
        if (v3_extent_slot_matches(s, mnt, ext)) {
            s->lru_tick = ++g_ext_lru_clock;
            g_ext_stats.hits++;
            v3_memcpy(out_buf, s->data,
                      (size_t)ext->block_count * CAPYFS_V3_BLOCK_SIZE);
            return 1;
        }
    }
    g_ext_stats.misses++;
    return 0;
}

void v3_extent_cache_store(const struct capyfs_v3_mount *mnt,
                           const struct capy_extent_v3 *ext,
                           const uint8_t *verified_buf) {
    if (!mnt || !ext || !verified_buf || ext->block_count == 0u ||
        ext->block_count > CAPYFS_V3_MAX_EXTENT_BLOCKS) {
        return;
    }

    uint32_t target = 0u;
    uint64_t best_tick = UINT64_MAX;
    int found_empty = 0;

    for (uint32_t i = 0u; i < CAPYFS_V3_EXTENT_CACHE_SLOTS; ++i) {
        struct v3_extent_cache_slot *s = &g_ext_cache[i];
        if (s->valid && s->mnt == mnt && s->phys_block == ext->phys_block &&
            s->block_count == ext->block_count) {
            target = i;
            found_empty = 1;
            break;
        }
        if (!s->valid) {
            target = i;
            found_empty = 1;
            break;
        }
        if (s->lru_tick < best_tick) {
            best_tick = s->lru_tick;
            target = i;
        }
    }
    (void)found_empty;

    struct v3_extent_cache_slot *dst = &g_ext_cache[target];
    if (!dst->data) {
        dst->data = (uint8_t *)kalloc(CAPYFS_V3_EXTENT_MAX_BYTES);
        if (!dst->data) {
            return;
        }
    }
    size_t copy_bytes = (size_t)ext->block_count * CAPYFS_V3_BLOCK_SIZE;
    v3_memcpy(dst->data, verified_buf, copy_bytes);
    dst->mnt = mnt;
    dst->phys_block = ext->phys_block;
    dst->block_count = ext->block_count;
    v3_memcpy(dst->data_mac, ext->data_mac, 8u);
    dst->lru_tick = ++g_ext_lru_clock;
    dst->valid = 1;
}

void v3_extent_cache_invalidate_range(const struct capyfs_v3_mount *mnt,
                                      uint64_t phys_block,
                                      uint32_t block_count) {
    if (!mnt || block_count == 0u) {
        return;
    }
    uint64_t end = phys_block + (uint64_t)block_count;
    for (uint32_t i = 0u; i < CAPYFS_V3_EXTENT_CACHE_SLOTS; ++i) {
        struct v3_extent_cache_slot *s = &g_ext_cache[i];
        if (!s->valid || s->mnt != mnt) {
            continue;
        }
        uint64_t s_end = s->phys_block + (uint64_t)s->block_count;
        if (s->phys_block < end && phys_block < s_end) {
            s->valid = 0;
            v3_memzero(s->data_mac, sizeof(s->data_mac));
            g_ext_stats.invalidations++;
        }
    }
}

void v3_extent_cache_invalidate_mount(const struct capyfs_v3_mount *mnt) {
    if (!mnt) {
        return;
    }
    for (uint32_t i = 0u; i < CAPYFS_V3_EXTENT_CACHE_SLOTS; ++i) {
        struct v3_extent_cache_slot *s = &g_ext_cache[i];
        if (s->mnt == mnt) {
            if (s->valid) {
                g_ext_stats.invalidations++;
            }
            s->valid = 0;
            s->mnt = NULL;
            v3_memzero(s->data_mac, sizeof(s->data_mac));
            if (s->data) {
                v3_memzero(s->data, CAPYFS_V3_EXTENT_MAX_BYTES);
                kfree(s->data);
                s->data = NULL;
            }
        }
    }
    if (g_ra_tracker.mnt == mnt) {
        v3_memzero(&g_ra_tracker, sizeof(g_ra_tracker));
    }
}

static uint32_t v3_ra_window_for_run(uint32_t seq_run) {
    if (seq_run >= 4u) {
        return CAPYFS_V3_RA_MAX_EXTENTS;
    }
    if (seq_run >= 2u) {
        return 2u;
    }
    if (seq_run >= 1u) {
        return 1u;
    }
    return 0u;
}

void v3_extent_cache_maybe_prefetch(struct capyfs_v3_mount *mnt, uint64_t ino,
                                    const struct capy_inode_v3 *inode,
                                    const struct capy_extent_v3 *current_ext) {
    if (!mnt || !inode || !current_ext || current_ext->block_count == 0u) {
        return;
    }

    if (g_ra_tracker.mnt == mnt && g_ra_tracker.ino == ino &&
        g_ra_tracker.cur_ext_lblk == current_ext->logical_block) {
        /* Same extent accessed repeatedly across small read() calls. */
        return;
    }

    if (g_ra_tracker.mnt == mnt && g_ra_tracker.ino == ino &&
        current_ext->logical_block == g_ra_tracker.next_expected_lblk) {
        g_ra_tracker.seq_run++;
    } else {
        g_ra_tracker.mnt = mnt;
        g_ra_tracker.ino = ino;
        g_ra_tracker.seq_run = 0u;
    }
    g_ra_tracker.cur_ext_lblk = current_ext->logical_block;
    g_ra_tracker.next_expected_lblk =
        current_ext->logical_block + (uint64_t)current_ext->block_count;

    uint32_t ra_count = v3_ra_window_for_run(g_ra_tracker.seq_run);
    if (ra_count == 0u) {
        return;
    }

    uint8_t *ra_buf = (uint8_t *)kalloc(CAPYFS_V3_EXTENT_MAX_BYTES);
    if (!ra_buf) {
        return;
    }

    uint64_t probe_lblk = g_ra_tracker.next_expected_lblk;
    uint64_t max_lblk =
        (inode->size + CAPYFS_V3_BLOCK_SIZE - 1ULL) / CAPYFS_V3_BLOCK_SIZE;

    for (uint32_t step = 0u; step < ra_count && probe_lblk < max_lblk; ++step) {
        struct capy_extent_v3 next_ext;
        v3_memzero(&next_ext, sizeof(next_ext));
        if (v3_lookup_extent(mnt, ino, inode, probe_lblk, &next_ext) != 1) {
            break;
        }
        if (next_ext.block_count == 0u ||
            next_ext.block_count > CAPYFS_V3_MAX_EXTENT_BLOCKS) {
            break;
        }
        probe_lblk = next_ext.logical_block + (uint64_t)next_ext.block_count;
        if (v3_extent_cache_contains(mnt, &next_ext)) {
            continue;
        }
        if (buffer_cache_sync_range(mnt->dev, (uint32_t)next_ext.phys_block,
                                    next_ext.block_count) != 0) {
            break;
        }
        if (block_device_read_run(mnt->dev, (uint32_t)next_ext.phys_block,
                                  next_ext.block_count, ra_buf) != 0) {
            break;
        }
        uint8_t calc_mac[8];
        v3_compute_data_mac8(mnt, next_ext.phys_block, next_ext.block_count,
                             ra_buf, calc_mac);
        if (v3_memcmp_ct(calc_mac, next_ext.data_mac, 8u) != 0) {
            break;
        }
        v3_extent_cache_store(mnt, &next_ext, ra_buf);
        g_ext_stats.prefetches++;
    }

    kfree(ra_buf);
}

void capyfs_v3_extent_cache_stats(struct capyfs_v3_extent_cache_stats *out) {
    if (out) {
        *out = g_ext_stats;
    }
}

void capyfs_v3_extent_cache_reset_stats(void) {
    v3_memzero(&g_ext_stats, sizeof(g_ext_stats));
    v3_memzero(&g_ra_tracker, sizeof(g_ra_tracker));
}

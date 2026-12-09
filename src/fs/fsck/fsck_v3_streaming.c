#include "fs/capyfs_v3.h"
#include "fs/fsck.h"
#include "memory/kmem.h"
#include "security/crypt.h"
#include "security/sha256.h"

#include "../capyfs/v3/internal/capyfs_v3_internal.h"

#define FSCK_V3_WINDOW_AGS 32u /* 32 AGs = 4 GiB window = 128 KiB bitmap */
#define V3_DOM_ROOTMAC     2u
#define V3_DOM_AGHDR       3u
#define V3_DOM_BMAP        4u
#define V3_DOM_REFCNT      5u
#define V3_DOM_INODE       6u
#define V3_DOM_BTREE       7u

struct fsck_v3_state {
    struct block_device *dev;
    struct capy_super_v3 super;
    uint8_t k_meta[32];
    uint8_t k_data[32];
    uint8_t k_dir[16];
    int     auth_keyed;
    struct fsck_result *res;
    uint8_t *win_seen;   /* 32 * 4096 = 128 KiB */
    uint8_t *win_shared; /* 32 * 4096 = 128 KiB? NO: keep compact bitset or 4K per-AG scan! */
    uint8_t *ag_buf;     /* 4 KiB */
    uint8_t *bmap_buf;   /* 4 KiB */
    uint8_t *ino_buf;    /* 4 KiB */
    uint8_t *tree_buf;   /* 3 * 4 KiB = 12 KiB for 3-level B+Tree traversal */
    uint32_t win_ag_start;
    uint32_t win_ag_end;
    int      first_pass;
    uint64_t total_blocks_referenced;
};

static void fsck3_add_err(struct fsck_result *r, enum fsck_error_type t,
                          uint32_t ino, uint32_t blk, uint32_t detail) {
    if (r->error_count < FSCK_MAX_ERRORS) {
        struct fsck_error *e = &r->errors[r->error_count++];
        e->type = t;
        e->inode = ino;
        e->block = blk;
        e->detail = detail;
    }
    r->clean = 0;
}

static void fsck3_meta_mac16(const struct fsck_v3_state *st, uint32_t domain,
                             uint64_t id, const void *buf, size_t len,
                             uint8_t out16[16]) {
    struct capyfs_v3_mount fake;
    v3_memcpy(fake.k_meta, st->k_meta, 32u);
    v3_compute_meta_mac16(&fake, domain, id, buf, len, out16);
}

static int fsck3_read_agh(struct fsck_v3_state *st, uint32_t ag_id,
                          struct capy_ag_header_v3 *out) {
    uint64_t base = v3_ag_base_block(&st->super, ag_id);
    if (block_device_read(st->dev, (uint32_t)base, out) != 0) return -1;
    if (out->magic != CAPYFS_V3_AG_MAGIC || out->ag_id != ag_id) return -1;
    uint32_t saved_crc = out->crc32c;
    uint8_t saved_mac[16];
    v3_memcpy(saved_mac, out->ag_mac, 16u);
    out->crc32c = 0u;
    v3_memzero(out->ag_mac, 16u);
    uint32_t calc_crc = v3_crc32c(out, sizeof(*out));
    out->crc32c = calc_crc;
    if (calc_crc != saved_crc) return -1;

    uint8_t expect[16];
    fsck3_meta_mac16(st, V3_DOM_AGHDR, ag_id, out, sizeof(*out), expect);
    v3_memcpy(out->ag_mac, saved_mac, 16u);
    return v3_memcmp_ct(expect, saved_mac, 16u) == 0 ? 0 : -1;
}

static int fsck3_is_shared_in_ag(struct fsck_v3_state *st, uint32_t ag_id,
                                 uint64_t phys_blk) {
    uint64_t base = v3_ag_base_block(&st->super, ag_id);
    if (block_device_read(st->dev, (uint32_t)(base + 2ULL), st->bmap_buf) != 0) {
        return 0;
    }
    const struct capy_reflink_block_v3 *rb =
        (const struct capy_reflink_block_v3 *)st->bmap_buf;
    if (rb->magic != CAPYFS_V3_REFLINK_MAGIC ||
        rb->entry_count > CAPYFS_V3_REFLINK_MAX_ENTRIES) {
        return 0;
    }
    for (uint32_t i = 0; i < rb->entry_count; ++i) {
        uint64_t s = rb->entries[i].phys_block;
        uint64_t e = s + rb->entries[i].block_count;
        if (phys_blk >= s && phys_blk < e && rb->entries[i].refcount >= 2u) {
            return 1;
        }
    }
    return 0;
}

static int fsck3_mark_phys_range(struct fsck_v3_state *st, uint64_t ino,
                                 uint64_t phys_start, uint32_t count) {
    if (count == 0u || phys_start < st->super.ag_start ||
        phys_start + count > st->super.block_count - 1ULL) {
        if (st->first_pass) {
            fsck3_add_err(st->res, FSCK_ERR_BAD_INODE_LINK, (uint32_t)ino,
                          (uint32_t)phys_start, count);
        }
        return -1;
    }
    for (uint32_t i = 0; i < count; ++i) {
        uint64_t p = phys_start + i;
        uint64_t rel_global = p - st->super.ag_start;
        uint32_t ag = (uint32_t)(rel_global / st->super.ag_blocks);
        uint32_t in_ag = (uint32_t)(rel_global % st->super.ag_blocks);
        if (ag < st->win_ag_start || ag >= st->win_ag_end) continue;

        uint32_t win_local_ag = ag - st->win_ag_start;
        uint8_t *slice = st->win_seen + (size_t)win_local_ag * CAPYFS_V3_BLOCK_SIZE;
        uint8_t mask = (uint8_t)(1u << (in_ag % 8u));
        if (slice[in_ag / 8u] & mask) {
            if (!fsck3_is_shared_in_ag(st, ag, p)) {
                fsck3_add_err(st->res, FSCK_ERR_CROSS_LINKED, (uint32_t)ino,
                              (uint32_t)p, 0u);
                st->res->cross_linked++;
                return -1;
            }
        } else {
            slice[in_ag / 8u] |= mask;
            st->total_blocks_referenced++;
        }
    }
    return 0;
}

static int fsck3_walk_btree(struct fsck_v3_state *st, uint64_t ino,
                            uint64_t blk, uint16_t level, uint32_t depth_slot,
                            const uint8_t expect_mac8[8]) {
    if (depth_slot >= 3u) return -1;
    if (fsck3_mark_phys_range(st, ino, blk, 1u) != 0) return -1;

    struct capy_btree_node_v3 *node =
        (struct capy_btree_node_v3 *)(st->tree_buf +
                                      (size_t)depth_slot * CAPYFS_V3_BLOCK_SIZE);
    if (block_device_read(st->dev, (uint32_t)blk, node) != 0) {
        if (st->first_pass) {
            fsck3_add_err(st->res, FSCK_ERR_BAD_INODE_LINK, (uint32_t)ino,
                          (uint32_t)blk, 0u);
        }
        return -1;
    }
    if (node->hdr.magic != CAPYFS_V3_BTREE_MAGIC ||
        node->hdr.level != level ||
        node->hdr.owner_ino != ino ||
        node->hdr.count > CAPYFS_V3_BTREE_FANOUT) {
        if (st->first_pass) {
            fsck3_add_err(st->res, FSCK_ERR_BAD_INODE_LINK, (uint32_t)ino,
                          (uint32_t)blk, 1u);
        }
        return -1;
    }
    if (st->first_pass) {
        uint32_t saved_crc = node->hdr.crc32c;
        uint8_t saved_mac[16];
        v3_memcpy(saved_mac, node->hdr.node_mac, 16u);
        node->hdr.crc32c = 0u;
        v3_memzero(node->hdr.node_mac, 16u);
        uint32_t calc_crc = v3_crc32c(node, sizeof(*node));
        node->hdr.crc32c = calc_crc;
        uint8_t calc_mac[16];
        fsck3_meta_mac16(st, V3_DOM_BTREE, blk, node, sizeof(*node), calc_mac);
        v3_memcpy(node->hdr.node_mac, saved_mac, 16u);
        if (calc_crc != saved_crc ||
            v3_memcmp_ct(calc_mac, saved_mac, 16u) != 0 ||
            (expect_mac8 && v3_memcmp_ct(calc_mac, expect_mac8, 8u) != 0)) {
            fsck3_add_err(st->res, FSCK_ERR_BAD_INODE_LINK, (uint32_t)ino,
                          (uint32_t)blk, 2u);
            return -1;
        }
    }

    int rc = 0;
    if (level == 0u) {
        for (uint16_t i = 0; i < node->hdr.count; ++i) {
            if (fsck3_mark_phys_range(st, ino, node->u.extents[i].phys_block,
                                      node->u.extents[i].block_count) != 0) {
                rc = -1;
            }
        }
    } else {
        for (uint16_t i = 0; i < node->hdr.count; ++i) {
            if (fsck3_walk_btree(st, ino, node->u.ptrs[i].child_block,
                                 (uint16_t)(level - 1u), depth_slot + 1u,
                                 node->u.ptrs[i].child_mac) != 0) {
                rc = -1;
            }
        }
    }
    return rc;
}

static int fsck3_scan_inode_extents(struct fsck_v3_state *st, uint64_t ino,
                                    const struct capy_inode_v3 *inode) {
    if (inode->fork_type == CAPYFS_V3_FORK_INLINE) {
        return inode->size <= CAPYFS_V3_INLINE_MAX ? 0 : -1;
    }
    if (inode->fork_type == CAPYFS_V3_FORK_EXTENTS) {
        if (inode->extent_count > CAPYFS_V3_INLINE_EXTENTS) return -1;
        const struct capy_extent_v3 *exts =
            (const struct capy_extent_v3 *)inode->fork;
        int rc = 0;
        for (uint16_t i = 0; i < inode->extent_count; ++i) {
            if (fsck3_mark_phys_range(st, ino, exts[i].phys_block,
                                      exts[i].block_count) != 0) {
                rc = -1;
            }
        }
        return rc;
    }
    if (inode->fork_type == CAPYFS_V3_FORK_BTREE) {
        const struct capy_btree_root_v3 *root =
            (const struct capy_btree_root_v3 *)inode->fork;
        if (root->height == 0u || root->height > 3u || root->root_block == 0ULL) {
            return -1;
        }
        return fsck3_walk_btree(st, ino, root->root_block,
                                (uint16_t)(root->height - 1u), 0u,
                                root->root_mac);
    }
    return -1;
}

static int fsck3_verify_inode_record(struct fsck_v3_state *st, uint64_t ino,
                                     const struct capy_inode_v3 *raw) {
    struct capy_inode_v3 copy = *raw;
    uint32_t saved_crc = copy.crc32c;
    uint8_t saved_mac[16], calc_mac[16];
    v3_memcpy(saved_mac, copy.inode_mac, 16u);
    copy.crc32c = 0u;
    v3_memzero(copy.inode_mac, 16u);
    uint32_t calc_crc = v3_crc32c(&copy, sizeof(copy));
    copy.crc32c = calc_crc;
    fsck3_meta_mac16(st, V3_DOM_INODE, ino, &copy, sizeof(copy), calc_mac);
    if (calc_crc != saved_crc || v3_memcmp_ct(calc_mac, saved_mac, 16u) != 0) {
        return -1;
    }
    return 0;
}

/* Pre-repair read-only completeness check: ensures every AG header, reflink
 * table, inode chunk block, allocated inode MAC, and extent B+Tree node is
 * readable and authentic BEFORE any repair bitmap write can touch the disk. */
static int fsck3_verify_repair_completeness(struct fsck_v3_state *st) {
    int saw_root = 0;
    st->win_ag_start = 0u;
    st->win_ag_end = 0u;
    st->first_pass = 1;

    for (uint32_t ag = 0; ag < st->super.ag_count; ++ag) {
        struct capy_ag_header_v3 *agh = (struct capy_ag_header_v3 *)st->ag_buf;
        if (fsck3_read_agh(st, ag, agh) != 0 ||
            agh->inode_chunk_count > CAPYFS_V3_MAX_INODE_CHUNKS_PER_AG) {
            fsck3_add_err(st->res, FSCK_ERR_BAD_SUPERBLOCK, 0,
                          (uint32_t)v3_ag_base_block(&st->super, ag), ag);
            return -1;
        }
        uint64_t base = v3_ag_base_block(&st->super, ag);
        if (block_device_read(st->dev, (uint32_t)(base + 2ULL),
                              st->bmap_buf) != 0) {
            fsck3_add_err(st->res, FSCK_ERR_BAD_SUPERBLOCK, 0,
                          (uint32_t)(base + 2ULL), ag);
            return -1;
        }

        uint8_t refcnt_mac[16];
        fsck3_meta_mac16(st, V3_DOM_REFCNT, ag, st->bmap_buf,
                         CAPYFS_V3_BLOCK_SIZE, refcnt_mac);
        if (v3_memcmp_ct(refcnt_mac, agh->refcnt_mac, sizeof(refcnt_mac)) != 0) {
            fsck3_add_err(st->res, FSCK_ERR_BAD_SUPERBLOCK, 0,
                          (uint32_t)(base + 2ULL), ag);
            return -1;
        }

        for (uint32_t c = 0; c < agh->inode_chunk_count; ++c) {
            uint64_t bmap64 = agh->inode_alloc_bmap[c];
            uint64_t chunk_start = base + agh->inode_chunk_blocks[c];
            if (agh->inode_chunk_blocks[c] < CAPYFS_V3_AG_META_BLOCKS ||
                agh->inode_chunk_blocks[c] + CAPYFS_V3_INODE_CHUNK_BLOCKS >
                    agh->span_blocks) {
                fsck3_add_err(st->res, FSCK_ERR_BAD_INODE_LINK, 0,
                              (uint32_t)chunk_start, c);
                return -1;
            }
            for (uint32_t blk_off = 0; blk_off < CAPYFS_V3_INODE_CHUNK_BLOCKS;
                 ++blk_off) {
                if (block_device_read(st->dev, (uint32_t)(chunk_start + blk_off),
                                      st->ino_buf) != 0) {
                    fsck3_add_err(st->res, FSCK_ERR_BAD_INODE_LINK, 0,
                                  (uint32_t)(chunk_start + blk_off), 0u);
                    return -1;
                }
                const struct capy_inode_v3 *arr =
                    (const struct capy_inode_v3 *)st->ino_buf;
                for (uint32_t s = 0; s < CAPYFS_V3_INODES_PER_BLOCK; ++s) {
                    uint32_t in_chunk =
                        blk_off * CAPYFS_V3_INODES_PER_BLOCK + s;
                    int alloc_bit = (int)((bmap64 >> in_chunk) & 1ULL);
                    uint64_t ino =
                        (uint64_t)ag * CAPYFS_V3_MAX_INODES_PER_AG +
                        (uint64_t)(c * CAPYFS_V3_INODES_PER_CHUNK + in_chunk) +
                        1ULL;
                    int has_data = (arr[s].mode != 0u || arr[s].links != 0u ||
                                    arr[s].size != 0ULL);
                    if (!has_data) {
                        if (alloc_bit) {
                            fsck3_add_err(st->res, FSCK_ERR_DOUBLE_ALLOC_INODE,
                                          (uint32_t)ino, 0, 0);
                            return -1;
                        }
                        continue;
                    }
                    if (!alloc_bit ||
                        fsck3_verify_inode_record(st, ino, &arr[s]) != 0 ||
                        fsck3_scan_inode_extents(st, ino, &arr[s]) != 0) {
                        fsck3_add_err(st->res, FSCK_ERR_BAD_INODE_LINK,
                                      (uint32_t)ino, 0, 3u);
                        return -1;
                    }
                    if (ino == CAPYFS_V3_ROOT_INO &&
                        (arr[s].mode & VFS_MODE_DIR) != 0u) {
                        saw_root = 1;
                    }
                }
            }
        }
    }

    if (!saw_root) {
        fsck3_add_err(st->res, FSCK_ERR_BAD_ROOT, 1u, 0, 0);
        return -1;
    }
    return 0;
}

static int fsck3_run_engine(struct block_device *dev,
                            struct fsck_result *result, int repair_mode) {
    if (!dev || !result || dev->block_size != CAPYFS_V3_BLOCK_SIZE) return -1;
    if (!repair_mode) {
        v3_memzero(result, sizeof(*result));
        result->clean = 1;
    } else {
        result->repaired = 0;
    }

    buffer_cache_sync(dev);

    /* Strictly bounded heap budget: 128 KiB window + 24 KiB scratch = 152 KiB total! */
    struct fsck_v3_state *st = (struct fsck_v3_state *)kmalloc(sizeof(*st));
    uint8_t *win_seen =
        (uint8_t *)kmalloc((size_t)FSCK_V3_WINDOW_AGS * CAPYFS_V3_BLOCK_SIZE);
    uint8_t *scratch = (uint8_t *)kmalloc(6u * CAPYFS_V3_BLOCK_SIZE);
    if (!st || !win_seen || !scratch) {
        if (st) kfree(st);
        if (win_seen) kfree(win_seen);
        if (scratch) kfree(scratch);
        return -1;
    }
    v3_memzero(st, sizeof(*st));
    st->dev = dev;
    st->res = result;
    st->win_seen = win_seen;
    st->ag_buf = scratch;
    st->bmap_buf = scratch + CAPYFS_V3_BLOCK_SIZE;
    st->ino_buf = scratch + 2u * CAPYFS_V3_BLOCK_SIZE;
    st->tree_buf = scratch + 3u * CAPYFS_V3_BLOCK_SIZE;

    if (capyfs_v3_probe_super(dev, &st->super) != 0) {
        if (!repair_mode) fsck3_add_err(result, FSCK_ERR_BAD_SUPERBLOCK, 0, 0, 0);
        kfree(scratch);
        kfree(win_seen);
        kfree(st);
        return -1;
    }

    v3_derive_keys(st->super.volume_uuid, st->k_meta, st->k_data, st->k_dir,
                   &st->auth_keyed);
    if (!(st->super.flags & CAPYFS_V3_SUPER_FLAG_AUTH_MAC) && st->auth_keyed) {
        static const uint8_t fallback_seed[] = "capyfs-v3-unkeyed-merkle-domain!";
        uint8_t ctx[32], dir_full[32];
        v3_memcpy(ctx, st->super.volume_uuid, 16u);
        v3_memcpy(ctx + 16u, "META-V3-KEY-DER!", 16u);
        crypt_hmac_sha256(fallback_seed, 32u, ctx, sizeof(ctx), st->k_meta);
        v3_memcpy(ctx + 16u, "DATA-V3-KEY-DER!", 16u);
        crypt_hmac_sha256(fallback_seed, 32u, ctx, sizeof(ctx), st->k_data);
        v3_memcpy(ctx + 16u, "DIRH-V3-KEY-DER!", 16u);
        crypt_hmac_sha256(fallback_seed, 32u, ctx, sizeof(ctx), dir_full);
        v3_memcpy(st->k_dir, dir_full, 16u);
        v3_memzero(ctx, sizeof(ctx));
        v3_memzero(dir_full, sizeof(dir_full));
        st->auth_keyed = 0;
    }

    /* Pass 0: Verify AG header Merkle chain & reference completeness */
    if (!repair_mode) {
        struct sha256_ctx sha;
        uint8_t ag_digest[32], expect_root_mac[16];
        sha256_init(&sha);
        for (uint32_t ag = 0; ag < st->super.ag_count; ++ag) {
            struct capy_ag_header_v3 *agh = (struct capy_ag_header_v3 *)st->ag_buf;
            if (fsck3_read_agh(st, ag, agh) != 0) {
                fsck3_add_err(result, FSCK_ERR_BAD_SUPERBLOCK, 0,
                              (uint32_t)v3_ag_base_block(&st->super, ag), ag);
                kfree(scratch);
                kfree(win_seen);
                kfree(st);
                return 0;
            }
            sha256_update(&sha, agh->ag_mac, sizeof(agh->ag_mac));
        }
        sha256_final(&sha, ag_digest);
        fsck3_meta_mac16(st, V3_DOM_ROOTMAC, st->super.txg, ag_digest,
                         sizeof(ag_digest), expect_root_mac);
        if (v3_memcmp_ct(expect_root_mac, st->super.root_tree_mac, 16u) != 0) {
            fsck3_add_err(result, FSCK_ERR_BAD_SUPERBLOCK, 0, 0, 1u);
            kfree(scratch);
            kfree(win_seen);
            kfree(st);
            return 0;
        }
    } else {
        if (fsck3_verify_repair_completeness(st) != 0) {
            kfree(scratch);
            kfree(win_seen);
            kfree(st);
            return -1;
        }
        st->total_blocks_referenced = 0ULL;
    }

    int root_ok = 0;
    st->total_blocks_referenced = st->super.ag_start + 1ULL;

    for (uint32_t win_start = 0; win_start < st->super.ag_count;
         win_start += FSCK_V3_WINDOW_AGS) {
        uint32_t win_end = win_start + FSCK_V3_WINDOW_AGS;
        if (win_end > st->super.ag_count) win_end = st->super.ag_count;
        st->win_ag_start = win_start;
        st->win_ag_end = win_end;
        st->first_pass = (win_start == 0u) ? 1 : 0;

        v3_memzero(win_seen, (size_t)(win_end - win_start) * CAPYFS_V3_BLOCK_SIZE);

        /* Pre-mark AG headers (0..2) and dynamic inode chunks inside this window */
        for (uint32_t ag = win_start; ag < win_end; ++ag) {
            struct capy_ag_header_v3 *agh = (struct capy_ag_header_v3 *)st->ag_buf;
            if (fsck3_read_agh(st, ag, agh) != 0) {
                kfree(scratch);
                kfree(win_seen);
                kfree(st);
                return -1;
            }
            uint64_t base = v3_ag_base_block(&st->super, ag);
            (void)fsck3_mark_phys_range(st, 0ULL, base, CAPYFS_V3_AG_META_BLOCKS);
            for (uint32_t c = 0; c < agh->inode_chunk_count; ++c) {
                (void)fsck3_mark_phys_range(
                    st, 0ULL, base + agh->inode_chunk_blocks[c],
                    CAPYFS_V3_INODE_CHUNK_BLOCKS);
            }
        }

        /* Stream across all allocated inode chunks across the volume */
        for (uint32_t ag = 0; ag < st->super.ag_count; ++ag) {
            struct capy_ag_header_v3 *agh = (struct capy_ag_header_v3 *)st->ag_buf;
            if (fsck3_read_agh(st, ag, agh) != 0) {
                fsck3_add_err(result, FSCK_ERR_BAD_SUPERBLOCK, 0,
                              (uint32_t)v3_ag_base_block(&st->super, ag), ag);
                if (repair_mode) {
                    kfree(scratch);
                    kfree(win_seen);
                    kfree(st);
                    return -1;
                }
                continue;
            }
            uint64_t base = v3_ag_base_block(&st->super, ag);

            for (uint32_t c = 0; c < agh->inode_chunk_count; ++c) {
                uint64_t bmap64 = agh->inode_alloc_bmap[c];
                uint64_t chunk_start = base + agh->inode_chunk_blocks[c];
                for (uint32_t blk_off = 0; blk_off < CAPYFS_V3_INODE_CHUNK_BLOCKS; ++blk_off) {
                    if (block_device_read(dev, (uint32_t)(chunk_start + blk_off),
                                          st->ino_buf) != 0) {
                        fsck3_add_err(result, FSCK_ERR_BAD_INODE_LINK, 0,
                                      (uint32_t)(chunk_start + blk_off), 0u);
                        if (repair_mode) {
                            kfree(scratch);
                            kfree(win_seen);
                            kfree(st);
                            return -1;
                        }
                        continue;
                    }
                    struct capy_inode_v3 *arr = (struct capy_inode_v3 *)st->ino_buf;
                    for (uint32_t s = 0; s < CAPYFS_V3_INODES_PER_BLOCK; ++s) {
                        uint32_t in_chunk = blk_off * CAPYFS_V3_INODES_PER_BLOCK + s;
                        int alloc_bit = (bmap64 >> in_chunk) & 1;
                        uint64_t ino = (uint64_t)ag * CAPYFS_V3_MAX_INODES_PER_AG +
                                       (uint64_t)(c * CAPYFS_V3_INODES_PER_CHUNK + in_chunk) + 1ULL;
                        struct capy_inode_v3 copy = arr[s];
                        int has_data = (copy.mode != 0u || copy.links != 0u || copy.size != 0ULL);

                        if (!has_data) {
                            if (st->first_pass && alloc_bit && !repair_mode) {
                                fsck3_add_err(result, FSCK_ERR_DOUBLE_ALLOC_INODE,
                                              (uint32_t)ino, 0, 0);
                            }
                            continue;
                        }

                        if (st->first_pass) {
                            if (!alloc_bit && !repair_mode) {
                                fsck3_add_err(result, FSCK_ERR_ORPHAN_INODE,
                                              (uint32_t)ino, 0, 0);
                                result->orphan_inodes++;
                            }
                            if (fsck3_verify_inode_record(st, ino, &copy) != 0) {
                                fsck3_add_err(result, FSCK_ERR_BAD_INODE_LINK,
                                              (uint32_t)ino, 0, 3u);
                                if (repair_mode) {
                                    kfree(scratch);
                                    kfree(win_seen);
                                    kfree(st);
                                    return -1;
                                }
                                continue;
                            }
                            if (ino == CAPYFS_V3_ROOT_INO && (copy.mode & VFS_MODE_DIR)) {
                                root_ok = 1;
                            }
                            if (!repair_mode) {
                                result->inodes_used++;
                                if (copy.mode & VFS_MODE_DIR) result->dirs_found++;
                                else result->files_found++;
                            }
                        }

                        if (fsck3_scan_inode_extents(st, ino, &arr[s]) != 0 &&
                            repair_mode) {
                            kfree(scratch);
                            kfree(win_seen);
                            kfree(st);
                            return -1;
                        }
                    }
                }
            }
        }

        /* Compare (or repair) every AG bitmap in this 32-AG window */
        for (uint32_t ag = win_start; ag < win_end; ++ag) {
            struct capy_ag_header_v3 *agh = (struct capy_ag_header_v3 *)st->ag_buf;
            if (fsck3_read_agh(st, ag, agh) != 0) {
                if (repair_mode) {
                    kfree(scratch);
                    kfree(win_seen);
                    kfree(st);
                    return -1;
                }
                continue;
            }
            uint64_t base = v3_ag_base_block(&st->super, ag);
            uint8_t *seen_slice =
                win_seen + (size_t)(ag - win_start) * CAPYFS_V3_BLOCK_SIZE;

            if (!repair_mode) {
                if (block_device_read(dev, (uint32_t)(base + 1ULL), st->bmap_buf) != 0) {
                    fsck3_add_err(result, FSCK_ERR_BAD_SUPERBLOCK, 0,
                                  (uint32_t)(base + 1ULL), 0);
                    continue;
                }
                uint8_t calc_bmac[16];
                fsck3_meta_mac16(st, V3_DOM_BMAP, ag, st->bmap_buf,
                                 CAPYFS_V3_BLOCK_SIZE, calc_bmac);
                if (v3_memcmp_ct(calc_bmac, agh->bmap_mac, 16u) != 0) {
                    fsck3_add_err(result, FSCK_ERR_ORPHAN_BLOCK, 0,
                                  (uint32_t)(base + 1ULL), 1u);
                }
                for (uint32_t b = 0; b < agh->span_blocks; ++b) {
                    int d_alloc = (st->bmap_buf[b / 8u] >> (b % 8u)) & 1;
                    int s_alloc = (seen_slice[b / 8u] >> (b % 8u)) & 1;
                    if (d_alloc && !s_alloc) {
                        fsck3_add_err(result, FSCK_ERR_ORPHAN_BLOCK, 0,
                                      (uint32_t)(base + b), 0);
                        result->orphan_blocks++;
                    } else if (!d_alloc && s_alloc) {
                        fsck3_add_err(result, FSCK_ERR_BAD_INODE_LINK, 0,
                                      (uint32_t)(base + b), 0);
                    }
                }
            } else {
                /* Repair mode: rebuild AG block bitmap, summary_l1, free_blocks & MACs */
                uint32_t used_in_ag = 0u;
                for (uint32_t b = 0; b < agh->span_blocks; ++b) {
                    if ((seen_slice[b / 8u] >> (b % 8u)) & 1) used_in_ag++;
                }
                for (uint32_t b = agh->span_blocks; b < CAPYFS_V3_AG_BLOCKS; ++b) {
                    seen_slice[b / 8u] |= (uint8_t)(1u << (b % 8u));
                }
                agh->free_blocks = agh->span_blocks - used_in_ag;
                v3_memzero(agh->summary_l1, sizeof(agh->summary_l1));
                const uint64_t *words = (const uint64_t *)seen_slice;
                for (uint32_t w = 0; w < 512u; ++w) {
                    if (~words[w] != 0ULL) {
                        agh->summary_l1[w / 64u] |= (1ULL << (w % 64u));
                    }
                }
                fsck3_meta_mac16(st, V3_DOM_BMAP, ag, seen_slice,
                                 CAPYFS_V3_BLOCK_SIZE, agh->bmap_mac);
                agh->birth_txg = st->super.txg + 1ULL;
                agh->crc32c = 0u;
                v3_memzero(agh->ag_mac, 16u);
                agh->crc32c = v3_crc32c(agh, sizeof(*agh));
                fsck3_meta_mac16(st, V3_DOM_AGHDR, ag, agh, sizeof(*agh),
                                 agh->ag_mac);

                buffer_cache_invalidate_range(dev, (uint32_t)base, 2u);
                if (block_device_write(dev, (uint32_t)(base + 1ULL),
                                       seen_slice) != 0 ||
                    block_device_write(dev, (uint32_t)base, agh) != 0) {
                    kfree(scratch);
                    kfree(win_seen);
                    kfree(st);
                    return -1;
                }
            }
        }
    }

    if (!repair_mode) {
        if (!root_ok) {
            fsck3_add_err(result, FSCK_ERR_BAD_ROOT, 1u, 0, 0);
        }
        uint64_t cap = st->super.inode_capacity;
        result->inodes_free = (uint32_t)(cap > result->inodes_used
                                             ? (cap - result->inodes_used)
                                             : 0ULL);
        result->blocks_used = (uint32_t)(st->total_blocks_referenced > 0xFFFFFFFFULL
                                             ? 0xFFFFFFFFu
                                             : st->total_blocks_referenced);
        uint64_t bfree = st->super.block_count > st->total_blocks_referenced
                             ? (st->super.block_count - st->total_blocks_referenced)
                             : 0ULL;
        result->blocks_free =
            (uint32_t)(bfree > 0xFFFFFFFFULL ? 0xFFFFFFFFu : bfree);
    } else {
        /* Seal updated root_tree_mac & commit repaired superblocks */
        struct sha256_ctx sha;
        uint8_t ag_digest[32];
        sha256_init(&sha);
        for (uint32_t ag = 0; ag < st->super.ag_count; ++ag) {
            struct capy_ag_header_v3 *agh = (struct capy_ag_header_v3 *)st->ag_buf;
            if (fsck3_read_agh(st, ag, agh) != 0) {
                kfree(scratch);
                kfree(win_seen);
                kfree(st);
                return -1;
            }
            sha256_update(&sha, agh->ag_mac, sizeof(agh->ag_mac));
        }
        sha256_final(&sha, ag_digest);
        st->super.txg++;
        st->super.blocks_used = st->total_blocks_referenced;
        fsck3_meta_mac16(st, V3_DOM_ROOTMAC, st->super.txg, ag_digest,
                         sizeof(ag_digest), st->super.root_tree_mac);
        st->super.crc32c = 0u;
        v3_memzero(st->super.super_mac, sizeof(st->super.super_mac));
        st->super.crc32c = v3_crc32c(&st->super, sizeof(st->super));
        crypt_hmac_sha256(st->k_meta, 32u, (const uint8_t *)&st->super,
                          sizeof(st->super), st->super.super_mac);

        v3_memzero(st->ag_buf, CAPYFS_V3_BLOCK_SIZE);
        v3_memcpy(st->ag_buf, &st->super, sizeof(st->super));
        buffer_cache_invalidate(dev);
        if (block_device_write(dev, 0u, st->ag_buf) != 0 ||
            block_device_write(dev, 1u, st->ag_buf) != 0 ||
            block_device_write(dev, (uint32_t)(st->super.block_count - 1ULL),
                               st->ag_buf) != 0) {
            kfree(scratch);
            kfree(win_seen);
            kfree(st);
            return -1;
        }
        if (block_device_supports_flush(dev)) (void)block_device_flush(dev);
        result->repaired = 1;
    }

    kfree(scratch);
    kfree(win_seen);
    kfree(st);
    return 0;
}

int fsck_v3_check(struct block_device *dev, struct fsck_result *result) {
    return fsck3_run_engine(dev, result, 0);
}

int fsck_v3_repair(struct block_device *dev, struct fsck_result *result) {
    return fsck3_run_engine(dev, result, 1);
}

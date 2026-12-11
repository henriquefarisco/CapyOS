#include "internal/capyfs_v3_internal.h"

#define V3_DOM_AGHDR   3u
#define V3_DOM_BMAP    4u
#define V3_DOM_REFCNT  5u
#define V3_DOM_INODE   6u

uint64_t v3_ag_base_block(const struct capy_super_v3 *sb, uint32_t ag_id) {
    return sb->ag_start + (uint64_t)ag_id * (uint64_t)sb->ag_blocks;
}

uint32_t v3_ag_span_blocks(const struct capy_super_v3 *sb, uint32_t ag_id) {
    uint64_t base = v3_ag_base_block(sb, ag_id);
    uint64_t limit = sb->block_count - 1ULL;
    if (base >= limit) return 0u;
    uint64_t rem = limit - base;
    return rem > (uint64_t)sb->ag_blocks ? sb->ag_blocks : (uint32_t)rem;
}

int v3_ag_read_header(struct capyfs_v3_mount *mnt, uint32_t ag_id,
                      struct capy_ag_header_v3 *out) {
    if (!mnt || !out || ag_id >= mnt->super.ag_count) return -1;
    uint64_t base = v3_ag_base_block(&mnt->super, ag_id);
    struct buffer_head *bh = buffer_get(mnt->dev, (uint32_t)base);
    if (!bh) return -1;
    v3_memcpy(out, bh->data, sizeof(*out));
    buffer_release(bh);

    if (out->magic != CAPYFS_V3_AG_MAGIC || out->ag_id != ag_id) return -1;
    uint32_t saved_crc = out->crc32c;
    uint8_t saved_mac[16];
    v3_memcpy(saved_mac, out->ag_mac, 16u);
    out->crc32c = 0u;
    v3_memzero(out->ag_mac, 16u);
    uint32_t calc_crc = v3_crc32c(out, sizeof(*out));
    out->crc32c = calc_crc;
    if (calc_crc != saved_crc) return -1;

    uint8_t expect_mac[16];
    v3_compute_meta_mac16(mnt, V3_DOM_AGHDR, ag_id, out, sizeof(*out), expect_mac);
    v3_memcpy(out->ag_mac, saved_mac, 16u);
    return v3_memcmp_ct(expect_mac, saved_mac, 16u) == 0 ? 0 : -1;
}

int v3_ag_write_header(struct capyfs_v3_mount *mnt, uint32_t ag_id,
                       struct capy_ag_header_v3 *hdr) {
    if (!mnt || !hdr || ag_id >= mnt->super.ag_count) return -1;
    uint64_t base = v3_ag_base_block(&mnt->super, ag_id);
    hdr->magic = CAPYFS_V3_AG_MAGIC;
    hdr->ag_id = ag_id;
    hdr->birth_txg = mnt->super.txg;
    hdr->crc32c = 0u;
    v3_memzero(hdr->ag_mac, 16u);
    hdr->crc32c = v3_crc32c(hdr, sizeof(*hdr));
    v3_compute_meta_mac16(mnt, V3_DOM_AGHDR, ag_id, hdr, sizeof(*hdr), hdr->ag_mac);
    if (mnt->ag_macs) {
        v3_memcpy(mnt->ag_macs + (size_t)ag_id * 16u, hdr->ag_mac, 16u);
    }

    struct buffer_head *bh = buffer_get(mnt->dev, (uint32_t)base);
    if (!bh) return -1;
    v3_memcpy(bh->data, hdr, sizeof(*hdr));
    if (mnt->intent_ready) buffer_mark_wal_pinned(bh);
    else buffer_mark_dirty(bh);
    buffer_release(bh);
    return 0;
}

static int ag_read_bmap_verified(struct capyfs_v3_mount *mnt,
                                 const struct capy_ag_header_v3 *hdr,
                                 struct buffer_head **out_bh) {
    uint64_t base = v3_ag_base_block(&mnt->super, hdr->ag_id);
    struct buffer_head *bh = buffer_get(mnt->dev, (uint32_t)(base + 1ULL));
    if (!bh) return -1;
    uint8_t calc[16];
    v3_compute_meta_mac16(mnt, V3_DOM_BMAP, hdr->ag_id, bh->data,
                          CAPYFS_V3_BLOCK_SIZE, calc);
    if (v3_memcmp_ct(calc, hdr->bmap_mac, 16u) != 0) {
        buffer_release(bh);
        return -1;
    }
    *out_bh = bh;
    return 0;
}

static uint64_t ag_bitmap_word(const uint8_t *bmap, uint32_t index) {
    uint64_t word;
    /* Buffer-cache data is a byte array and need not be 64-bit aligned. */
    __builtin_memcpy(&word, bmap + (size_t)index * sizeof(word), sizeof(word));
    return word;
}

static void ag_rebuild_summary(struct capy_ag_header_v3 *hdr, const uint8_t *bmap) {
    v3_memzero(hdr->summary_l1, sizeof(hdr->summary_l1));
    for (uint32_t w = 0; w < 512u; ++w) {
        if (~ag_bitmap_word(bmap, w) != 0ULL) {
            hdr->summary_l1[w / 64u] |= (1ULL << (w % 64u));
        }
    }
}

static int ag_try_alloc_in_ag(struct capyfs_v3_mount *mnt, uint32_t ag_id,
                              uint32_t min_blocks, uint32_t want_blocks,
                              uint64_t *out_phys, uint32_t *out_got) {
    struct capy_ag_header_v3 *hdr =
        (struct capy_ag_header_v3 *)kalloc(sizeof(*hdr));
    if (!hdr) return -1;
    if (v3_ag_read_header(mnt, ag_id, hdr) != 0 || hdr->free_blocks < min_blocks) {
        kfree(hdr);
        return -1;
    }
    struct buffer_head *bh = NULL;
    if (ag_read_bmap_verified(mnt, hdr, &bh) != 0) {
        kfree(hdr);
        return -1;
    }

    uint32_t best_start = 0xFFFFFFFFu;
    uint32_t best_len = 0u;

    for (uint32_t s = 0; s < 8u && best_len < want_blocks; ++s) {
        uint64_t l1 = hdr->summary_l1[s];
        while (l1 != 0ULL) {
            uint32_t bit = (uint32_t)__builtin_ctzll(l1);
            l1 &= (l1 - 1ULL);
            uint32_t widx = s * 64u + bit;
            uint64_t free_mask = ~ag_bitmap_word(bh->data, widx);
            if (free_mask == 0ULL) continue;
            uint32_t first_b = widx * 64u + (uint32_t)__builtin_ctzll(free_mask);
            if (first_b >= hdr->span_blocks) continue;

            uint32_t run = 0u;
            while (run < want_blocks && (first_b + run) < hdr->span_blocks) {
                uint32_t cur = first_b + run;
                if ((bh->data[cur / 8u] & (uint8_t)(1u << (cur % 8u))) != 0u) break;
                run++;
            }
            if (run >= min_blocks && run > best_len) {
                best_start = first_b;
                best_len = run;
                if (best_len == want_blocks) break;
            }
        }
    }

    if (best_len < min_blocks) {
        buffer_release(bh);
        kfree(hdr);
        return -1;
    }

    for (uint32_t i = 0; i < best_len; ++i) {
        uint32_t b = best_start + i;
        bh->data[b / 8u] |= (uint8_t)(1u << (b % 8u));
    }
    hdr->free_blocks -= best_len;
    mnt->super.blocks_used += best_len;
    ag_rebuild_summary(hdr, bh->data);
    v3_compute_meta_mac16(mnt, V3_DOM_BMAP, ag_id, bh->data,
                          CAPYFS_V3_BLOCK_SIZE, hdr->bmap_mac);
    if (mnt->intent_ready) buffer_mark_wal_pinned(bh);
    else buffer_mark_dirty(bh);
    buffer_release(bh);

    if (v3_ag_write_header(mnt, ag_id, hdr) != 0) {
        kfree(hdr);
        return -1;
    }
    *out_phys = v3_ag_base_block(&mnt->super, ag_id) + (uint64_t)best_start;
    *out_got = best_len;
    kfree(hdr);
    return 0;
}

int v3_alloc_extent_min(struct capyfs_v3_mount *mnt, uint32_t preferred_ag,
                        uint32_t min_blocks, uint32_t want_blocks,
                        uint64_t *out_phys, uint32_t *out_got) {
    if (!mnt || !out_phys || !out_got || want_blocks == 0u || min_blocks == 0u) {
        return -1;
    }
    if (!mnt->allow_reserve && mnt->super.block_count > 1ULL) {
        uint64_t usable = mnt->super.block_count - 1ULL;
        if (mnt->super.blocks_used + CAPYFS_V3_COW_RESERVE_BLOCKS + min_blocks >
            usable) {
            return -1;
        }
        uint64_t max_non_res =
            usable - mnt->super.blocks_used - CAPYFS_V3_COW_RESERVE_BLOCKS;
        if ((uint64_t)want_blocks > max_non_res) {
            want_blocks = (uint32_t)max_non_res;
        }
    }
    if (want_blocks > CAPYFS_V3_MAX_EXTENT_BLOCKS) {
        want_blocks = CAPYFS_V3_MAX_EXTENT_BLOCKS;
    }
    if (min_blocks > want_blocks) min_blocks = want_blocks;
    uint32_t start_ag = preferred_ag < mnt->super.ag_count ? preferred_ag
                                                           : (mnt->alloc_ag_rotor % mnt->super.ag_count);
    for (uint32_t i = 0; i < mnt->super.ag_count; ++i) {
        uint32_t ag = (start_ag + i) % mnt->super.ag_count;
        if (ag_try_alloc_in_ag(mnt, ag, min_blocks, want_blocks, out_phys, out_got) == 0) {
            mnt->alloc_ag_rotor = ag;
            mnt->dirty_meta_ops++;
            return 0;
        }
    }
    return -1;
}

int v3_alloc_extent(struct capyfs_v3_mount *mnt, uint32_t preferred_ag,
                    uint32_t want_blocks, uint64_t *out_phys,
                    uint32_t *out_got) {
    return v3_alloc_extent_min(mnt, preferred_ag, 1u, want_blocks, out_phys, out_got);
}

void v3_mark_uncommitted_extent(struct capyfs_v3_mount *mnt,
                                uint64_t phys_block, uint32_t block_count) {
    if (!mnt || block_count == 0u) return;
    if (mnt->recent_uncommitted_count < CAPYFS_V3_RECENT_UNCOMMITTED_CAP) {
        uint32_t idx = mnt->recent_uncommitted_count++;
        mnt->recent_uncommitted[idx].phys_block = phys_block;
        mnt->recent_uncommitted[idx].block_count = block_count;
        mnt->recent_uncommitted[idx].pad = 0u;
    }
}

int v3_retire_extent(struct capyfs_v3_mount *mnt, uint64_t ino,
                     struct capy_inode_v3 *inode_if_live,
                     uint64_t phys_block, uint32_t block_count) {
    if (!mnt || block_count == 0u) return -1;
    for (uint32_t i = 0; i < mnt->recent_uncommitted_count; ++i) {
        if (mnt->recent_uncommitted[i].phys_block == phys_block &&
            mnt->recent_uncommitted[i].block_count == block_count) {
            mnt->recent_uncommitted[i] =
                mnt->recent_uncommitted[mnt->recent_uncommitted_count - 1u];
            mnt->recent_uncommitted_count--;
            return v3_free_extent(mnt, phys_block, block_count);
        }
    }
    if (mnt->deferred_free_count >= CAPYFS_V3_DEFERRED_FREE_CAP) {
        if (inode_if_live && ino != 0ULL) {
            if (v3_write_inode(mnt, ino, inode_if_live) != 0) return -1;
        }
        if (v3_tx_sync(mnt, 0) != 0) return -1;
    }
    uint32_t idx = mnt->deferred_free_count++;
    mnt->deferred_frees[idx].phys_block = phys_block;
    mnt->deferred_frees[idx].block_count = block_count;
    mnt->deferred_frees[idx].pad = 0u;
    return 0;
}

static int ag_read_reflink_verified(struct capyfs_v3_mount *mnt,
                                    const struct capy_ag_header_v3 *hdr,
                                    struct buffer_head **out_bh) {
    uint64_t base = v3_ag_base_block(&mnt->super, hdr->ag_id);
    struct buffer_head *bh = buffer_get(mnt->dev, (uint32_t)(base + 2ULL));
    if (!bh) return -1;
    uint8_t calc[16];
    v3_compute_meta_mac16(mnt, V3_DOM_REFCNT, hdr->ag_id, bh->data,
                          CAPYFS_V3_BLOCK_SIZE, calc);
    if (v3_memcmp_ct(calc, hdr->refcnt_mac, 16u) != 0) {
        buffer_release(bh);
        return -1;
    }
    const struct capy_reflink_block_v3 *rb =
        (const struct capy_reflink_block_v3 *)bh->data;
    if (rb->magic != CAPYFS_V3_REFLINK_MAGIC ||
        rb->entry_count > CAPYFS_V3_REFLINK_MAX_ENTRIES) {
        buffer_release(bh);
        return -1;
    }
    *out_bh = bh;
    return 0;
}

static uint32_t ag_owner_for_phys(const struct capy_super_v3 *sb, uint64_t phys) {
    if (phys < sb->ag_start) return 0xFFFFFFFFu;
    uint64_t rel = phys - sb->ag_start;
    uint64_t ag = rel / sb->ag_blocks;
    return ag < sb->ag_count ? (uint32_t)ag : 0xFFFFFFFFu;
}

uint32_t v3_reflink_get(struct capyfs_v3_mount *mnt, uint64_t phys_block) {
    uint32_t ag = ag_owner_for_phys(&mnt->super, phys_block);
    if (ag == 0xFFFFFFFFu) return 1u;
    struct capy_ag_header_v3 *hdr =
        (struct capy_ag_header_v3 *)kalloc(sizeof(*hdr));
    if (!hdr) return 1u;
    if (v3_ag_read_header(mnt, ag, hdr) != 0) {
        kfree(hdr);
        return 1u;
    }
    struct buffer_head *bh = NULL;
    if (ag_read_reflink_verified(mnt, hdr, &bh) != 0) {
        kfree(hdr);
        return 1u;
    }
    const struct capy_reflink_block_v3 *rb =
        (const struct capy_reflink_block_v3 *)bh->data;
    uint32_t refs = 1u;
    for (uint32_t i = 0; i < rb->entry_count; ++i) {
        uint64_t s = rb->entries[i].phys_block;
        uint64_t e = s + rb->entries[i].block_count;
        if (phys_block >= s && phys_block < e) {
            refs = rb->entries[i].refcount;
            break;
        }
    }
    buffer_release(bh);
    kfree(hdr);
    return refs;
}

int v3_reflink_inc(struct capyfs_v3_mount *mnt, uint64_t phys_block,
                   uint32_t block_count) {
    uint32_t ag = ag_owner_for_phys(&mnt->super, phys_block);
    if (ag == 0xFFFFFFFFu || block_count == 0u) return -1;
    struct capy_ag_header_v3 *hdr =
        (struct capy_ag_header_v3 *)kalloc(sizeof(*hdr));
    if (!hdr) return -1;
    if (v3_ag_read_header(mnt, ag, hdr) != 0) {
        kfree(hdr);
        return -1;
    }
    struct buffer_head *bh = NULL;
    if (ag_read_reflink_verified(mnt, hdr, &bh) != 0) {
        kfree(hdr);
        return -1;
    }
    struct capy_reflink_block_v3 *rb = (struct capy_reflink_block_v3 *)bh->data;
    int found = 0;
    for (uint32_t i = 0; i < rb->entry_count; ++i) {
        if (rb->entries[i].phys_block == phys_block &&
            rb->entries[i].block_count == block_count) {
            rb->entries[i].refcount++;
            found = 1;
            break;
        }
    }
    if (!found) {
        if (rb->entry_count >= CAPYFS_V3_REFLINK_MAX_ENTRIES) {
            buffer_release(bh);
            kfree(hdr);
            return -1;
        }
        uint32_t idx = rb->entry_count++;
        rb->entries[idx].phys_block = phys_block;
        rb->entries[idx].block_count = block_count;
        rb->entries[idx].refcount = 2u;
    }
    rb->birth_txg = mnt->super.txg;
    rb->crc32c = 0u;
    rb->crc32c = v3_crc32c(rb, CAPYFS_V3_BLOCK_SIZE);
    v3_compute_meta_mac16(mnt, V3_DOM_REFCNT, ag, rb, CAPYFS_V3_BLOCK_SIZE,
                          hdr->refcnt_mac);
    if (mnt->intent_ready) buffer_mark_wal_pinned(bh);
    else buffer_mark_dirty(bh);
    buffer_release(bh);
    int rc = v3_ag_write_header(mnt, ag, hdr);
    kfree(hdr);
    return rc;
}

int v3_free_extent(struct capyfs_v3_mount *mnt, uint64_t phys_block,
                   uint32_t block_count) {
    uint32_t ag = ag_owner_for_phys(&mnt->super, phys_block);
    if (!mnt || ag == 0xFFFFFFFFu || block_count == 0u) return -1;
    struct capy_ag_header_v3 *hdr =
        (struct capy_ag_header_v3 *)kalloc(sizeof(*hdr));
    if (!hdr) return -1;
    if (v3_ag_read_header(mnt, ag, hdr) != 0) {
        kfree(hdr);
        return -1;
    }

    /* Check CoW reference count table first */
    struct buffer_head *rb_bh = NULL;
    if (ag_read_reflink_verified(mnt, hdr, &rb_bh) != 0) {
        kfree(hdr);
        return -1;
    }
    struct capy_reflink_block_v3 *rb = (struct capy_reflink_block_v3 *)rb_bh->data;
    for (uint32_t i = 0; i < rb->entry_count; ++i) {
        if (rb->entries[i].phys_block == phys_block &&
            rb->entries[i].block_count == block_count) {
            if (rb->entries[i].refcount > 2u) {
                rb->entries[i].refcount--;
            } else {
                rb->entries[i] = rb->entries[rb->entry_count - 1u];
                v3_memzero(&rb->entries[rb->entry_count - 1u],
                           sizeof(rb->entries[0]));
                rb->entry_count--;
            }
            rb->birth_txg = mnt->super.txg;
            rb->crc32c = 0u;
            rb->crc32c = v3_crc32c(rb, CAPYFS_V3_BLOCK_SIZE);
            v3_compute_meta_mac16(mnt, V3_DOM_REFCNT, ag, rb,
                                  CAPYFS_V3_BLOCK_SIZE, hdr->refcnt_mac);
            if (mnt->intent_ready) buffer_mark_wal_pinned(rb_bh);
            else buffer_mark_dirty(rb_bh);
            buffer_release(rb_bh);
            int rc = v3_ag_write_header(mnt, ag, hdr);
            kfree(hdr);
            return rc;
        }
    }
    buffer_release(rb_bh);

    uint64_t base = v3_ag_base_block(&mnt->super, ag);
    uint32_t rel = (uint32_t)(phys_block - base);
    if (rel < CAPYFS_V3_AG_META_BLOCKS || rel + block_count > hdr->span_blocks) {
        kfree(hdr);
        return -1;
    }

    struct buffer_head *bh = NULL;
    if (ag_read_bmap_verified(mnt, hdr, &bh) != 0) {
        kfree(hdr);
        return -1;
    }
    uint32_t freed = 0u;
    for (uint32_t i = 0; i < block_count; ++i) {
        uint32_t b = rel + i;
        uint8_t mask = (uint8_t)(1u << (b % 8u));
        if (bh->data[b / 8u] & mask) {
            bh->data[b / 8u] &= (uint8_t)~mask;
            freed++;
        }
    }
    hdr->free_blocks += freed;
    if (mnt->super.blocks_used >= freed) mnt->super.blocks_used -= freed;
    ag_rebuild_summary(hdr, bh->data);
    v3_compute_meta_mac16(mnt, V3_DOM_BMAP, ag, bh->data,
                          CAPYFS_V3_BLOCK_SIZE, hdr->bmap_mac);
    if (mnt->intent_ready) buffer_mark_wal_pinned(bh);
    else buffer_mark_dirty(bh);
    buffer_release(bh);

    int rc = v3_ag_write_header(mnt, ag, hdr);
    kfree(hdr);
    return rc;
}

int v3_alloc_inode(struct capyfs_v3_mount *mnt, uint32_t preferred_ag,
                   uint64_t *out_ino) {
    if (!mnt || !out_ino) return -1;
    struct capy_ag_header_v3 *hdr =
        (struct capy_ag_header_v3 *)kalloc(sizeof(*hdr));
    if (!hdr) return -1;

    uint32_t start_ag = preferred_ag < mnt->super.ag_count ? preferred_ag : 0u;
    for (uint32_t step = 0; step < mnt->super.ag_count; ++step) {
        uint32_t ag = (start_ag + step) % mnt->super.ag_count;
        if (v3_ag_read_header(mnt, ag, hdr) != 0) continue;

        for (uint32_t c = 0; c < hdr->inode_chunk_count; ++c) {
            uint64_t free_mask = ~hdr->inode_alloc_bmap[c];
            if (free_mask != 0ULL) {
                uint32_t bit = (uint32_t)__builtin_ctzll(free_mask);
                hdr->inode_alloc_bmap[c] |= (1ULL << bit);
                if (hdr->free_inodes > 0u) hdr->free_inodes--;
                mnt->super.inodes_used++;
                if (v3_ag_write_header(mnt, ag, hdr) != 0) {
                    kfree(hdr);
                    return -1;
                }
                *out_ino = (uint64_t)ag * CAPYFS_V3_MAX_INODES_PER_AG +
                           (uint64_t)(c * CAPYFS_V3_INODES_PER_CHUNK + bit) + 1ULL;
                kfree(hdr);
                return 0;
            }
        }

        if (hdr->inode_chunk_count < CAPYFS_V3_MAX_INODE_CHUNKS_PER_AG &&
            hdr->free_blocks >= CAPYFS_V3_INODE_CHUNK_BLOCKS) {
            uint64_t chunk_phys = 0;
            uint32_t got = 0;
            uint8_t *zbuf = (uint8_t *)kalloc(CAPYFS_V3_INODE_CHUNK_BLOCKS *
                                              CAPYFS_V3_BLOCK_SIZE);
            if (!zbuf) {
                kfree(hdr);
                return -1;
            }
            if (ag_try_alloc_in_ag(mnt, ag, CAPYFS_V3_INODE_CHUNK_BLOCKS,
                                   CAPYFS_V3_INODE_CHUNK_BLOCKS, &chunk_phys,
                                   &got) == 0 &&
                got == CAPYFS_V3_INODE_CHUNK_BLOCKS &&
                v3_ag_read_header(mnt, ag, hdr) == 0) {
                v3_memzero(zbuf,
                           CAPYFS_V3_INODE_CHUNK_BLOCKS * CAPYFS_V3_BLOCK_SIZE);
                buffer_cache_invalidate_range(mnt->dev, (uint32_t)chunk_phys,
                                              CAPYFS_V3_INODE_CHUNK_BLOCKS);
                if (block_device_write_run(mnt->dev, (uint32_t)chunk_phys,
                                           CAPYFS_V3_INODE_CHUNK_BLOCKS,
                                           zbuf) == 0) {
                    kfree(zbuf);
                    uint32_t c = hdr->inode_chunk_count++;
                    uint64_t base = v3_ag_base_block(&mnt->super, ag);
                    hdr->inode_chunk_blocks[c] = (uint32_t)(chunk_phys - base);
                    hdr->inode_alloc_bmap[c] = 1ULL;
                    hdr->free_inodes += (CAPYFS_V3_INODES_PER_CHUNK - 1u);
                    mnt->super.inode_capacity += CAPYFS_V3_INODES_PER_CHUNK;
                    mnt->super.inodes_used++;
                    if (v3_ag_write_header(mnt, ag, hdr) == 0) {
                        *out_ino = (uint64_t)ag * CAPYFS_V3_MAX_INODES_PER_AG +
                                   (uint64_t)(c * CAPYFS_V3_INODES_PER_CHUNK) + 1ULL;
                        kfree(hdr);
                        return 0;
                    }
                } else {
                    kfree(zbuf);
                }
            } else {
                kfree(zbuf);
            }
        }
    }
    kfree(hdr);
    return -1;
}

static int v3_locate_inode(struct capyfs_v3_mount *mnt, uint64_t ino,
                           uint32_t *out_block, uint32_t *out_slot,
                           struct capy_ag_header_v3 *hdr_scratch) {
    if (!mnt || ino == 0ULL) return -1;
    uint64_t zero_idx = ino - 1ULL;
    uint64_t ag64 = zero_idx / CAPYFS_V3_MAX_INODES_PER_AG;
    uint32_t local = (uint32_t)(zero_idx % CAPYFS_V3_MAX_INODES_PER_AG);
    uint32_t chunk = local / CAPYFS_V3_INODES_PER_CHUNK;
    uint32_t in_chunk = local % CAPYFS_V3_INODES_PER_CHUNK;
    if (ag64 >= mnt->super.ag_count) return -1;
    if (v3_ag_read_header(mnt, (uint32_t)ag64, hdr_scratch) != 0) return -1;
    if (chunk >= hdr_scratch->inode_chunk_count) return -1;
    if ((hdr_scratch->inode_alloc_bmap[chunk] & (1ULL << in_chunk)) == 0ULL) {
        return -1;
    }
    uint64_t base = v3_ag_base_block(&mnt->super, (uint32_t)ag64);
    uint64_t blk = base + hdr_scratch->inode_chunk_blocks[chunk] +
                   (in_chunk / CAPYFS_V3_INODES_PER_BLOCK);
    *out_block = (uint32_t)blk;
    *out_slot = in_chunk % CAPYFS_V3_INODES_PER_BLOCK;
    return 0;
}

int v3_free_inode(struct capyfs_v3_mount *mnt, uint64_t ino) {
    if (!mnt || ino <= CAPYFS_V3_ROOT_INO) return -1;
    struct capy_ag_header_v3 *hdr =
        (struct capy_ag_header_v3 *)kalloc(sizeof(*hdr));
    if (!hdr) return -1;
    uint32_t blk = 0, slot = 0;
    if (v3_locate_inode(mnt, ino, &blk, &slot, hdr) != 0) {
        kfree(hdr);
        return -1;
    }
    struct buffer_head *bh = buffer_get(mnt->dev, blk);
    if (!bh) {
        kfree(hdr);
        return -1;
    }
    struct capy_inode_v3 *arr = (struct capy_inode_v3 *)bh->data;
    v3_memzero(&arr[slot], sizeof(arr[slot]));
    if (mnt->intent_ready) buffer_mark_wal_pinned(bh);
    else buffer_mark_dirty(bh);
    buffer_release(bh);

    uint64_t zero_idx = ino - 1ULL;
    uint32_t ag = (uint32_t)(zero_idx / CAPYFS_V3_MAX_INODES_PER_AG);
    uint32_t local = (uint32_t)(zero_idx % CAPYFS_V3_MAX_INODES_PER_AG);
    uint32_t chunk = local / CAPYFS_V3_INODES_PER_CHUNK;
    uint32_t in_chunk = local % CAPYFS_V3_INODES_PER_CHUNK;
    hdr->inode_alloc_bmap[chunk] &= ~(1ULL << in_chunk);
    hdr->free_inodes++;
    if (mnt->super.inodes_used > 0ULL) mnt->super.inodes_used--;
    int rc = v3_ag_write_header(mnt, ag, hdr);
    kfree(hdr);
    return rc;
}

int v3_read_inode(struct capyfs_v3_mount *mnt, uint64_t ino,
                  struct capy_inode_v3 *out) {
    if (!mnt || !out) return -1;
    struct capy_ag_header_v3 *hdr =
        (struct capy_ag_header_v3 *)kalloc(sizeof(*hdr));
    if (!hdr) return -1;
    uint32_t blk = 0, slot = 0;
    if (v3_locate_inode(mnt, ino, &blk, &slot, hdr) != 0) {
        kfree(hdr);
        return -1;
    }
    kfree(hdr);

    struct buffer_head *bh = buffer_get(mnt->dev, blk);
    if (!bh) return -1;
    const struct capy_inode_v3 *arr = (const struct capy_inode_v3 *)bh->data;
    *out = arr[slot];
    buffer_release(bh);

    if (out->mode == 0u) return -1;
    uint32_t saved_crc = out->crc32c;
    uint8_t saved_mac[16];
    v3_memcpy(saved_mac, out->inode_mac, 16u);
    out->crc32c = 0u;
    v3_memzero(out->inode_mac, 16u);
    uint32_t calc_crc = v3_crc32c(out, sizeof(*out));
    out->crc32c = calc_crc;
    if (calc_crc != saved_crc) return -1;

    uint8_t expect_mac[16];
    v3_compute_meta_mac16(mnt, V3_DOM_INODE, ino, out, sizeof(*out), expect_mac);
    v3_memcpy(out->inode_mac, saved_mac, 16u);
    return v3_memcmp_ct(expect_mac, saved_mac, 16u) == 0 ? 0 : -1;
}

int v3_write_inode(struct capyfs_v3_mount *mnt, uint64_t ino,
                   struct capy_inode_v3 *inode) {
    if (!mnt || !inode) return -1;
    struct capy_ag_header_v3 *hdr =
        (struct capy_ag_header_v3 *)kalloc(sizeof(*hdr));
    if (!hdr) return -1;
    uint32_t blk = 0, slot = 0;
    if (v3_locate_inode(mnt, ino, &blk, &slot, hdr) != 0) {
        kfree(hdr);
        return -1;
    }
    kfree(hdr);

    inode->generation++;
    inode->crc32c = 0u;
    v3_memzero(inode->inode_mac, 16u);
    inode->crc32c = v3_crc32c(inode, sizeof(*inode));
    v3_compute_meta_mac16(mnt, V3_DOM_INODE, ino, inode, sizeof(*inode),
                          inode->inode_mac);

    struct buffer_head *bh = buffer_get(mnt->dev, blk);
    if (!bh) return -1;
    struct capy_inode_v3 *arr = (struct capy_inode_v3 *)bh->data;
    arr[slot] = *inode;
    if (mnt->intent_ready) buffer_mark_wal_pinned(bh);
    else buffer_mark_dirty(bh);
    buffer_release(bh);
    return 0;
}

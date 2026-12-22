#include "internal/capyfs_v3_internal.h"
#ifndef UNIT_TEST
#include "kernel/scheduler.h"
#include "kernel/task.h"
#endif

static int read_and_verify_extent(struct capyfs_v3_mount *mnt,
                                  const struct capy_extent_v3 *ext,
                                  uint8_t *out_buf) {
    if (ext->block_count == 0u || ext->block_count > CAPYFS_V3_MAX_EXTENT_BLOCKS) {
        return -1;
    }
    if (v3_extent_cache_lookup(mnt, ext, out_buf) == 1) {
        return 0;
    }
    if (buffer_cache_sync_range(mnt->dev, (uint32_t)ext->phys_block,
                                ext->block_count) != 0) {
        return -1;
    }
    if (block_device_read_run(mnt->dev, (uint32_t)ext->phys_block,
                              ext->block_count, out_buf) != 0) {
        return -1;
    }
    uint8_t calc_mac[8];
    v3_compute_data_mac8(mnt, ext->phys_block, ext->block_count, out_buf,
                         calc_mac);
    if (v3_memcmp_ct(calc_mac, ext->data_mac, 8u) != 0) {
        return -1;
    }
    v3_extent_cache_store(mnt, ext, out_buf);
    return 0;
}

int v3_inode_read_bytes(struct capyfs_v3_mount *mnt, uint64_t ino,
                        const struct capy_inode_v3 *inode, uint64_t offset,
                        void *dst, size_t len, size_t *out_read) {
    if (out_read) *out_read = 0u;
    if (!mnt || !inode || !dst) return -1;
    if (offset >= inode->size || len == 0u) return 0;

    uint64_t avail = inode->size - offset;
    if ((uint64_t)len > avail) len = (size_t)avail;

    if (inode->fork_type == CAPYFS_V3_FORK_INLINE) {
        if (inode->size > CAPYFS_V3_INLINE_MAX) return -1;
        v3_memcpy(dst, inode->fork + (size_t)offset, len);
        if (out_read) *out_read = len;
        return 0;
    }

    uint8_t *rd_buf =
        (uint8_t *)kalloc(CAPYFS_V3_MAX_EXTENT_BLOCKS * CAPYFS_V3_BLOCK_SIZE);
    if (!rd_buf) return -1;

    uint8_t *out = (uint8_t *)dst;
    size_t done = 0u;
    while (done < len) {
        uint64_t cur_off = offset + done;
        uint64_t lblk = cur_off / CAPYFS_V3_BLOCK_SIZE;
        uint32_t boff = (uint32_t)(cur_off % CAPYFS_V3_BLOCK_SIZE);
        struct capy_extent_v3 ext;
        v3_memzero(&ext, sizeof(ext));
        int lrc = v3_lookup_extent(mnt, ino, inode, lblk, &ext);
        if (lrc < 0) {
            kfree(rd_buf);
            return -1;
        }

        if (lrc == 0) {
            size_t hole_bytes = CAPYFS_V3_BLOCK_SIZE - boff;
            if (hole_bytes > len - done) hole_bytes = len - done;
            v3_memzero(out + done, hole_bytes);
            done += hole_bytes;
            continue;
        }

        if (read_and_verify_extent(mnt, &ext, rd_buf) != 0) {
            kfree(rd_buf);
            return -1;
        }
        uint32_t within_ext_blk = (uint32_t)(lblk - ext.logical_block);
        size_t ext_byte_off = (size_t)within_ext_blk * CAPYFS_V3_BLOCK_SIZE + boff;
        size_t ext_total = (size_t)ext.block_count * CAPYFS_V3_BLOCK_SIZE;
        size_t copy = ext_total - ext_byte_off;
        if (copy > len - done) copy = len - done;
        v3_memcpy(out + done, rd_buf + ext_byte_off, copy);
        done += copy;
        if (done == len || within_ext_blk + 1u >= ext.block_count) {
            v3_extent_cache_maybe_prefetch(mnt, ino, inode, &ext);
        }
        if (done < len) block_device_yield();
    }

    kfree(rd_buf);
    if (out_read) *out_read = done;
    return 0;
}

static int promote_inline_data_to_extent(struct capyfs_v3_mount *mnt,
                                         uint64_t ino,
                                         struct capy_inode_v3 *inode) {
    uint8_t saved[CAPYFS_V3_INLINE_MAX];
    uint64_t old_size = inode->size;
    if (old_size > CAPYFS_V3_INLINE_MAX) return -1;
    v3_memcpy(saved, inode->fork, CAPYFS_V3_INLINE_MAX);
    v3_memzero(inode->fork, sizeof(inode->fork));
    inode->fork_type = CAPYFS_V3_FORK_EXTENTS;
    inode->extent_count = 0u;
    if (old_size == 0ULL) return 0;

    uint8_t *blk_buf = (uint8_t *)kalloc(CAPYFS_V3_BLOCK_SIZE);
    if (!blk_buf) return -1;

    uint32_t pref_ag = (uint32_t)((ino - 1ULL) / CAPYFS_V3_MAX_INODES_PER_AG);
    uint64_t phys = 0ULL;
    uint32_t got = 0u;
    if (v3_alloc_extent_min(mnt, pref_ag, 1u, 1u, &phys, &got) != 0 ||
        got != 1u) {
        kfree(blk_buf);
        return -1;
    }
    v3_memzero(blk_buf, CAPYFS_V3_BLOCK_SIZE);
    v3_memcpy(blk_buf, saved, (size_t)old_size);

    struct capy_extent_v3 ext;
    v3_memzero(&ext, sizeof(ext));
    ext.logical_block = 0ULL;
    ext.phys_block = phys;
    ext.block_count = 1u;
    v3_compute_data_mac8(mnt, phys, 1u, blk_buf, ext.data_mac);

    buffer_cache_invalidate_range(mnt->dev, (uint32_t)phys, 1u);
    if (block_device_write(mnt->dev, (uint32_t)phys, blk_buf) != 0) {
        kfree(blk_buf);
        (void)v3_free_extent(mnt, phys, 1u);
        return -1;
    }
    kfree(blk_buf);
    v3_mark_uncommitted_extent(mnt, phys, 1u);
    ((struct capy_extent_v3 *)inode->fork)[0] = ext;
    inode->extent_count = 1u;
    inode->blocks_allocated = 1ULL;
    inode->size = old_size;
    return 0;
}

int v3_inode_write_bytes(struct capyfs_v3_mount *mnt, uint64_t ino,
                         struct capy_inode_v3 *inode, uint64_t offset,
                         const void *src, size_t len, size_t *out_written) {
    if (out_written) *out_written = 0u;
    if (!mnt || !inode || (!src && len > 0u)) return -1;
    if (len == 0u) return 0;
    if (offset > UINT64_MAX - (uint64_t)len) return -1;

    uint64_t end_off = offset + (uint64_t)len;

    /* Resident Inline Data fast path for small files <= 128 bytes */
    if ((inode->mode & VFS_MODE_DIR) == 0u &&
        end_off <= CAPYFS_V3_INLINE_MAX &&
        (inode->fork_type == CAPYFS_V3_FORK_INLINE ||
         (inode->fork_type == CAPYFS_V3_FORK_EXTENTS &&
          inode->extent_count == 0u && inode->size == 0ULL))) {
        if (inode->fork_type != CAPYFS_V3_FORK_INLINE) {
            v3_memzero(inode->fork, sizeof(inode->fork));
            inode->fork_type = CAPYFS_V3_FORK_INLINE;
        }
        if (offset > inode->size) {
            v3_memzero(inode->fork + (size_t)inode->size,
                       (size_t)(offset - inode->size));
        }
        v3_memcpy(inode->fork + (size_t)offset, src, len);
        if (end_off > inode->size) inode->size = end_off;
        inode->mtime_ns = v3_now_ns();
        inode->ctime_ns = inode->mtime_ns;
        if (out_written) *out_written = len;
        return 0;
    }

    if (inode->fork_type == CAPYFS_V3_FORK_INLINE) {
        if (promote_inline_data_to_extent(mnt, ino, inode) != 0) return -1;
    }

    uint8_t *io_buf =
        (uint8_t *)kalloc(CAPYFS_V3_MAX_EXTENT_BLOCKS * CAPYFS_V3_BLOCK_SIZE);
    if (!io_buf) return -1;

    const uint8_t *in = (const uint8_t *)src;
    size_t done = 0u;
    int hard_err = 0;
    uint32_t pref_ag = (uint32_t)((ino - 1ULL) / CAPYFS_V3_MAX_INODES_PER_AG);

    while (done < len) {
        if (v3_tx_needs_pace(mnt)) {
            if (done > 0u) {
                uint64_t mid_end = offset + done;
                if (mid_end > inode->size) inode->size = mid_end;
                inode->mtime_ns = v3_now_ns();
                inode->ctime_ns = inode->mtime_ns;
            }
            if (v3_tx_maybe_pace(mnt, ino, inode) != 0) {
                hard_err = 1;
                break;
            }
        }

        uint64_t cur_off = offset + done;
        uint64_t lblk = cur_off / CAPYFS_V3_BLOCK_SIZE;
        uint32_t boff = (uint32_t)(cur_off % CAPYFS_V3_BLOCK_SIZE);
        struct capy_extent_v3 ext;
        uint64_t next_mapped_lblk = UINT64_MAX;
        v3_memzero(&ext, sizeof(ext));
        int lrc = v3_lookup_extent_or_next(mnt, ino, inode, lblk, &ext,
                                           &next_mapped_lblk);
        if (lrc < 0) {
            hard_err = 1;
            break;
        }

        if (lrc == 1) {
            /* Always Copy-on-Write existing extents so committed data + MACs
             * remain intact on disk until the replacement epoch commits. */
            if (read_and_verify_extent(mnt, &ext, io_buf) != 0) {
                kfree(io_buf);
                return -2;
            }
            uint32_t within = (uint32_t)(lblk - ext.logical_block);
            size_t ext_byte_off = (size_t)within * CAPYFS_V3_BLOCK_SIZE + boff;
            size_t ext_bytes = (size_t)ext.block_count * CAPYFS_V3_BLOCK_SIZE;
            size_t copy = ext_bytes - ext_byte_off;
            if (copy > len - done) copy = len - done;
            v3_memcpy(io_buf + ext_byte_off, in + done, copy);

            uint64_t new_phys = 0;
            uint32_t got = 0;
            if (v3_alloc_extent_min(mnt, pref_ag, ext.block_count,
                                    ext.block_count, &new_phys, &got) != 0 ||
                got != ext.block_count) {
                if (got > 0u) (void)v3_free_extent(mnt, new_phys, got);
                break;
            }

            uint64_t old_phys = ext.phys_block;
            ext.phys_block = new_phys;
            ext.flags &= ~CAPYFS_V3_EXTENT_FLAG_SHARED;
            v3_compute_data_mac8(mnt, ext.phys_block, ext.block_count,
                                 io_buf, ext.data_mac);
            buffer_cache_invalidate_range(mnt->dev, (uint32_t)ext.phys_block,
                                          ext.block_count);
            if (block_device_write_run(mnt->dev, (uint32_t)ext.phys_block,
                                       ext.block_count, io_buf) != 0 ||
                v3_upsert_extent(mnt, ino, inode, &ext) != 0) {
                (void)v3_free_extent(mnt, new_phys, ext.block_count);
                hard_err = 1;
                break;
            }
            v3_mark_uncommitted_extent(mnt, new_phys, ext.block_count);
            v3_extent_cache_invalidate_range(mnt, new_phys, ext.block_count);
            v3_extent_cache_invalidate_range(mnt, old_phys, ext.block_count);
            if (v3_retire_extent(mnt, ino, inode, old_phys,
                                 ext.block_count) != 0) {
                hard_err = 1;
                break;
            }
            done += copy;
            if (done < len) block_device_yield();
            continue;
        }

        /* Unmapped logical range: batch up to 16 contiguous 4 KiB blocks */
        size_t rem_bytes = len - done;
        size_t max_span =
            (size_t)CAPYFS_V3_MAX_EXTENT_BLOCKS * CAPYFS_V3_BLOCK_SIZE;
        size_t capped_rem = rem_bytes > max_span ? max_span : rem_bytes;
        uint32_t want_blks =
            (uint32_t)((boff + capped_rem + CAPYFS_V3_BLOCK_SIZE - 1u) /
                       CAPYFS_V3_BLOCK_SIZE);
        if (want_blks > CAPYFS_V3_MAX_EXTENT_BLOCKS) {
            want_blks = CAPYFS_V3_MAX_EXTENT_BLOCKS;
        }
        if (next_mapped_lblk > lblk &&
            (next_mapped_lblk - lblk) < (uint64_t)want_blks) {
            want_blks = (uint32_t)(next_mapped_lblk - lblk);
        }

        uint64_t new_phys = 0;
        uint32_t got_blks = 0;
        if (v3_alloc_extent(mnt, pref_ag, want_blks, &new_phys, &got_blks) != 0 ||
            got_blks == 0u) {
            break;
        }

        size_t span_bytes = (size_t)got_blks * CAPYFS_V3_BLOCK_SIZE;
        size_t copy = span_bytes - boff;
        if (copy > rem_bytes) copy = rem_bytes;
        if (boff > 0u || copy < span_bytes) {
            v3_memzero(io_buf, span_bytes);
        }
        v3_memcpy(io_buf + boff, in + done, copy);

        ext.logical_block = lblk;
        ext.phys_block = new_phys;
        ext.block_count = got_blks;
        ext.flags = 0u;
        v3_compute_data_mac8(mnt, ext.phys_block, ext.block_count,
                             io_buf, ext.data_mac);

        buffer_cache_invalidate_range(mnt->dev, (uint32_t)ext.phys_block,
                                      ext.block_count);
        if (block_device_write_run(mnt->dev, (uint32_t)ext.phys_block,
                                   ext.block_count, io_buf) != 0 ||
            v3_upsert_extent(mnt, ino, inode, &ext) != 0) {
            (void)v3_free_extent(mnt, new_phys, got_blks);
            hard_err = 1;
            break;
        }
        v3_mark_uncommitted_extent(mnt, new_phys, got_blks);
        v3_extent_cache_invalidate_range(mnt, new_phys, got_blks);
        inode->blocks_allocated += got_blks;
        done += copy;
        if (done < len) block_device_yield();
    }

    kfree(io_buf);
    if (done == 0u) return hard_err ? -2 : -1;

    uint64_t new_end = offset + done;
    if (new_end > inode->size) inode->size = new_end;
    inode->mtime_ns = v3_now_ns();
    inode->ctime_ns = inode->mtime_ns;
    if (out_written) *out_written = done;
    return 0;
}

int v3_inode_free_all_blocks(struct capyfs_v3_mount *mnt, uint64_t ino,
                             struct capy_inode_v3 *inode) {
    if (!mnt || !inode) return -1;

    uint8_t saved_fork[CAPYFS_V3_INLINE_MAX];
    uint16_t saved_type = inode->fork_type;
    uint16_t saved_cnt = inode->extent_count;
    v3_memcpy(saved_fork, inode->fork, sizeof(saved_fork));

    v3_memzero(inode->fork, sizeof(inode->fork));
    inode->fork_type = CAPYFS_V3_FORK_INLINE;
    inode->extent_count = 0u;
    inode->blocks_allocated = 0ULL;
    inode->size = 0ULL;
    inode->mtime_ns = v3_now_ns();
    inode->ctime_ns = inode->mtime_ns;
    if (v3_write_inode(mnt, ino, inode) != 0) return -1;

    if (saved_type == CAPYFS_V3_FORK_EXTENTS) {
        const struct capy_extent_v3 *exts =
            (const struct capy_extent_v3 *)saved_fork;
        for (uint16_t i = 0; i < saved_cnt && i < CAPYFS_V3_INLINE_EXTENTS; ++i) {
            v3_extent_cache_invalidate_range(mnt, exts[i].phys_block,
                                             exts[i].block_count);
            (void)v3_retire_extent(mnt, ino, NULL, exts[i].phys_block,
                                   exts[i].block_count);
        }
    } else if (saved_type == CAPYFS_V3_FORK_BTREE) {
        const struct capy_btree_root_v3 *root =
            (const struct capy_btree_root_v3 *)saved_fork;
        if (root->height >= 1u && root->height <= 3u && root->root_block != 0ULL) {
            v3_btree_free_recursive(mnt, ino, root->root_block,
                                    (uint16_t)(root->height - 1u),
                                    root->root_mac);
        }
    }
    return 0;
}

int v3_inode_truncate(struct capyfs_v3_mount *mnt, uint64_t ino,
                      struct capy_inode_v3 *inode, uint64_t new_size) {
    if (!mnt || !inode) return -1;
    if (new_size == 0ULL) {
        return v3_inode_free_all_blocks(mnt, ino, inode);
    }
    uint64_t old_size = inode->size;
    if (inode->fork_type == CAPYFS_V3_FORK_INLINE) {
        if (new_size > CAPYFS_V3_INLINE_MAX) {
            if (promote_inline_data_to_extent(mnt, ino, inode) != 0) return -1;
        } else {
            if (new_size > old_size) {
                v3_memzero(inode->fork + (size_t)old_size,
                           (size_t)(new_size - old_size));
            } else if (new_size < old_size) {
                v3_memzero(inode->fork + (size_t)new_size,
                           CAPYFS_V3_INLINE_MAX - (size_t)new_size);
            }
            inode->size = new_size;
            inode->mtime_ns = v3_now_ns();
            inode->ctime_ns = inode->mtime_ns;
            return v3_write_inode(mnt, ino, inode);
        }
    }

    if (new_size < old_size) {
        /* Reclaim whole trailing inline extents when applicable */
        if (inode->fork_type == CAPYFS_V3_FORK_EXTENTS) {
            struct capy_extent_v3 *exts = (struct capy_extent_v3 *)inode->fork;
            uint16_t keep = 0u;
            for (uint16_t i = 0; i < inode->extent_count; ++i) {
                uint64_t ext_start =
                    exts[i].logical_block * (uint64_t)CAPYFS_V3_BLOCK_SIZE;
                if (ext_start >= new_size) {
                    v3_extent_cache_invalidate_range(mnt, exts[i].phys_block,
                                                     exts[i].block_count);
                    (void)v3_retire_extent(mnt, ino, NULL, exts[i].phys_block,
                                           exts[i].block_count);
                    if (inode->blocks_allocated >= exts[i].block_count) {
                        inode->blocks_allocated -= exts[i].block_count;
                    }
                    v3_memzero(&exts[i], sizeof(exts[i]));
                } else {
                    exts[keep++] = exts[i];
                }
            }
            inode->extent_count = keep;
        }

        /* CoW-zero any remaining mapped post-EOF bytes so later file extension
         * never leaks stale truncated content while keeping pre-fsync safety. */
        uint8_t *zbuf =
            (uint8_t *)kalloc(CAPYFS_V3_MAX_EXTENT_BLOCKS * CAPYFS_V3_BLOCK_SIZE);
        if (!zbuf) return -1;
        uint64_t pos = new_size;
        while (pos < old_size) {
            uint64_t lblk = pos / CAPYFS_V3_BLOCK_SIZE;
            struct capy_extent_v3 ext;
            int lrc = v3_lookup_extent(mnt, ino, inode, lblk, &ext);
            if (lrc < 0) {
                kfree(zbuf);
                return -1;
            }
            if (lrc == 0) {
                pos = (lblk + 1ULL) * CAPYFS_V3_BLOCK_SIZE;
                continue;
            }
            uint64_t ext_end =
                (ext.logical_block + ext.block_count) * CAPYFS_V3_BLOCK_SIZE;
            uint64_t wipe_end = ext_end < old_size ? ext_end : old_size;
            size_t wipe_len = (size_t)(wipe_end - pos);
            size_t wr = 0u;
            if (v3_inode_write_bytes(mnt, ino, inode, pos, zbuf, wipe_len,
                                     &wr) != 0 ||
                wr != wipe_len) {
                kfree(zbuf);
                return -1;
            }
            pos = wipe_end;
        }
        kfree(zbuf);
    }

    inode->size = new_size;
    inode->mtime_ns = v3_now_ns();
    inode->ctime_ns = inode->mtime_ns;
    return v3_write_inode(mnt, ino, inode);
}

int v3_inode_clone_fork(struct capyfs_v3_mount *mnt,
                        uint64_t src_ino, struct capy_inode_v3 *src,
                        uint64_t dst_ino, struct capy_inode_v3 *dst) {
    if (!mnt || !src || !dst) return -1;
    if (src->fork_type == CAPYFS_V3_FORK_INLINE) {
        dst->fork_type = CAPYFS_V3_FORK_INLINE;
        dst->size = src->size;
        dst->extent_count = 0u;
        dst->blocks_allocated = 0ULL;
        v3_memcpy(dst->fork, src->fork, sizeof(dst->fork));
        return 0;
    }
    dst->fork_type = CAPYFS_V3_FORK_EXTENTS;
    dst->extent_count = 0u;
    dst->blocks_allocated = 0ULL;
    v3_memzero(dst->fork, sizeof(dst->fork));

    if (src->fork_type == CAPYFS_V3_FORK_EXTENTS) {
        struct capy_extent_v3 *sexts = (struct capy_extent_v3 *)src->fork;
        for (uint16_t i = 0; i < src->extent_count; ++i) {
            sexts[i].flags |= CAPYFS_V3_EXTENT_FLAG_SHARED;
            if (v3_reflink_inc(mnt, sexts[i].phys_block,
                               sexts[i].block_count) != 0 ||
                v3_upsert_extent(mnt, dst_ino, dst, &sexts[i]) != 0) {
                return -1;
            }
            dst->blocks_allocated += sexts[i].block_count;
            if (v3_write_inode(mnt, src_ino, src) != 0 ||
                v3_tx_maybe_pace(mnt, dst_ino, dst) != 0) {
                return -1;
            }
        }
    } else if (src->fork_type == CAPYFS_V3_FORK_BTREE) {
        const struct capy_btree_root_v3 *root =
            (const struct capy_btree_root_v3 *)src->fork;
        if (v3_btree_clone_recursive(mnt, src_ino, root->root_block,
                                     (uint16_t)(root->height - 1u),
                                     root->root_mac, dst_ino, dst) != 0) {
            return -1;
        }
    }
    src->flags |= CAPYFS_V3_INODE_FLAG_REFLINKED;
    dst->flags |= CAPYFS_V3_INODE_FLAG_REFLINKED;
    dst->size = src->size;
    dst->mtime_ns = src->mtime_ns;
    return 0;
}

#include "internal/capyfs_v3_internal.h"

#define V3_DOM_BTREE 7u

static void btree_seal_node(struct capyfs_v3_mount *mnt, uint64_t phys_blk,
                            struct capy_btree_node_v3 *node,
                            uint8_t out_mac8[8]) {
    uint8_t mac16[16];
    node->hdr.magic = CAPYFS_V3_BTREE_MAGIC;
    node->hdr.birth_txg = mnt->super.txg + 1ULL;
    node->hdr.crc32c = 0u;
    v3_memzero(node->hdr.node_mac, 16u);
    node->hdr.crc32c = v3_crc32c(node, sizeof(*node));
    v3_compute_meta_mac16(mnt, V3_DOM_BTREE, phys_blk, node, sizeof(*node),
                          mac16);
    v3_memcpy(node->hdr.node_mac, mac16, 16u);
    if (out_mac8) v3_memcpy(out_mac8, mac16, 8u);
}

static int btree_read_node(struct capyfs_v3_mount *mnt, uint64_t phys_blk,
                           uint64_t expect_owner, uint16_t expect_level,
                           const uint8_t expect_mac8[8],
                           struct capy_btree_node_v3 *out) {
    if (!mnt || !out || phys_blk >= mnt->super.block_count) return -1;
    struct buffer_head *bh = buffer_get(mnt->dev, (uint32_t)phys_blk);
    if (!bh) return -1;
    v3_memcpy(out, bh->data, sizeof(*out));
    buffer_release(bh);

    if (out->hdr.magic != CAPYFS_V3_BTREE_MAGIC ||
        out->hdr.level != expect_level ||
        out->hdr.owner_ino != expect_owner ||
        out->hdr.count > CAPYFS_V3_BTREE_FANOUT) {
        return -1;
    }
    uint32_t saved_crc = out->hdr.crc32c;
    uint8_t saved_mac[16];
    v3_memcpy(saved_mac, out->hdr.node_mac, 16u);
    out->hdr.crc32c = 0u;
    v3_memzero(out->hdr.node_mac, 16u);
    uint32_t calc_crc = v3_crc32c(out, sizeof(*out));
    out->hdr.crc32c = calc_crc;
    if (calc_crc != saved_crc) return -1;

    uint8_t calc_mac[16];
    v3_compute_meta_mac16(mnt, V3_DOM_BTREE, phys_blk, out, sizeof(*out),
                          calc_mac);
    v3_memcpy(out->hdr.node_mac, saved_mac, 16u);
    if (v3_memcmp_ct(calc_mac, saved_mac, 16u) != 0) return -1;
    if (expect_mac8 && v3_memcmp_ct(calc_mac, expect_mac8, 8u) != 0) return -1;
    return 0;
}

static int btree_write_node_at(struct capyfs_v3_mount *mnt, uint64_t phys_blk,
                               struct capy_btree_node_v3 *node,
                               uint8_t out_mac8[8]) {
    btree_seal_node(mnt, phys_blk, node, out_mac8);
    struct buffer_head *bh = buffer_get(mnt->dev, (uint32_t)phys_blk);
    if (!bh) return -1;
    v3_memcpy(bh->data, node, sizeof(*node));
    buffer_mark_dirty(bh);
    buffer_release(bh);
    return 0;
}

/* Generation-gated CoW: never overwrite a committed B+Tree node in place */
static int btree_cow_write_node(struct capyfs_v3_mount *mnt, uint64_t ino,
                                uint64_t *io_node_blk,
                                struct capy_btree_node_v3 *node,
                                uint8_t out_mac8[8]) {
    if (node->hdr.birth_txg > mnt->super.txg) {
        return btree_write_node_at(mnt, *io_node_blk, node, out_mac8);
    }
    uint32_t pref_ag = (uint32_t)((ino - 1ULL) / CAPYFS_V3_MAX_INODES_PER_AG);
    uint64_t cow_blk = 0ULL;
    uint32_t got = 0u;
    if (v3_alloc_extent_min(mnt, pref_ag, 1u, 1u, &cow_blk, &got) != 0 ||
        got != 1u) {
        return -1;
    }
    if (btree_write_node_at(mnt, cow_blk, node, out_mac8) != 0) {
        (void)v3_free_extent(mnt, cow_blk, 1u);
        return -1;
    }
    v3_mark_uncommitted_extent(mnt, cow_blk, 1u);
    uint64_t old_blk = *io_node_blk;
    *io_node_blk = cow_blk;
    return v3_retire_extent(mnt, ino, NULL, old_blk, 1u);
}

int v3_extent_array_find(const struct capy_extent_v3 *arr, uint16_t count,
                         uint64_t logical_blk, uint16_t *out_idx) {
    uint16_t lo = 0u, hi = count;
    while (lo < hi) {
        uint16_t mid = (uint16_t)(lo + (hi - lo) / 2u);
        if (arr[mid].logical_block + arr[mid].block_count <= logical_blk) {
            lo = (uint16_t)(mid + 1u);
        } else {
            hi = mid;
        }
    }
    if (out_idx) *out_idx = lo;
    if (lo < count && logical_blk >= arr[lo].logical_block &&
        logical_blk < arr[lo].logical_block + arr[lo].block_count) {
        return 1;
    }
    return 0;
}

static uint16_t ptr_array_child(const struct capy_btree_ptr_v3 *ptrs,
                                uint16_t count, uint64_t logical_blk) {
    if (count <= 1u) return 0u;
    uint16_t idx = 0u;
    for (uint16_t i = 1u; i < count; ++i) {
        if (ptrs[i].min_logical_block <= logical_blk) idx = i;
        else break;
    }
    return idx;
}

int v3_lookup_extent_or_next(struct capyfs_v3_mount *mnt, uint64_t ino,
                             const struct capy_inode_v3 *inode,
                             uint64_t logical_blk,
                             struct capy_extent_v3 *out_ext,
                             uint64_t *out_next_mapped_lblk) {
    if (out_next_mapped_lblk) *out_next_mapped_lblk = UINT64_MAX;
    if (inode->fork_type == CAPYFS_V3_FORK_EXTENTS) {
        const struct capy_extent_v3 *exts =
            (const struct capy_extent_v3 *)inode->fork;
        uint16_t cnt = inode->extent_count;
        if (cnt > CAPYFS_V3_INLINE_EXTENTS) return -1;
        uint16_t idx = 0u;
        if (v3_extent_array_find(exts, cnt, logical_blk, &idx)) {
            if (out_ext) *out_ext = exts[idx];
            return 1;
        }
        if (out_next_mapped_lblk && idx < cnt) {
            *out_next_mapped_lblk = exts[idx].logical_block;
        }
        return 0;
    }
    if (inode->fork_type != CAPYFS_V3_FORK_BTREE) return 0;

    const struct capy_btree_root_v3 *root =
        (const struct capy_btree_root_v3 *)inode->fork;
    if (root->height == 0u || root->height > 3u || root->root_block == 0ULL) {
        return -1;
    }
    struct capy_btree_node_v3 *node =
        (struct capy_btree_node_v3 *)kalloc(sizeof(*node));
    if (!node) return -1;

    uint64_t cur_blk = root->root_block;
    uint8_t expect_mac[8];
    uint64_t next_min = UINT64_MAX;
    v3_memcpy(expect_mac, root->root_mac, 8u);

    for (uint32_t lvl = root->height; lvl > 1u; --lvl) {
        if (btree_read_node(mnt, cur_blk, ino, (uint16_t)(lvl - 1u), expect_mac,
                            node) != 0 ||
            node->hdr.count == 0u) {
            kfree(node);
            return -1;
        }
        uint16_t cidx = ptr_array_child(node->u.ptrs, node->hdr.count, logical_blk);
        if ((uint16_t)(cidx + 1u) < node->hdr.count) {
            next_min = node->u.ptrs[cidx + 1u].min_logical_block;
        }
        cur_blk = node->u.ptrs[cidx].child_block;
        v3_memcpy(expect_mac, node->u.ptrs[cidx].child_mac, 8u);
    }

    if (btree_read_node(mnt, cur_blk, ino, 0u, expect_mac, node) != 0) {
        kfree(node);
        return -1;
    }
    uint16_t idx = 0u;
    int hit = v3_extent_array_find(node->u.extents, node->hdr.count,
                                   logical_blk, &idx);
    if (hit) {
        if (out_ext) *out_ext = node->u.extents[idx];
    } else if (out_next_mapped_lblk) {
        *out_next_mapped_lblk = (idx < node->hdr.count)
                                    ? node->u.extents[idx].logical_block
                                    : next_min;
    }
    kfree(node);
    return hit;
}

int v3_lookup_extent(struct capyfs_v3_mount *mnt, uint64_t ino,
                     const struct capy_inode_v3 *inode,
                     uint64_t logical_blk,
                     struct capy_extent_v3 *out_ext) {
    return v3_lookup_extent_or_next(mnt, ino, inode, logical_blk, out_ext, NULL);
}

static int btree_promote_inline(struct capyfs_v3_mount *mnt, uint64_t ino,
                                struct capy_inode_v3 *inode) {
    uint64_t leaf_blk = 0;
    uint32_t got = 0;
    uint32_t pref_ag = (uint32_t)((ino - 1ULL) / CAPYFS_V3_MAX_INODES_PER_AG);
    if (v3_alloc_extent_min(mnt, pref_ag, 1u, 1u, &leaf_blk, &got) != 0 ||
        got != 1u) {
        return -1;
    }
    struct capy_btree_node_v3 *leaf =
        (struct capy_btree_node_v3 *)kalloc(sizeof(*leaf));
    if (!leaf) {
        (void)v3_free_extent(mnt, leaf_blk, 1u);
        return -1;
    }
    v3_memzero(leaf, sizeof(*leaf));
    leaf->hdr.level = 0u;
    leaf->hdr.owner_ino = ino;
    leaf->hdr.count = inode->extent_count;
    v3_memcpy(leaf->u.extents, inode->fork,
              inode->extent_count * sizeof(struct capy_extent_v3));

    uint8_t root_mac8[8];
    if (btree_write_node_at(mnt, leaf_blk, leaf, root_mac8) != 0) {
        kfree(leaf);
        (void)v3_free_extent(mnt, leaf_blk, 1u);
        return -1;
    }
    kfree(leaf);
    v3_mark_uncommitted_extent(mnt, leaf_blk, 1u);

    struct capy_btree_root_v3 broot;
    v3_memzero(&broot, sizeof(broot));
    broot.root_block = leaf_blk;
    broot.birth_txg = mnt->super.txg + 1ULL;
    broot.height = 1u;
    v3_memcpy(broot.root_mac, root_mac8, 8u);

    v3_memzero(inode->fork, sizeof(inode->fork));
    v3_memcpy(inode->fork, &broot, sizeof(broot));
    inode->fork_type = CAPYFS_V3_FORK_BTREE;
    inode->extent_count = 0u;
    inode->blocks_allocated += 1ULL;
    return 0;
}

static int btree_insert_recursive(struct capyfs_v3_mount *mnt, uint64_t ino,
                                  struct capy_inode_v3 *inode,
                                  uint64_t *io_node_blk, uint16_t level,
                                  const uint8_t expect_mac8[8],
                                  const struct capy_extent_v3 *ext,
                                  uint8_t out_updated_mac8[8],
                                  uint64_t *out_new_min,
                                  int *out_split,
                                  struct capy_btree_ptr_v3 *out_right_ptr) {
    struct capy_btree_node_v3 *node =
        (struct capy_btree_node_v3 *)kalloc(sizeof(*node));
    if (!node) return -1;
    if (btree_read_node(mnt, *io_node_blk, ino, level, expect_mac8, node) != 0) {
        kfree(node);
        return -1;
    }
    *out_split = 0;

    if (level == 0u) {
        uint16_t pos = 0u;
        int exists = v3_extent_array_find(node->u.extents, node->hdr.count,
                                          ext->logical_block, &pos);
        if (exists && node->u.extents[pos].logical_block == ext->logical_block &&
            node->u.extents[pos].block_count == ext->block_count) {
            node->u.extents[pos] = *ext;
            *out_new_min = node->u.extents[0].logical_block;
            int rc = btree_cow_write_node(mnt, ino, io_node_blk, node,
                                          out_updated_mac8);
            kfree(node);
            return rc;
        }
        if (node->hdr.count < CAPYFS_V3_BTREE_FANOUT) {
            for (uint16_t i = node->hdr.count; i > pos; --i) {
                node->u.extents[i] = node->u.extents[i - 1u];
            }
            node->u.extents[pos] = *ext;
            node->hdr.count++;
            *out_new_min = node->u.extents[0].logical_block;
            int rc = btree_cow_write_node(mnt, ino, io_node_blk, node,
                                          out_updated_mac8);
            kfree(node);
            return rc;
        }

        struct capy_extent_v3 *tmp = (struct capy_extent_v3 *)kalloc(
            (CAPYFS_V3_BTREE_FANOUT + 1u) * sizeof(*tmp));
        if (!tmp) {
            kfree(node);
            return -1;
        }
        for (uint16_t i = 0; i < pos; ++i) tmp[i] = node->u.extents[i];
        tmp[pos] = *ext;
        for (uint16_t i = pos; i < node->hdr.count; ++i) {
            tmp[i + 1u] = node->u.extents[i];
        }

        uint64_t right_blk = 0;
        uint32_t got = 0;
        uint32_t pref_ag = (uint32_t)((ino - 1ULL) / CAPYFS_V3_MAX_INODES_PER_AG);
        if (v3_alloc_extent_min(mnt, pref_ag, 1u, 1u, &right_blk, &got) != 0 ||
            got != 1u) {
            kfree(tmp);
            kfree(node);
            return -1;
        }
        struct capy_btree_node_v3 *right =
            (struct capy_btree_node_v3 *)kalloc(sizeof(*right));
        if (!right) {
            (void)v3_free_extent(mnt, right_blk, 1u);
            kfree(tmp);
            kfree(node);
            return -1;
        }

        uint16_t left_cnt = (CAPYFS_V3_BTREE_FANOUT + 1u) / 2u;
        uint16_t right_cnt = (CAPYFS_V3_BTREE_FANOUT + 1u) - left_cnt;

        v3_memzero(node->u.extents, sizeof(node->u.extents));
        node->hdr.count = left_cnt;
        v3_memcpy(node->u.extents, tmp, left_cnt * sizeof(tmp[0]));

        v3_memzero(right, sizeof(*right));
        right->hdr.level = 0u;
        right->hdr.owner_ino = ino;
        right->hdr.count = right_cnt;
        v3_memcpy(right->u.extents, &tmp[left_cnt], right_cnt * sizeof(tmp[0]));
        kfree(tmp);

        uint8_t right_mac8[8];
        if (btree_write_node_at(mnt, right_blk, right, right_mac8) != 0) {
            (void)v3_free_extent(mnt, right_blk, 1u);
            kfree(right);
            kfree(node);
            return -1;
        }
        v3_mark_uncommitted_extent(mnt, right_blk, 1u);
        if (btree_cow_write_node(mnt, ino, io_node_blk, node,
                                 out_updated_mac8) != 0) {
            kfree(right);
            kfree(node);
            return -1;
        }
        inode->blocks_allocated += 1ULL;
        *out_new_min = node->u.extents[0].logical_block;
        *out_split = 1;
        out_right_ptr->min_logical_block = right->u.extents[0].logical_block;
        out_right_ptr->child_block = right_blk;
        out_right_ptr->birth_txg = mnt->super.txg + 1ULL;
        v3_memcpy(out_right_ptr->child_mac, right_mac8, 8u);
        kfree(right);
        kfree(node);
        return 0;
    }

    uint16_t cidx = ptr_array_child(node->u.ptrs, node->hdr.count, ext->logical_block);
    uint64_t child_blk = node->u.ptrs[cidx].child_block;
    uint8_t child_mac8[8];
    uint64_t child_min = 0;
    int child_split = 0;
    struct capy_btree_ptr_v3 new_ptr;
    v3_memzero(&new_ptr, sizeof(new_ptr));

    if (btree_insert_recursive(mnt, ino, inode, &child_blk,
                               (uint16_t)(level - 1u),
                               node->u.ptrs[cidx].child_mac, ext, child_mac8,
                               &child_min, &child_split, &new_ptr) != 0) {
        kfree(node);
        return -1;
    }
    node->u.ptrs[cidx].child_block = child_blk;
    node->u.ptrs[cidx].min_logical_block = child_min;
    node->u.ptrs[cidx].birth_txg = mnt->super.txg + 1ULL;
    v3_memcpy(node->u.ptrs[cidx].child_mac, child_mac8, 8u);

    if (!child_split) {
        *out_new_min = node->u.ptrs[0].min_logical_block;
        int rc = btree_cow_write_node(mnt, ino, io_node_blk, node,
                                      out_updated_mac8);
        kfree(node);
        return rc;
    }

    uint16_t ins = (uint16_t)(cidx + 1u);
    if (node->hdr.count < CAPYFS_V3_BTREE_FANOUT) {
        for (uint16_t i = node->hdr.count; i > ins; --i) {
            node->u.ptrs[i] = node->u.ptrs[i - 1u];
        }
        node->u.ptrs[ins] = new_ptr;
        node->hdr.count++;
        *out_new_min = node->u.ptrs[0].min_logical_block;
        int rc = btree_cow_write_node(mnt, ino, io_node_blk, node,
                                      out_updated_mac8);
        kfree(node);
        return rc;
    }

    struct capy_btree_ptr_v3 *ptmp = (struct capy_btree_ptr_v3 *)kalloc(
        (CAPYFS_V3_BTREE_FANOUT + 1u) * sizeof(*ptmp));
    if (!ptmp) {
        kfree(node);
        return -1;
    }
    for (uint16_t i = 0; i < ins; ++i) ptmp[i] = node->u.ptrs[i];
    ptmp[ins] = new_ptr;
    for (uint16_t i = ins; i < node->hdr.count; ++i) {
        ptmp[i + 1u] = node->u.ptrs[i];
    }

    uint64_t right_blk = 0;
    uint32_t got = 0;
    uint32_t pref_ag = (uint32_t)((ino - 1ULL) / CAPYFS_V3_MAX_INODES_PER_AG);
    if (v3_alloc_extent_min(mnt, pref_ag, 1u, 1u, &right_blk, &got) != 0 ||
        got != 1u) {
        kfree(ptmp);
        kfree(node);
        return -1;
    }
    struct capy_btree_node_v3 *right =
        (struct capy_btree_node_v3 *)kalloc(sizeof(*right));
    if (!right) {
        (void)v3_free_extent(mnt, right_blk, 1u);
        kfree(ptmp);
        kfree(node);
        return -1;
    }

    uint16_t left_cnt = (CAPYFS_V3_BTREE_FANOUT + 1u) / 2u;
    uint16_t right_cnt = (CAPYFS_V3_BTREE_FANOUT + 1u) - left_cnt;

    v3_memzero(node->u.ptrs, sizeof(node->u.ptrs));
    node->hdr.count = left_cnt;
    v3_memcpy(node->u.ptrs, ptmp, left_cnt * sizeof(ptmp[0]));

    v3_memzero(right, sizeof(*right));
    right->hdr.level = level;
    right->hdr.owner_ino = ino;
    right->hdr.count = right_cnt;
    v3_memcpy(right->u.ptrs, &ptmp[left_cnt], right_cnt * sizeof(ptmp[0]));
    kfree(ptmp);

    uint8_t right_mac8[8];
    if (btree_write_node_at(mnt, right_blk, right, right_mac8) != 0) {
        (void)v3_free_extent(mnt, right_blk, 1u);
        kfree(right);
        kfree(node);
        return -1;
    }
    v3_mark_uncommitted_extent(mnt, right_blk, 1u);
    if (btree_cow_write_node(mnt, ino, io_node_blk, node,
                             out_updated_mac8) != 0) {
        kfree(right);
        kfree(node);
        return -1;
    }
    inode->blocks_allocated += 1ULL;
    *out_new_min = node->u.ptrs[0].min_logical_block;
    *out_split = 1;
    out_right_ptr->min_logical_block = right->u.ptrs[0].min_logical_block;
    out_right_ptr->child_block = right_blk;
    out_right_ptr->birth_txg = mnt->super.txg + 1ULL;
    v3_memcpy(out_right_ptr->child_mac, right_mac8, 8u);
    kfree(right);
    kfree(node);
    return 0;
}

int v3_upsert_extent(struct capyfs_v3_mount *mnt, uint64_t ino,
                     struct capy_inode_v3 *inode,
                     const struct capy_extent_v3 *ext) {
    if (inode->fork_type == CAPYFS_V3_FORK_EXTENTS) {
        struct capy_extent_v3 *exts = (struct capy_extent_v3 *)inode->fork;
        uint16_t pos = 0u;
        int exists = v3_extent_array_find(exts, inode->extent_count,
                                          ext->logical_block, &pos);
        if (exists && exts[pos].logical_block == ext->logical_block &&
            exts[pos].block_count == ext->block_count) {
            exts[pos] = *ext;
            return 0;
        }
        if (inode->extent_count < CAPYFS_V3_INLINE_EXTENTS) {
            for (uint16_t i = inode->extent_count; i > pos; --i) {
                exts[i] = exts[i - 1u];
            }
            exts[pos] = *ext;
            inode->extent_count++;
            return 0;
        }
        if (btree_promote_inline(mnt, ino, inode) != 0) return -1;
    }

    struct capy_btree_root_v3 broot;
    v3_memcpy(&broot, inode->fork, sizeof(broot));
    uint64_t root_blk = broot.root_block;
    uint8_t updated_mac8[8];
    uint64_t left_min = 0;
    int split = 0;
    struct capy_btree_ptr_v3 right_ptr;
    v3_memzero(&right_ptr, sizeof(right_ptr));

    if (btree_insert_recursive(mnt, ino, inode, &root_blk,
                               (uint16_t)(broot.height - 1u), broot.root_mac,
                               ext, updated_mac8, &left_min, &split,
                               &right_ptr) != 0) {
        return -1;
    }
    broot.root_block = root_blk;
    broot.birth_txg = mnt->super.txg + 1ULL;
    v3_memcpy(broot.root_mac, updated_mac8, 8u);

    if (split) {
        if (broot.height >= 3u) return -1;
        uint64_t new_root_blk = 0;
        uint32_t got = 0;
        uint32_t pref_ag = (uint32_t)((ino - 1ULL) / CAPYFS_V3_MAX_INODES_PER_AG);
        if (v3_alloc_extent_min(mnt, pref_ag, 1u, 1u, &new_root_blk, &got) != 0 ||
            got != 1u) {
            return -1;
        }
        struct capy_btree_node_v3 *rnode =
            (struct capy_btree_node_v3 *)kalloc(sizeof(*rnode));
        if (!rnode) {
            (void)v3_free_extent(mnt, new_root_blk, 1u);
            return -1;
        }
        v3_memzero(rnode, sizeof(*rnode));
        rnode->hdr.level = (uint16_t)broot.height;
        rnode->hdr.owner_ino = ino;
        rnode->hdr.count = 2u;
        rnode->u.ptrs[0].min_logical_block = left_min;
        rnode->u.ptrs[0].child_block = broot.root_block;
        rnode->u.ptrs[0].birth_txg = mnt->super.txg + 1ULL;
        v3_memcpy(rnode->u.ptrs[0].child_mac, updated_mac8, 8u);
        rnode->u.ptrs[1] = right_ptr;

        uint8_t new_root_mac[8];
        int wrc = btree_write_node_at(mnt, new_root_blk, rnode, new_root_mac);
        kfree(rnode);
        if (wrc != 0) {
            (void)v3_free_extent(mnt, new_root_blk, 1u);
            return -1;
        }
        v3_mark_uncommitted_extent(mnt, new_root_blk, 1u);

        broot.root_block = new_root_blk;
        broot.height++;
        broot.birth_txg = mnt->super.txg + 1ULL;
        v3_memcpy(broot.root_mac, new_root_mac, 8u);
        inode->blocks_allocated += 1ULL;
    }

    v3_memcpy(inode->fork, &broot, sizeof(broot));
    return 0;
}

void v3_btree_free_recursive(struct capyfs_v3_mount *mnt, uint64_t ino,
                             uint64_t blk, uint16_t level,
                             const uint8_t expect_mac8[8]) {
    struct capy_btree_node_v3 *node =
        (struct capy_btree_node_v3 *)kalloc(sizeof(*node));
    if (!node) return;
    if (btree_read_node(mnt, blk, ino, level, expect_mac8, node) == 0) {
        if (level == 0u) {
            for (uint16_t i = 0; i < node->hdr.count; ++i) {
                (void)v3_retire_extent(mnt, ino, NULL,
                                       node->u.extents[i].phys_block,
                                       node->u.extents[i].block_count);
            }
        } else {
            for (uint16_t i = 0; i < node->hdr.count; ++i) {
                v3_btree_free_recursive(mnt, ino, node->u.ptrs[i].child_block,
                                        (uint16_t)(level - 1u),
                                        node->u.ptrs[i].child_mac);
            }
        }
    }
    kfree(node);
    (void)v3_retire_extent(mnt, ino, NULL, blk, 1u);
}

int v3_btree_clone_recursive(struct capyfs_v3_mount *mnt,
                             uint64_t src_ino, uint64_t src_blk,
                             uint16_t level, const uint8_t src_mac8[8],
                             uint64_t dst_ino, struct capy_inode_v3 *dst) {
    struct capy_btree_node_v3 *node =
        (struct capy_btree_node_v3 *)kalloc(sizeof(*node));
    if (!node) return -1;
    if (btree_read_node(mnt, src_blk, src_ino, level, src_mac8, node) != 0) {
        kfree(node);
        return -1;
    }
    if (level == 0u) {
        for (uint16_t i = 0; i < node->hdr.count; ++i) {
            struct capy_extent_v3 ext = node->u.extents[i];
            ext.flags |= CAPYFS_V3_EXTENT_FLAG_SHARED;
            if (v3_reflink_inc(mnt, ext.phys_block, ext.block_count) != 0 ||
                v3_upsert_extent(mnt, dst_ino, dst, &ext) != 0) {
                kfree(node);
                return -1;
            }
            dst->blocks_allocated += ext.block_count;
        }
    } else {
        for (uint16_t i = 0; i < node->hdr.count; ++i) {
            if (v3_btree_clone_recursive(mnt, src_ino,
                                         node->u.ptrs[i].child_block,
                                         (uint16_t)(level - 1u),
                                         node->u.ptrs[i].child_mac, dst_ino,
                                         dst) != 0) {
                kfree(node);
                return -1;
            }
        }
    }
    kfree(node);
    return 0;
}

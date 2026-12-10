#include "internal/capyfs_v3_internal.h"

struct migrate_ctx {
    struct block_device *src_dev;
    struct capy_super src_super;
    struct capyfs_v3_mount *dst_mnt;
    struct capyfs_migrate_report *rep;
    uint8_t *io_buf;      /* 64 KiB transfer + verify buffer */
    uint8_t *verify_buf;  /* 64 KiB readback verify buffer */
    uint8_t *idx_l1;      /* 4 KiB v2 single-indirect cache */
    uint8_t *idx_l2;      /* 4 KiB v2 double-indirect root */
    uint8_t *idx_l3;      /* 4 KiB v2 double-indirect leaf */
};

static int v2_read_inode_raw(struct migrate_ctx *mc, uint32_t ino,
                             struct capy_inode_disk *out, uint8_t *blk_scratch) {
    if (ino >= mc->src_super.inode_count) return -1;
    uint32_t per_blk = CAPYFS_BLOCK_SIZE / (uint32_t)sizeof(struct capy_inode_disk);
    uint32_t blk = mc->src_super.inode_start + (ino / per_blk);
    uint32_t idx = ino % per_blk;
    if (block_device_read(mc->src_dev, blk, blk_scratch) != 0) return -1;
    *out = ((const struct capy_inode_disk *)blk_scratch)[idx];
    return 0;
}

static int v2_map_block_raw(struct migrate_ctx *mc,
                            const struct capy_inode_disk *inode,
                            uint32_t logical_blk, uint32_t *out_phys) {
    *out_phys = 0u;
    if (logical_blk < 12u) {
        *out_phys = inode->direct[logical_blk];
        return 0;
    }
    if (inode->indirect == 0u) return 0;
    int bulk = (inode->mode == VFS_MODE_FILE && inode->reserved == CAPYFS_INODE_BULK);
    uint32_t idx = logical_blk - 12u;
    uint32_t single = CAPYFS_INDIRECT_ENTRIES - (uint32_t)bulk;
    if (block_device_read(mc->src_dev, inode->indirect, mc->idx_l1) != 0) {
        return -1;
    }
    const uint32_t *l1 = (const uint32_t *)mc->idx_l1;
    if (idx < single) {
        *out_phys = l1[idx];
        return 0;
    }
    if (!bulk) return -1;
    uint32_t rem = idx - single;
    uint32_t root_blk = l1[single];
    if (root_blk == 0u) return 0;
    if (block_device_read(mc->src_dev, root_blk, mc->idx_l2) != 0) return -1;
    const uint32_t *l2 = (const uint32_t *)mc->idx_l2;
    uint32_t leaf_blk = l2[rem / CAPYFS_INDIRECT_ENTRIES];
    if (leaf_blk == 0u) return 0;
    if (block_device_read(mc->src_dev, leaf_blk, mc->idx_l3) != 0) return -1;
    const uint32_t *l3 = (const uint32_t *)mc->idx_l3;
    *out_phys = l3[rem % CAPYFS_INDIRECT_ENTRIES];
    return 0;
}

static int compute_v2_meta_digest(struct block_device *src_dev,
                                  const struct capy_super *sb,
                                  uint8_t out_sha[32]) {
    struct sha256_ctx ctx;
    uint8_t *blk = (uint8_t *)kalloc(CAPYFS_BLOCK_SIZE);
    if (!blk) return -1;
    sha256_init(&ctx);
    for (uint32_t b = 0; b < sb->data_start; ++b) {
        if (block_device_read(src_dev, b, blk) != 0) {
            kfree(blk);
            return -1;
        }
        sha256_update(&ctx, blk, CAPYFS_BLOCK_SIZE);
    }
    sha256_final(&ctx, out_sha);
    kfree(blk);
    return 0;
}

static int storage_disjoint(const struct block_device *src, const struct block_device *dst) {
    struct block_backing a = {0}, b = {0};
    if (!src->ops || !dst->ops || !src->ops->backing || !dst->ops->backing ||
        src->ops->backing(src->ctx, &a) || dst->ops->backing(dst->ctx, &b) ||
        !a.identity_namespace || a.identity_namespace != b.identity_namespace)
        return 0;
    if (a.device != b.device || a.object != b.object) return 1;
    uint64_t src_bytes = (uint64_t)src->block_size * src->block_count;
    uint64_t dst_bytes = (uint64_t)dst->block_size * dst->block_count;
    if (a.offset <= b.offset) return src_bytes <= b.offset - a.offset;
    return dst_bytes <= a.offset - b.offset;
}

static int migrate_file_Verified(struct migrate_ctx *mc,
                                 const struct capy_inode_disk *v2_file,
                                 uint64_t dst_ino) {
    struct capy_inode_v3 dst_disk;
    if (v3_read_inode(mc->dst_mnt, dst_ino, &dst_disk) != 0) return -1;

    struct sha256_ctx src_sha;
    sha256_init(&src_sha);

    uint32_t total = v2_file->size;
    uint32_t offset = 0u;
    const uint32_t batch_cap = CAPYFS_V3_MAX_EXTENT_BLOCKS * CAPYFS_BLOCK_SIZE;

    while (offset < total) {
        uint32_t chunk = total - offset;
        if (chunk > batch_cap) chunk = batch_cap;
        uint32_t blocks = (chunk + CAPYFS_BLOCK_SIZE - 1u) / CAPYFS_BLOCK_SIZE;
        uint32_t first_lblk = offset / CAPYFS_BLOCK_SIZE;

        /* Coalesce contiguous v2 source reads when possible */
        uint32_t b = 0u;
        while (b < blocks) {
            uint32_t phys0 = 0u;
            if (v2_map_block_raw(mc, v2_file, first_lblk + b, &phys0) != 0) {
                return -1;
            }
            if (phys0 == 0u) {
                v3_memzero(mc->io_buf + (size_t)b * CAPYFS_BLOCK_SIZE,
                           CAPYFS_BLOCK_SIZE);
                b++;
                continue;
            }
            uint32_t run = 1u;
            while (b + run < blocks) {
                uint32_t phys_next = 0u;
                if (v2_map_block_raw(mc, v2_file, first_lblk + b + run,
                                     &phys_next) != 0) {
                    return -1;
                }
                if (phys_next != phys0 + run) break;
                run++;
            }
            if (block_device_read_run(mc->src_dev, phys0, run,
                                      mc->io_buf + (size_t)b * CAPYFS_BLOCK_SIZE) != 0) {
                return -1;
            }
            b += run;
        }

        sha256_update(&src_sha, mc->io_buf, chunk);
        size_t wr = 0u;
        if (v3_inode_write_bytes(mc->dst_mnt, dst_ino, &dst_disk,
                                 (uint64_t)offset, mc->io_buf, chunk,
                                 &wr) != 0 ||
            wr != chunk) {
            return -1;
        }
        offset += chunk;
    }

    if (v3_write_inode(mc->dst_mnt, dst_ino, &dst_disk) != 0) return -1;

    uint8_t expect_digest[32];
    uint8_t actual_digest[32];
    sha256_final(&src_sha, expect_digest);

    /* Read back from CapyFS v3 and verify end-to-end SHA-256 + Merkle MACs */
    struct sha256_ctx dst_sha;
    sha256_init(&dst_sha);
    offset = 0u;
    while (offset < total) {
        uint32_t chunk = total - offset;
        if (chunk > batch_cap) chunk = batch_cap;
        size_t rd = 0u;
        if (v3_inode_read_bytes(mc->dst_mnt, dst_ino, &dst_disk,
                                (uint64_t)offset, mc->verify_buf, chunk,
                                &rd) != 0 ||
            rd != chunk) {
            return -1;
        }
        sha256_update(&dst_sha, mc->verify_buf, chunk);
        offset += chunk;
    }
    sha256_final(&dst_sha, actual_digest);
    if (v3_memcmp_ct(expect_digest, actual_digest, 32u) != 0) return -1;

    mc->rep->files_migrated++;
    mc->rep->bytes_migrated += total;
    if (dst_disk.fork_type == CAPYFS_V3_FORK_INLINE) {
        mc->rep->inline_files++;
    } else if (dst_disk.fork_type == CAPYFS_V3_FORK_EXTENTS) {
        mc->rep->extents_created += dst_disk.extent_count;
    } else {
        mc->rep->extents_created +=
            (total + batch_cap - 1u) / batch_cap;
    }
    return 0;
}

static int migrate_dir_recursive(struct migrate_ctx *mc, uint32_t v2_dir_ino,
                                 uint64_t v3_dir_ino, uint32_t depth) {
    if (depth > 32u) return -1;
    uint8_t *dir_blk = (uint8_t *)kalloc(CAPYFS_BLOCK_SIZE);
    uint8_t *ino_blk = (uint8_t *)kalloc(CAPYFS_BLOCK_SIZE);
    if (!dir_blk || !ino_blk) {
        if (dir_blk) kfree(dir_blk);
        if (ino_blk) kfree(ino_blk);
        return -1;
    }

    struct capy_inode_disk v2_dir;
    if (v2_read_inode_raw(mc, v2_dir_ino, &v2_dir, ino_blk) != 0 ||
        (v2_dir.mode & VFS_MODE_DIR) == 0u) {
        kfree(ino_blk);
        kfree(dir_blk);
        return -1;
    }

    uint32_t ent_sz = (uint32_t)sizeof(struct capy_dirent_disk);
    uint32_t ents_per_blk = CAPYFS_BLOCK_SIZE / ent_sz;
    uint32_t total_ents = v2_dir.size / ent_sz;

    for (uint32_t i = 0; i < total_ents; ++i) {
        uint32_t lblk = i / ents_per_blk;
        uint32_t slot = i % ents_per_blk;
        uint32_t phys = 0u;
        if (v2_map_block_raw(mc, &v2_dir, lblk, &phys) != 0) {
            kfree(ino_blk);
            kfree(dir_blk);
            return -1;
        }
        if (phys == 0u) continue;
        if (slot == 0u || i == 0u) {
            if (block_device_read(mc->src_dev, phys, dir_blk) != 0) {
                kfree(ino_blk);
                kfree(dir_blk);
                return -1;
            }
        }
        struct capy_dirent_disk dent =
            ((const struct capy_dirent_disk *)dir_blk)[slot];
        if (dent.ino == 0u || dent.name[0] == '\0') continue;

        char safe_name[CAPYFS_NAME_MAX + 1u];
        v3_memcpy(safe_name, dent.name, CAPYFS_NAME_MAX);
        safe_name[CAPYFS_NAME_MAX] = '\0';

        struct capy_inode_disk child_v2;
        if (v2_read_inode_raw(mc, dent.ino, &child_v2, ino_blk) != 0) {
            kfree(ino_blk);
            kfree(dir_blk);
            return -1;
        }

        uint32_t pref_ag =
            (uint32_t)((v3_dir_ino - 1ULL) / CAPYFS_V3_MAX_INODES_PER_AG);
        uint64_t child_v3_ino = 0ULL;
        if (v3_alloc_inode(mc->dst_mnt, pref_ag, &child_v3_ino) != 0) {
            kfree(ino_blk);
            kfree(dir_blk);
            return -1;
        }

        int is_dir = (child_v2.mode & VFS_MODE_DIR) != 0u;
        struct capy_inode_v3 child_v3;
        v3_memzero(&child_v3, sizeof(child_v3));
        child_v3.mode = is_dir ? VFS_MODE_DIR : VFS_MODE_FILE;
        child_v3.links = is_dir ? 2u : (child_v2.links ? child_v2.links : 1u);
        child_v3.uid = child_v2.uid;
        child_v3.gid = child_v2.gid;
        child_v3.perm = child_v2.perm;
        child_v3.btime_ns = v3_now_ns();
        child_v3.mtime_ns = child_v3.btime_ns;
        child_v3.ctime_ns = child_v3.btime_ns;
        child_v3.fork_type = is_dir ? CAPYFS_V3_FORK_EXTENTS
                                    : CAPYFS_V3_FORK_INLINE;

        struct capy_inode_v3 parent_v3;
        if (v3_write_inode(mc->dst_mnt, child_v3_ino, &child_v3) != 0 ||
            v3_read_inode(mc->dst_mnt, v3_dir_ino, &parent_v3) != 0 ||
            v3_dir_add(mc->dst_mnt, v3_dir_ino, &parent_v3, safe_name,
                       child_v3_ino, child_v3.mode) != 0) {
            kfree(ino_blk);
            kfree(dir_blk);
            return -1;
        }

        if (is_dir) {
            mc->rep->dirs_migrated++;
            if (migrate_dir_recursive(mc, dent.ino, child_v3_ino,
                                      depth + 1u) != 0) {
                kfree(ino_blk);
                kfree(dir_blk);
                return -1;
            }
        } else {
            if (migrate_file_Verified(mc, &child_v2, child_v3_ino) != 0) {
                kfree(ino_blk);
                kfree(dir_blk);
                return -1;
            }
        }
        if (v3_tx_maybe_pace(mc->dst_mnt, 0ULL, NULL) != 0) {
            kfree(ino_blk);
            kfree(dir_blk);
            return -1;
        }
    }

    kfree(ino_blk);
    kfree(dir_blk);
    return 0;
}

int capyfs_migrate_v2_to_v3(struct block_device *src_v2_dev,
                            struct block_device *dst_v3_dev,
                            struct capyfs_migrate_report *out_report) {
    struct capyfs_migrate_report local_rep;
    v3_memzero(&local_rep, sizeof(local_rep));
    if (out_report) v3_memzero(out_report, sizeof(*out_report));

    if (!src_v2_dev || !dst_v3_dev || src_v2_dev == dst_v3_dev ||
        src_v2_dev->block_size != CAPYFS_BLOCK_SIZE ||
        dst_v3_dev->block_size != CAPYFS_V3_BLOCK_SIZE) {
        return -1;
    }

    if (!storage_disjoint(src_v2_dev, dst_v3_dev)) return -1;
    if (buffer_cache_sync(src_v2_dev) != 0) return -1;
    uint8_t *blk0 = (uint8_t *)kalloc(CAPYFS_BLOCK_SIZE);
    if (!blk0) return -1;
    if (block_device_read(src_v2_dev, 0u, blk0) != 0) {
        kfree(blk0);
        return -1;
    }
    struct capy_super src_sb = *(const struct capy_super *)blk0;
    kfree(blk0);

    if (src_sb.magic != CAPYFS_MAGIC || src_sb.version != CAPYFS_VERSION ||
        src_sb.block_size != CAPYFS_BLOCK_SIZE ||
        src_sb.data_start >= src_sb.block_count) {
        return -1;
    }

    uint8_t meta_before[32], meta_after[32];
    if (compute_v2_meta_digest(src_v2_dev, &src_sb, meta_before) != 0) {
        return -1;
    }
    if (buffer_cache_sync(dst_v3_dev) != 0) return -1;
    buffer_cache_invalidate(src_v2_dev);
    buffer_cache_invalidate(dst_v3_dev);
    if (capyfs_v3_format(dst_v3_dev, dst_v3_dev->block_count, NULL) != 0) {
        return -1;
    }

    struct super_block tmp_sb;
    v3_memzero(&tmp_sb, sizeof(tmp_sb));
    if (mount_capyfs_v3(dst_v3_dev, &tmp_sb) != 0) {
        return -1;
    }

    struct migrate_ctx mc;
    v3_memzero(&mc, sizeof(mc));
    mc.src_dev = src_v2_dev;
    mc.src_super = src_sb;
    mc.dst_mnt = (struct capyfs_v3_mount *)tmp_sb.fs_private;
    mc.rep = &local_rep;

    const size_t batch_bytes = CAPYFS_V3_MAX_EXTENT_BLOCKS * CAPYFS_BLOCK_SIZE;
    mc.io_buf = (uint8_t *)kalloc(batch_bytes);
    mc.verify_buf = (uint8_t *)kalloc(batch_bytes);
    mc.idx_l1 = (uint8_t *)kalloc(3u * CAPYFS_BLOCK_SIZE);
    if (!mc.io_buf || !mc.verify_buf || !mc.idx_l1) {
        if (mc.io_buf) kfree(mc.io_buf);
        if (mc.verify_buf) kfree(mc.verify_buf);
        if (mc.idx_l1) kfree(mc.idx_l1);
        return -1;
    }
    mc.idx_l2 = mc.idx_l1 + CAPYFS_BLOCK_SIZE;
    mc.idx_l3 = mc.idx_l1 + 2u * CAPYFS_BLOCK_SIZE;

    /* Preserve root directory permissions/owner */
    struct capy_inode_disk root_v2;
    struct capy_inode_v3 root_v3;
    int rc = -1;
    if (v2_read_inode_raw(&mc, 0u, &root_v2, mc.idx_l1) == 0 &&
        v3_read_inode(mc.dst_mnt, CAPYFS_V3_ROOT_INO, &root_v3) == 0) {
        root_v3.uid = root_v2.uid;
        root_v3.gid = root_v2.gid;
        root_v3.perm = root_v2.perm;
        if (v3_write_inode(mc.dst_mnt, CAPYFS_V3_ROOT_INO, &root_v3) == 0 &&
            migrate_dir_recursive(&mc, 0u, CAPYFS_V3_ROOT_INO, 0u) == 0) {
            mc.dst_mnt->super.flags |= CAPYFS_V3_SUPER_FLAG_MIGRATED;
            rc = v3_tx_sync(mc.dst_mnt, 1);
        }
    }

    kfree(mc.idx_l1);
    kfree(mc.verify_buf);
    kfree(mc.io_buf);

    /* Release temporary mount structures */
    if (tmp_sb.root) {
        if (tmp_sb.root->inode) {
            kfree(tmp_sb.root->inode->private_data);
            kfree(tmp_sb.root->inode);
        }
        kfree(tmp_sb.root);
    }
    if (mc.dst_mnt->intent_jrnl.buffer) kfree(mc.dst_mnt->intent_jrnl.buffer);
    if (mc.dst_mnt->ag_macs) kfree(mc.dst_mnt->ag_macs);
    v3_memzero(mc.dst_mnt, sizeof(*mc.dst_mnt));
    kfree(mc.dst_mnt);

    if (rc != 0) return -1;

    struct fsck_result fres;
    if (fsck_v3_check(dst_v3_dev, &fres) != 0 || !fres.clean) {
        return -1;
    }
    if (compute_v2_meta_digest(src_v2_dev, &src_sb, meta_after) != 0 ||
        v3_memcmp_ct(meta_before, meta_after, 32u) != 0) {
        return -1;
    }

    local_rep.dirs_migrated++; /* count root dir */
    local_rep.digest_verified = 1;
    local_rep.source_untouched_verified = 1;
    if (out_report) *out_report = local_rep;
    return 0;
}

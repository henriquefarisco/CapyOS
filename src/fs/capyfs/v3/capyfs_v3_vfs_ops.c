#include "internal/capyfs_v3_internal.h"

#define V3_DOM_ROOTMAC 2u

static struct capyfs_v3_mount *v3_inode_mnt(const struct inode *inode) {
    if (!inode || !inode->private_data) return NULL;
    return ((const struct capyfs_v3_inode_priv *)inode->private_data)->mnt;
}

static uint64_t v3_inode_num(const struct inode *inode) {
    if (!inode || !inode->private_data) return 0ULL;
    return ((const struct capyfs_v3_inode_priv *)inode->private_data)->ino;
}

struct inode *v3_alloc_vfs_inode(struct super_block *sb,
                                 struct capyfs_v3_mount *mnt, uint64_t ino,
                                 const struct capy_inode_v3 *disk) {
    struct inode *v = (struct inode *)kalloc(sizeof(*v));
    if (!v) return NULL;
    struct capyfs_v3_inode_priv *priv =
        (struct capyfs_v3_inode_priv *)kalloc(sizeof(*priv));
    if (!priv) {
        kfree(v);
        return NULL;
    }
    priv->mnt = mnt;
    priv->ino = ino;
    v->sb = sb;
    v->ino = (uint32_t)(ino > 0xFFFFFFFFULL ? 0xFFFFFFFFu : ino);
    v->mode = disk->mode;
    v->size = disk->size;
    v->uid = disk->uid;
    v->gid = disk->gid;
    v->perm = disk->perm;
    v->ops = capyfs_v3_file_ops();
    v->private_data = priv;
    return v;
}

int capyfs_v3_is_v3_inode(const struct inode *inode) {
    return (inode && inode->ops == capyfs_v3_file_ops()) ? 1 : 0;
}

int capyfs_v3_free_blocks(const struct inode *inode, uint64_t *available) {
    const struct capyfs_v3_mount *mnt = v3_inode_mnt(inode);
    if (!mnt || !available || mnt->super.blocks_used > mnt->super.block_count) return -1;
    uint64_t free = mnt->super.block_count - mnt->super.blocks_used;
    uint64_t reserve = 1u + CAPYFS_V3_COW_RESERVE_BLOCKS;
    *available = free > reserve ? free - reserve : 0;
    return 0;
}

static int v3_vfs_open(struct inode *inode, struct file *file) {
    (void)inode;
    (void)file;
    return 0;
}

static int v3_vfs_close(struct file *file) {
    if (!file || !file->dentry || !file->dentry->inode) return 0;
    if (file->flags & VFS_OPEN_WRITE) {
        struct capyfs_v3_mount *mnt = v3_inode_mnt(file->dentry->inode);
        if (mnt) return v3_tx_sync(mnt, 0);
    }
    return 0;
}

static int v3_vfs_fsync(struct file *file) {
    if (!file || !file->dentry || !file->dentry->inode) return -1;
    struct capyfs_v3_mount *mnt = v3_inode_mnt(file->dentry->inode);
    if (!mnt) return -1;
    return v3_tx_sync(mnt, 1);
}

static int v3_vfs_lookup(struct inode *dir, const char *name,
                         struct inode **out_inode) {
    if (!dir || !name || !out_inode || (dir->mode & VFS_MODE_DIR) == 0u) {
        return -1;
    }
    struct capyfs_v3_mount *mnt = v3_inode_mnt(dir);
    uint64_t dir_ino = v3_inode_num(dir);
    if (!mnt || dir_ino == 0ULL) return -1;

    struct capy_inode_v3 dir_disk;
    if (v3_read_inode(mnt, dir_ino, &dir_disk) != 0) return -1;
    dir->size = dir_disk.size;

    struct capy_dirent_v3 ent;
    if (v3_dir_lookup(mnt, dir_ino, &dir_disk, name, &ent) != 0) return -1;

    struct capy_inode_v3 child_disk;
    if (v3_read_inode(mnt, ent.ino, &child_disk) != 0) return -1;

    struct inode *child = v3_alloc_vfs_inode(dir->sb, mnt, ent.ino, &child_disk);
    if (!child) return -1;
    *out_inode = child;
    return 0;
}

static int v3_vfs_create(struct inode *dir, const char *name, uint16_t mode,
                         const struct vfs_metadata *meta,
                         struct inode **out_inode) {
    if (!dir || !name || !out_inode || (dir->mode & VFS_MODE_DIR) == 0u) {
        return -1;
    }
    size_t nlen = v3_strlen(name);
    if (nlen == 0u || nlen >= CAPYFS_V3_DIR_NAME_MAX) return -1;

    struct capyfs_v3_mount *mnt = v3_inode_mnt(dir);
    uint64_t dir_ino = v3_inode_num(dir);
    if (!mnt || dir_ino == 0ULL) return -1;

    struct capy_inode_v3 dir_disk;
    if (v3_read_inode(mnt, dir_ino, &dir_disk) != 0) return -1;
    if (v3_dir_lookup(mnt, dir_ino, &dir_disk, name, NULL) == 0) return -1;

    uint32_t pref_ag = (uint32_t)((dir_ino - 1ULL) / CAPYFS_V3_MAX_INODES_PER_AG);
    uint64_t new_ino = 0ULL;
    if (v3_alloc_inode(mnt, pref_ag, &new_ino) != 0) return -1;

    struct capy_inode_v3 child_disk;
    v3_memzero(&child_disk, sizeof(child_disk));
    child_disk.mode = mode;
    child_disk.links = (mode & VFS_MODE_DIR) ? 2u : 1u;
    child_disk.uid = meta ? meta->uid : 0u;
    child_disk.gid = meta ? meta->gid : 0u;
    child_disk.perm = meta ? meta->perm : ((mode & VFS_MODE_DIR) ? 0755u : 0644u);
    child_disk.btime_ns = v3_now_ns();
    child_disk.mtime_ns = child_disk.btime_ns;
    child_disk.ctime_ns = child_disk.btime_ns;
    child_disk.fork_type = (mode & VFS_MODE_DIR) ? CAPYFS_V3_FORK_EXTENTS
                                                 : CAPYFS_V3_FORK_INLINE;

    if (v3_write_inode(mnt, new_ino, &child_disk) != 0) {
        (void)v3_free_inode(mnt, new_ino);
        return -1;
    }
    if (v3_dir_add(mnt, dir_ino, &dir_disk, name, new_ino, mode) != 0) {
        (void)v3_free_inode(mnt, new_ino);
        return -1;
    }
    dir->size = dir_disk.size;

    struct inode *child = v3_alloc_vfs_inode(dir->sb, mnt, new_ino, &child_disk);
    if (!child) {
        (void)v3_dir_remove(mnt, dir_ino, &dir_disk, name, NULL);
        (void)v3_free_inode(mnt, new_ino);
        return -1;
    }
    if (v3_tx_sync(mnt, 0) != 0) {
        kfree(child->private_data);
        kfree(child);
        return -1;
    }
    *out_inode = child;
    return 0;
}

static long v3_vfs_read(struct file *file, void *buffer, size_t size) {
    if (!file || !buffer || size == 0u) return 0;
    if (!file->dentry || !file->dentry->inode) return -1;
    struct inode *inode = file->dentry->inode;
    if (inode->mode & VFS_MODE_DIR) return -1;

    struct capyfs_v3_mount *mnt = v3_inode_mnt(inode);
    uint64_t ino = v3_inode_num(inode);
    if (!mnt || ino == 0ULL) return -1;

    struct capy_inode_v3 disk;
    if (v3_read_inode(mnt, ino, &disk) != 0) return -1;
    inode->size = disk.size;

    size_t got = 0u;
    if (v3_inode_read_bytes(mnt, ino, &disk, file->position, buffer, size,
                            &got) != 0) {
        return -1;
    }
    return (long)got;
}

static long v3_vfs_write(struct file *file, const void *buffer, size_t size) {
    if (!file || (!buffer && size > 0u)) return -1;
    if (size == 0u) return 0;
    if (!file->dentry || !file->dentry->inode) return -1;
    struct inode *inode = file->dentry->inode;
    if (inode->mode & VFS_MODE_DIR) return -1;

    struct capyfs_v3_mount *mnt = v3_inode_mnt(inode);
    uint64_t ino = v3_inode_num(inode);
    if (!mnt || ino == 0ULL) return -1;

    struct capy_inode_v3 disk;
    if (v3_read_inode(mnt, ino, &disk) != 0) return -1;

    size_t wr = 0u;
    int rc = v3_inode_write_bytes(mnt, ino, &disk, file->position, buffer, size,
                                  &wr);
    if (wr > 0u) {
        if (v3_write_inode(mnt, ino, &disk) != 0) return -1;
        inode->size = disk.size;
        if (v3_tx_maybe_pace(mnt, ino, &disk) != 0) return -1;
    }
    if (rc == -2 && wr == 0u) return -1;
    if (rc != 0 && wr == 0u) return 0;
    return (long)wr;
}

static int v3_vfs_iterate(struct inode *dir, vfs_iter_cb cb, void *ctx) {
    if (!dir || !cb || (dir->mode & VFS_MODE_DIR) == 0u) return -1;
    struct capyfs_v3_mount *mnt = v3_inode_mnt(dir);
    uint64_t dir_ino = v3_inode_num(dir);
    if (!mnt || dir_ino == 0ULL) return -1;

    struct capy_inode_v3 dir_disk;
    if (v3_read_inode(mnt, dir_ino, &dir_disk) != 0) return -1;
    dir->size = dir_disk.size;
    return v3_dir_iterate(mnt, dir_ino, &dir_disk, cb, ctx);
}

static int v3_vfs_remove(struct inode *dir, const char *name, int is_dir) {
    if (!dir || !name || (dir->mode & VFS_MODE_DIR) == 0u) return -1;
    struct capyfs_v3_mount *mnt = v3_inode_mnt(dir);
    uint64_t dir_ino = v3_inode_num(dir);
    if (!mnt || dir_ino == 0ULL) return -1;

    struct capy_inode_v3 dir_disk;
    if (v3_read_inode(mnt, dir_ino, &dir_disk) != 0) return -1;

    struct capy_dirent_v3 ent;
    if (v3_dir_lookup(mnt, dir_ino, &dir_disk, name, &ent) != 0) return -1;

    struct capy_inode_v3 target;
    if (v3_read_inode(mnt, ent.ino, &target) != 0) return -1;
    int target_is_dir = (target.mode & VFS_MODE_DIR) != 0u;
    if (is_dir) {
        if (!target_is_dir || v3_dir_is_empty(mnt, ent.ino, &target) != 1) {
            return -1;
        }
    } else if (target_is_dir) {
        return -1;
    }

    mnt->allow_reserve = 1;
    int rrc = v3_dir_remove(mnt, dir_ino, &dir_disk, name, NULL);
    if (rrc != 0) {
        mnt->allow_reserve = 0;
        return -1;
    }
    dir->size = dir_disk.size;
    (void)v3_inode_free_all_blocks(mnt, ent.ino, &target);
    if (v3_free_inode(mnt, ent.ino) != 0) {
        mnt->allow_reserve = 0;
        return -1;
    }
    int src_rc = v3_tx_sync(mnt, 0);
    mnt->allow_reserve = 0;
    return src_rc;
}

static int v3_vfs_rename(struct inode *src_dir, const char *src_name,
                         struct inode *dst_dir, const char *dst_name) {
    if (!src_dir || !dst_dir || !src_name || !dst_name) return -1;
    struct capyfs_v3_mount *mnt = v3_inode_mnt(src_dir);
    if (!mnt || mnt != v3_inode_mnt(dst_dir)) return -1;

    uint64_t s_ino = v3_inode_num(src_dir);
    uint64_t d_ino = v3_inode_num(dst_dir);
    struct capy_inode_v3 s_disk, d_disk;
    if (v3_read_inode(mnt, s_ino, &s_disk) != 0) return -1;

    struct capy_dirent_v3 ent;
    if (v3_dir_lookup(mnt, s_ino, &s_disk, src_name, &ent) != 0) return -1;

    if (s_ino == d_ino) {
        if (v3_strlen(src_name) == v3_strlen(dst_name) &&
            v3_memcmp_ct(src_name, dst_name, v3_strlen(src_name)) == 0) {
            return 0;
        }
        if (v3_dir_lookup(mnt, s_ino, &s_disk, dst_name, NULL) == 0) return -1;
        if (v3_dir_add(mnt, s_ino, &s_disk, dst_name, ent.ino, ent.mode) != 0) {
            return -1;
        }
        if (v3_dir_remove(mnt, s_ino, &s_disk, src_name, NULL) != 0) return -1;
        src_dir->size = s_disk.size;
        return v3_tx_sync(mnt, 0);
    }

    if (v3_read_inode(mnt, d_ino, &d_disk) != 0) return -1;
    if (v3_dir_lookup(mnt, d_ino, &d_disk, dst_name, NULL) == 0) return -1;
    if (v3_dir_add(mnt, d_ino, &d_disk, dst_name, ent.ino, ent.mode) != 0) {
        return -1;
    }
    if (v3_dir_remove(mnt, s_ino, &s_disk, src_name, NULL) != 0) {
        (void)v3_dir_remove(mnt, d_ino, &d_disk, dst_name, NULL);
        return -1;
    }
    src_dir->size = s_disk.size;
    dst_dir->size = d_disk.size;
    return v3_tx_sync(mnt, 0);
}

static int v3_vfs_stat(struct inode *inode, struct vfs_stat *out) {
    if (!inode || !out) return -1;
    struct capyfs_v3_mount *mnt = v3_inode_mnt(inode);
    uint64_t ino = v3_inode_num(inode);
    if (mnt && ino != 0ULL) {
        struct capy_inode_v3 disk;
        if (v3_read_inode(mnt, ino, &disk) != 0) return -1;
        inode->size = disk.size;
        inode->uid = disk.uid;
        inode->gid = disk.gid;
        inode->perm = disk.perm;
    }
    out->ino = inode->ino;
    out->size = inode->size;
    out->uid = inode->uid;
    out->gid = inode->gid;
    out->mode = inode->mode;
    out->perm = inode->perm;
    return 0;
}

static int v3_vfs_set_metadata(struct inode *inode,
                               const struct vfs_metadata *meta) {
    if (!inode || !meta) return -1;
    struct capyfs_v3_mount *mnt = v3_inode_mnt(inode);
    uint64_t ino = v3_inode_num(inode);
    if (!mnt || ino == 0ULL) return -1;

    struct capy_inode_v3 disk;
    if (v3_read_inode(mnt, ino, &disk) != 0) return -1;
    disk.uid = meta->uid;
    disk.gid = meta->gid;
    disk.perm = meta->perm;
    disk.ctime_ns = v3_now_ns();
    if (v3_write_inode(mnt, ino, &disk) != 0) return -1;
    inode->uid = disk.uid;
    inode->gid = disk.gid;
    inode->perm = disk.perm;
    return v3_tx_sync(mnt, 0);
}

static int v3_vfs_truncate(struct inode *inode, uint64_t new_size) {
    if (!inode) return -1;
    struct capyfs_v3_mount *mnt = v3_inode_mnt(inode);
    uint64_t ino = v3_inode_num(inode);
    if (!mnt || ino == 0ULL) return -1;

    struct capy_inode_v3 disk;
    if (v3_read_inode(mnt, ino, &disk) != 0) return -1;
    if (new_size < disk.size) mnt->allow_reserve = 1;
    int trc = v3_inode_truncate(mnt, ino, &disk, new_size);
    mnt->allow_reserve = 0;
    if (trc != 0) return -1;
    inode->size = disk.size;
    return v3_tx_sync(mnt, 0);
}

static int v3_vfs_clone_range(struct inode *src, struct inode *dst) {
    if (!src || !dst) return -1;
    struct capyfs_v3_mount *mnt = v3_inode_mnt(src);
    if (!mnt || mnt != v3_inode_mnt(dst)) return -1;

    uint64_t s_ino = v3_inode_num(src);
    uint64_t d_ino = v3_inode_num(dst);
    struct capy_inode_v3 s_disk, d_disk;
    if (v3_read_inode(mnt, s_ino, &s_disk) != 0 ||
        v3_read_inode(mnt, d_ino, &d_disk) != 0) {
        return -1;
    }
    if (v3_inode_clone_fork(mnt, s_ino, &s_disk, d_ino, &d_disk) != 0) {
        mnt->allow_reserve = 1;
        (void)v3_inode_free_all_blocks(mnt, d_ino, &d_disk);
        mnt->allow_reserve = 0;
        return -1;
    }
    if (v3_write_inode(mnt, s_ino, &s_disk) != 0 ||
        v3_write_inode(mnt, d_ino, &d_disk) != 0) {
        return -1;
    }
    dst->size = d_disk.size;
    return v3_tx_sync(mnt, 0);
}

static const struct file_ops g_capyfs_v3_ops = {
    .open = v3_vfs_open,
    .close = v3_vfs_close,
    .lookup = v3_vfs_lookup,
    .create = v3_vfs_create,
    .read = v3_vfs_read,
    .write = v3_vfs_write,
    .iterate = v3_vfs_iterate,
    .remove = v3_vfs_remove,
    .rename = v3_vfs_rename,
    .stat = v3_vfs_stat,
    .set_metadata = v3_vfs_set_metadata,
    .truncate = v3_vfs_truncate,
    .fsync = v3_vfs_fsync,
    .clone_range = v3_vfs_clone_range,
};

const struct file_ops *capyfs_v3_file_ops(void) { return &g_capyfs_v3_ops; }

int mount_capyfs_v3(struct block_device *dev, struct super_block *sb) {
    if (!dev || !sb || dev->block_size != CAPYFS_V3_BLOCK_SIZE) return -10;

    struct capy_super_v3 disk_sb;
    if (capyfs_v3_probe_super(dev, &disk_sb) != 0) return -13;

    struct capyfs_v3_mount *mnt =
        (struct capyfs_v3_mount *)kalloc(sizeof(*mnt));
    if (!mnt) return -14;
    v3_memzero(mnt, sizeof(*mnt));
    v3_extent_cache_invalidate_mount(mnt);
    mnt->dev = dev;
    mnt->super = disk_sb;

    v3_derive_keys(mnt->super.volume_uuid, mnt->k_meta, mnt->k_data,
                   mnt->k_dir, &mnt->auth_keyed);
    if ((mnt->super.flags & CAPYFS_V3_SUPER_FLAG_AUTH_MAC) && !mnt->auth_keyed) {
        v3_memzero(mnt, sizeof(*mnt));
        kfree(mnt);
        return -13;
    }
    if (!(mnt->super.flags & CAPYFS_V3_SUPER_FLAG_AUTH_MAC) && mnt->auth_keyed) {
        /* Volume was formatted unkeyed: derive unkeyed keys for verification */
        static const uint8_t fallback_seed[] = "capyfs-v3-unkeyed-merkle-domain!";
        uint8_t ctx[32], dir_full[32];
        v3_memcpy(ctx, mnt->super.volume_uuid, 16u);
        v3_memcpy(ctx + 16u, "META-V3-KEY-DER!", 16u);
        crypt_hmac_sha256(fallback_seed, 32u, ctx, sizeof(ctx), mnt->k_meta);
        v3_memcpy(ctx + 16u, "DATA-V3-KEY-DER!", 16u);
        crypt_hmac_sha256(fallback_seed, 32u, ctx, sizeof(ctx), mnt->k_data);
        v3_memcpy(ctx + 16u, "DIRH-V3-KEY-DER!", 16u);
        crypt_hmac_sha256(fallback_seed, 32u, ctx, sizeof(ctx), dir_full);
        v3_memcpy(mnt->k_dir, dir_full, 16u);
        v3_memzero(ctx, sizeof(ctx));
        v3_memzero(dir_full, sizeof(dir_full));
        mnt->auth_keyed = 0;
    }

    if (v3_intent_open_or_format(mnt, 0) != 0) {
        v3_memzero(mnt, sizeof(*mnt));
        kfree(mnt);
        return -18;
    }
    /* Re-probe superblock in case intent replay updated a superblock slot */
    if (capyfs_journal_last_recovery_cause() == CAPYFS_JOURNAL_RECOVERY_WAL_REPLAY) {
        if (capyfs_v3_probe_super(dev, &mnt->super) != 0) {
            if (mnt->intent_jrnl.buffer) kfree(mnt->intent_jrnl.buffer);
            v3_memzero(mnt, sizeof(*mnt));
            kfree(mnt);
            return -18;
        }
        uint8_t sb_blk[CAPYFS_V3_BLOCK_SIZE];
        uint32_t tail_slot = (uint32_t)(mnt->super.block_count - 1ULL);
        v3_memzero(sb_blk, sizeof(sb_blk));
        v3_memcpy(sb_blk, &mnt->super, sizeof(mnt->super));
        (void)block_device_write(dev, tail_slot, sb_blk);
        if (block_device_supports_flush(dev)) (void)block_device_flush(dev);
    }

    /* Verify Merkle root_tree_mac over all Allocation Group headers */
    uint8_t saved_root_mac[16];
    v3_memcpy(saved_root_mac, mnt->super.root_tree_mac, 16u);
    if (v3_refresh_root_tree_mac(mnt) != 0 ||
        v3_memcmp_ct(saved_root_mac, mnt->super.root_tree_mac, 16u) != 0) {
        if (mnt->intent_jrnl.buffer) kfree(mnt->intent_jrnl.buffer);
        if (mnt->ag_macs) kfree(mnt->ag_macs);
        v3_memzero(mnt, sizeof(*mnt));
        kfree(mnt);
        return -19;
    }

    struct capy_inode_v3 root_disk;
    if (v3_read_inode(mnt, CAPYFS_V3_ROOT_INO, &root_disk) != 0 ||
        (root_disk.mode & VFS_MODE_DIR) == 0u) {
        if (mnt->intent_jrnl.buffer) kfree(mnt->intent_jrnl.buffer);
        if (mnt->ag_macs) kfree(mnt->ag_macs);
        v3_memzero(mnt, sizeof(*mnt));
        kfree(mnt);
        return -15;
    }

    struct inode *root_inode =
        v3_alloc_vfs_inode(sb, mnt, CAPYFS_V3_ROOT_INO, &root_disk);
    struct dentry *root_dentry =
        root_inode ? (struct dentry *)kalloc(sizeof(*root_dentry)) : NULL;
    if (!root_inode || !root_dentry) {
        if (root_inode) {
            kfree(root_inode->private_data);
            kfree(root_inode);
        }
        if (mnt->intent_jrnl.buffer) kfree(mnt->intent_jrnl.buffer);
        if (mnt->ag_macs) kfree(mnt->ag_macs);
        v3_memzero(mnt, sizeof(*mnt));
        kfree(mnt);
        return -16;
    }

    v3_memzero(root_dentry, sizeof(*root_dentry));
    root_dentry->inode = root_inode;
    root_dentry->refcount = 1u;
    v3_strcpy_bounded(root_dentry->name, VFS_NAME_MAX, "/");

    sb->bdev = dev;
    sb->fs_private = mnt;
    sb->root = root_dentry;
    return 0;
}

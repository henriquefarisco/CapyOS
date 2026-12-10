#include "internal/capyfs_runtime_internal.h"

int capyfs_read_inode_disk(struct capyfs_mount *mnt, uint32_t ino,
                           struct capy_inode_disk *out) {
  if (!mnt || !out || ino >= mnt->super.inode_count) return -1;
  uint32_t per_block = CAPYFS_BLOCK_SIZE / sizeof(struct capy_inode_disk);
  uint32_t block_off = ino / per_block;
  uint32_t index = ino % per_block;
  uint32_t block_no = mnt->super.inode_start + block_off;
  struct buffer_head *bh = buffer_get(mnt->dev, block_no);
  if (!bh) return -1;
  struct capy_inode_disk *base = (struct capy_inode_disk *)bh->data;
  *out = base[index];
  buffer_release(bh);
  return 0;
}

int capyfs_write_inode_disk(struct capyfs_mount *mnt, uint32_t ino,
                            const struct capy_inode_disk *src) {
  if (!mnt || !src || ino >= mnt->super.inode_count) return -1;
  uint32_t per_block = CAPYFS_BLOCK_SIZE / sizeof(struct capy_inode_disk);
  uint32_t block_off = ino / per_block;
  uint32_t index = ino % per_block;
  uint32_t block_no = mnt->super.inode_start + block_off;
  struct buffer_head *bh = buffer_get(mnt->dev, block_no);
  if (!bh) return -1;
  struct capy_inode_disk *base = (struct capy_inode_disk *)bh->data;
  base[index] = *src;
  buffer_mark_dirty(bh);
  buffer_release(bh);
  int rc = buffer_cache_sync(mnt->dev);
  return capyfs_disk_is_bulk(src) ? rc : 0;
}

struct inode *capyfs_create_vfs_inode(struct super_block *sb,
                                      struct capyfs_mount *mnt, uint32_t ino,
                                      const struct capy_inode_disk *disk) {
  struct inode *inode = (struct inode *)kalloc(sizeof(struct inode));
  if (!inode) return NULL;
  struct capyfs_inode *priv = (struct capyfs_inode *)kalloc(sizeof(struct capyfs_inode));
  if (!priv) { kfree(inode); return NULL; }
  priv->mount = mnt;
  priv->ino = ino;
  inode->sb = sb;
  inode->ino = ino;
  inode->mode = disk->mode;
  inode->size = disk->size;
  inode->uid = disk->uid;
  inode->gid = disk->gid;
  inode->perm = disk->perm;
  inode->ops = capyfs_file_ops();
  inode->private_data = priv;
  return inode;
}

int capyfs_alloc_inode(struct capyfs_mount *mnt, uint32_t *out_ino) {
  uint32_t bits_per_block = CAPYFS_BLOCK_SIZE * 8;
  for (uint32_t ino = 0; ino < mnt->super.inode_count; ++ino) {
    uint32_t block = mnt->super.imap_start + ino / bits_per_block;
    uint32_t rel = ino % bits_per_block;
    uint32_t byte = rel / 8;
    uint32_t bit = rel % 8;
    struct buffer_head *bh = buffer_get(mnt->dev, block);
    if (!bh) return -1;
    uint8_t value = bh->data[byte];
    if (!(value & (1u << bit))) {
      bh->data[byte] = value | (1u << bit);
      buffer_mark_dirty(bh);
      buffer_release(bh);
      *out_ino = ino;
      return 0;
    }
    buffer_release(bh);
  }
  return -1;
}

void capyfs_free_inode_bit(struct capyfs_mount *mnt, uint32_t ino) {
  uint32_t bits_per_block = CAPYFS_BLOCK_SIZE * 8;
  if (ino >= mnt->super.inode_count) return;
  uint32_t block = mnt->super.imap_start + ino / bits_per_block;
  uint32_t rel = ino % bits_per_block;
  uint32_t byte = rel / 8;
  uint32_t bit = rel % 8;
  struct buffer_head *bh = buffer_get(mnt->dev, block);
  if (!bh) return;
  bh->data[byte] &= (uint8_t)~(1u << bit);
  buffer_mark_dirty(bh);
  buffer_release(bh);
}

void capyfs_free_block(struct capyfs_mount *mnt, uint32_t block) {
  uint32_t bits_per_block = CAPYFS_BLOCK_SIZE * 8;
  if (!mnt || block < mnt->super.data_start || block >= mnt->super.block_count) return;
  uint32_t map_block = mnt->super.bmap_start + block / bits_per_block;
  uint32_t rel = block % bits_per_block;
  uint32_t byte = rel / 8;
  uint32_t bit = rel % 8;
  struct buffer_head *bh = buffer_get(mnt->dev, map_block);
  if (!bh) return;
  bh->data[byte] &= (uint8_t)~(1u << bit);
  buffer_mark_dirty(bh);
  buffer_release(bh);
}

static uint32_t g_next_fit_hint = 0;

static int capyfs_try_alloc_range(struct capyfs_mount *mnt, uint32_t start,
                                  uint32_t end, int ordered, int skip_zero,
                                  uint32_t *out_block) {
  uint32_t bits_per_block = CAPYFS_BLOCK_SIZE * 8;
  for (uint32_t blk = start; blk < end; ++blk) {
    uint32_t block = mnt->super.bmap_start + blk / bits_per_block;
    uint32_t rel = blk % bits_per_block;
    uint32_t byte = rel / 8;
    uint32_t bit = rel % 8;
    struct buffer_head *bh = buffer_get(mnt->dev, block);
    if (!bh) return -2;
    uint8_t value = bh->data[byte];
    if (!(value & (1u << bit))) {
      bh->data[byte] = value | (1u << bit);
      buffer_mark_dirty(bh);
      /* A bulk index must never refer to a block whose allocation failed. */
      if (ordered && !skip_zero && buffer_write_back(bh) != 0) {
        bh->data[byte] = value;
        buffer_mark_dirty(bh);
        buffer_release(bh);
        return -2;
      }
      buffer_release(bh);
      if (!skip_zero) {
        struct buffer_head *data_bh = buffer_get(mnt->dev, blk);
        if (!data_bh) {
          capyfs_free_block(mnt, blk);
          return -2;
        }
        zero_block(data_bh);
        if (ordered && buffer_write_back(data_bh) != 0) {
          buffer_release(data_bh);
          capyfs_free_block(mnt, blk);
          return -2;
        }
        buffer_release(data_bh);
      }
      *out_block = blk;
      g_next_fit_hint = blk + 1;
      return 0;
    }
    buffer_release(bh);
  }
  return -1;
}

static int allocate_block(struct capyfs_mount *mnt, int ordered, int skip_zero,
                          uint32_t *out_block) {
  uint32_t ds = mnt->super.data_start;
  uint32_t bc = mnt->super.block_count;
  uint32_t hint = g_next_fit_hint;
  if (hint < ds || hint >= bc) hint = ds;
  const int rc =
      capyfs_try_alloc_range(mnt, hint, bc, ordered, skip_zero, out_block);
  if (rc == 0) return 0;
  if (rc == -1 && hint > ds)
    return capyfs_try_alloc_range(mnt, ds, hint, ordered, skip_zero, out_block) == 0
               ? 0
               : -1;
  return -1;
}

static int data_block_valid(const struct capyfs_mount *mnt, uint32_t block) {
  return block >= mnt->super.data_start && block < mnt->super.block_count;
}

static void free_index(struct capyfs_mount *mnt, uint32_t block, unsigned depth) {
  if (!data_block_valid(mnt, block))
    return;
  struct buffer_head *bh = buffer_get(mnt->dev, block);
  if (!bh)
    return;
  const uint32_t *entries = (const uint32_t *)bh->data;
  for (size_t i = 0; i < CAPYFS_INDIRECT_ENTRIES; ++i) {
    if (depth)
      free_index(mnt, entries[i], depth - 1);
    else
      capyfs_free_block(mnt, entries[i]);
  }
  buffer_release(bh);
  capyfs_free_block(mnt, block);
}

void capyfs_free_data_blocks(struct capyfs_mount *mnt,
                             struct capy_inode_disk *inode_disk) {
  if (!mnt || !inode_disk) return;
  for (size_t i = 0; i < 12; ++i) {
    uint32_t blk = inode_disk->direct[i];
    if (blk) { capyfs_free_block(mnt, blk); inode_disk->direct[i] = 0; }
  }
  if (data_block_valid(mnt, inode_disk->indirect)) {
    struct buffer_head *bh = buffer_get(mnt->dev, inode_disk->indirect);
    if (bh) {
      uint32_t *entries = (uint32_t *)bh->data;
      const int bulk = capyfs_disk_is_bulk(inode_disk);
      const size_t count = CAPYFS_INDIRECT_ENTRIES - (size_t)bulk;
      for (size_t i = 0; i < count; ++i) {
        if (entries[i]) { capyfs_free_block(mnt, entries[i]); entries[i] = 0; }
      }
      if (bulk)
        free_index(mnt, entries[count], 1);
      buffer_mark_dirty(bh);
      buffer_release(bh);
    }
    capyfs_free_block(mnt, inode_disk->indirect);
    inode_disk->indirect = 0;
  }
  inode_disk->size = 0;
}

static void index_clear_entry(struct capyfs_mount *mnt, uint32_t parent,
                              size_t index, int ordered) {
  if (!data_block_valid(mnt, parent) || index >= CAPYFS_INDIRECT_ENTRIES)
    return;
  struct buffer_head *bh = buffer_get(mnt->dev, parent);
  if (!bh) return;
  uint32_t *entries = (uint32_t *)bh->data;
  entries[index] = 0;
  buffer_mark_dirty(bh);
  if (ordered) (void)buffer_write_back(bh);
  buffer_release(bh);
}

static int index_entry(struct capyfs_mount *mnt, uint32_t parent, size_t index,
                       int allocate, int ordered, int skip_zero,
                       uint32_t *out_block, int *created_out) {
  if (created_out) *created_out = 0;
  if (!parent) { *out_block = 0; return 0; }
  if (!data_block_valid(mnt, parent) || index >= CAPYFS_INDIRECT_ENTRIES)
    return -1;
  struct buffer_head *bh = buffer_get(mnt->dev, parent);
  if (!bh) return -1;
  uint32_t *entries = (uint32_t *)bh->data;
  uint32_t block = entries[index];
  int rc = 0;
  if (block == 0 && allocate) {
    rc = allocate_block(mnt, ordered, skip_zero, &block);
    if (rc == 0) {
      entries[index] = block;
      buffer_mark_dirty(bh);
      if (ordered && !skip_zero && buffer_write_back(bh) != 0) {
        entries[index] = 0;
        buffer_mark_dirty(bh);
        /* The failed write may have reached disk. Keep this block reserved. */
        rc = -1;
      } else if (created_out) {
        *created_out = 1;
      }
    }
  } else if (block && !data_block_valid(mnt, block)) {
    rc = -1;
  }
  buffer_release(bh);
  if (rc != 0)
    return -1;
  *out_block = block;
  return 0;
}

int capyfs_get_data_block_ex(struct capyfs_mount *mnt,
                             struct capy_inode_disk *inode_disk,
                             uint32_t logical_block, int allocate,
                             int skip_zero, uint32_t *out_block,
                             int *inode_dirty) {
  const int bulk = capyfs_disk_is_bulk(inode_disk);
  int alloc_indirect = 0;
  int alloc_root = 0;
  int alloc_leaf = 0;
  if (logical_block < 12) {
    uint32_t block = inode_disk->direct[logical_block];
    if (block == 0 && allocate) {
      if (allocate_block(mnt, bulk, skip_zero, &block) != 0) return -1;
      inode_disk->direct[logical_block] = block;
      if (inode_dirty) *inode_dirty = 1;
    }
    if (block && !data_block_valid(mnt, block)) return -1;
    *out_block = block;
    return 0;
  }
  const size_t indirect_index = logical_block - 12;
  const size_t single = CAPYFS_INDIRECT_ENTRIES - (size_t)bulk;
  const size_t extra = bulk ? CAPYFS_INDIRECT_ENTRIES * CAPYFS_INDIRECT_ENTRIES : 0;
  if (indirect_index >= single + extra) return -1;
  uint32_t indirect_block = inode_disk->indirect;
  if (indirect_block == 0) {
    if (!allocate) { *out_block = 0; return 0; }
    if (allocate_block(mnt, bulk, 0, &indirect_block) != 0) return -1;
    alloc_indirect = 1;
  }
  if (indirect_index < single) {
    if (index_entry(mnt, indirect_block, indirect_index, allocate, bulk,
                    skip_zero, out_block, NULL) != 0) {
      if (alloc_indirect) capyfs_free_block(mnt, indirect_block);
      return -1;
    }
    if (alloc_indirect) {
      inode_disk->indirect = indirect_block;
      if (inode_dirty) *inode_dirty = 1;
    }
    return 0;
  }

  /* Only marked files reserve the final single-indirect slot as a root
   * for two levels of 32-bit block pointers. Legacy files use every slot. */
  const size_t index = indirect_index - single;
  const size_t root_slot = index / CAPYFS_INDIRECT_ENTRIES;
  uint32_t root = 0, leaf = 0;
  if (index_entry(mnt, indirect_block, single, allocate, 1, 0, &root,
                  &alloc_root) != 0) {
    if (alloc_indirect) capyfs_free_block(mnt, indirect_block);
    return -1;
  }
  if (index_entry(mnt, root, root_slot, allocate, 1, 0, &leaf,
                  &alloc_leaf) != 0) {
    if (alloc_root) {
      index_clear_entry(mnt, indirect_block, single, 1);
      capyfs_free_block(mnt, root);
    }
    if (alloc_indirect) capyfs_free_block(mnt, indirect_block);
    return -1;
  }
  if (index_entry(mnt, leaf, index % CAPYFS_INDIRECT_ENTRIES, allocate, 1,
                  skip_zero, out_block, NULL) != 0) {
    if (alloc_leaf) {
      index_clear_entry(mnt, root, root_slot, 1);
      capyfs_free_block(mnt, leaf);
    }
    if (alloc_root) {
      index_clear_entry(mnt, indirect_block, single, 1);
      capyfs_free_block(mnt, root);
    }
    if (alloc_indirect) capyfs_free_block(mnt, indirect_block);
    return -1;
  }
  if (alloc_indirect) {
    inode_disk->indirect = indirect_block;
    if (inode_dirty) *inode_dirty = 1;
  }
  return 0;
}

int capyfs_get_data_block(struct capyfs_mount *mnt,
                          struct capy_inode_disk *inode_disk,
                          uint32_t logical_block, int allocate,
                          uint32_t *out_block, int *inode_dirty) {
  return capyfs_get_data_block_ex(mnt, inode_disk, logical_block, allocate, 0,
                                  out_block, inode_dirty);
}

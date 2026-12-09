#include "internal/capyfs_runtime_internal.h"
#include "fs/capyfs_v3.h"
#ifndef UNIT_TEST
#include "kernel/scheduler.h"
#include "kernel/task.h"
#endif

int capyfs_open(struct inode *inode, struct file *file) {
  (void)inode;
  (void)file;
  return 0;
}

int capyfs_close(struct file *file) {
  (void)file;
  return 0;
}

static struct inode *bulk_candidate(const struct file *file) {
  if (!file || !file->dentry || !file->dentry->inode)
    return NULL;
  struct inode *inode = file->dentry->inode;
  return (inode->ops == capyfs_file_ops() || capyfs_v3_is_v3_inode(inode)) &&
                 inode->mode == VFS_MODE_FILE && inode->uid == 0 &&
                 (inode->perm & 0077u) == 0
             ? inode
             : NULL;
}

int capyfs_bulk_free_blocks(const struct file *file, uint64_t *available) {
  struct inode *inode = bulk_candidate(file);
  if (!inode || !available) return -1;
  if (capyfs_v3_is_v3_inode(inode)) return capyfs_v3_free_blocks(inode, available);
  const struct capyfs_mount *mnt = inode_mount(inode);
  if (!mnt) return -1;
  const uint32_t bits = CAPYFS_BLOCK_SIZE * 8u;
  uint64_t free = 0;
  for (uint64_t block = mnt->super.data_start; block < mnt->super.block_count;) {
    struct buffer_head *bh = buffer_get(mnt->dev, mnt->super.bmap_start + block / bits);
    if (!bh) return -1;
    uint64_t end = (block / bits + 1u) * bits;
    if (end > mnt->super.block_count) end = mnt->super.block_count;
    for (; block < end; ++block) {
      uint32_t bit = block % bits;
      if (!(bh->data[bit / 8u] & (1u << (bit % 8u)))) ++free;
    }
    buffer_release(bh);
  }
  *available = free;
  return 0;
}

int capyfs_is_bulk_file(const struct file *file) {
  struct inode *inode = bulk_candidate(file);
  if (!inode) return 0;
  if (capyfs_v3_is_v3_inode(inode)) return 1;
  struct capy_inode_disk disk;
  return capyfs_read_inode_disk(inode_mount(inode), inode->ino, &disk) == 0 &&
         capyfs_disk_is_bulk(&disk);
}

int capyfs_enable_bulk_file(struct file *file) {
  struct inode *inode = bulk_candidate(file);
  if (!inode || !(file->flags & VFS_OPEN_WRITE))
    return -1;
  if (capyfs_v3_is_v3_inode(inode))
    return 0;
  struct capyfs_mount *mnt = inode_mount(inode);
  struct capy_inode_disk disk;
  if (capyfs_read_inode_disk(mnt, inode->ino, &disk) != 0)
    return -1;
  if (capyfs_disk_is_bulk(&disk))
    return 0;
  if (disk.size || disk.indirect || disk.reserved)
    return -1;
  for (size_t i = 0; i < sizeof(disk.direct) / sizeof(disk.direct[0]); ++i) {
    if (disk.direct[i])
      return -1;
  }
  disk.reserved = CAPYFS_INODE_BULK;
  return capyfs_write_inode_disk(mnt, inode->ino, &disk);
}

#define CAPYFS_IO_RUN_MAX_BLOCKS 16u

long capyfs_read(struct file *file, void *buffer, size_t size) {
  if (!file || !buffer || size == 0) return 0;
  if (!file->dentry || !file->dentry->inode) return -1;
  struct inode *inode = file->dentry->inode;
  if ((inode->mode & VFS_MODE_DIR) != 0) return -1;
  struct capyfs_mount *mnt = inode_mount(inode);
  if (!mnt) return -1;

  struct capy_inode_disk disk;
  if (capyfs_read_inode_disk(mnt, inode->ino, &disk) != 0) return -1;
  inode->size = disk.size;

  if (file->position >= (uint64_t)disk.size) return 0;
  uint32_t pos = (uint32_t)file->position;

  size_t remaining = size;
  if (remaining > disk.size - pos) remaining = disk.size - pos;

  uint8_t *dst = (uint8_t *)buffer;
  size_t copied = 0;
  while (copied < remaining) {
    uint32_t absolute = pos + (uint32_t)copied;
    uint32_t block_index = absolute / CAPYFS_BLOCK_SIZE;
    uint32_t block_offset = absolute % CAPYFS_BLOCK_SIZE;
    size_t left = remaining - copied;

    if (block_offset == 0 && left >= CAPYFS_BLOCK_SIZE) {
      uint32_t first_phys = 0;
      int dummy_dirty = 0;
      if (capyfs_get_data_block(mnt, &disk, block_index, 0, &first_phys,
                                &dummy_dirty) != 0) {
        break;
      }
      if (first_phys != 0) {
        uint32_t max_blocks = (uint32_t)(left / CAPYFS_BLOCK_SIZE);
        if (max_blocks > CAPYFS_IO_RUN_MAX_BLOCKS)
          max_blocks = CAPYFS_IO_RUN_MAX_BLOCKS;
        uint32_t run_len = 1u;
        while (run_len < max_blocks) {
          uint32_t next_phys = 0;
          if (capyfs_get_data_block(mnt, &disk, block_index + run_len, 0,
                                    &next_phys, &dummy_dirty) != 0 ||
              next_phys != first_phys + run_len) {
            break;
          }
          run_len++;
        }
        if (buffer_cache_sync_range(mnt->dev, first_phys, run_len) != 0 ||
            block_device_read_run(mnt->dev, first_phys, run_len,
                                  dst + copied) != 0) {
          break;
        }
        copied += (size_t)run_len * CAPYFS_BLOCK_SIZE;
        continue;
      }
    }

    size_t chunk = CAPYFS_BLOCK_SIZE - block_offset;
    if (chunk > left) chunk = left;

    uint32_t block_no;
    int inode_dirty = 0;
    if (capyfs_get_data_block(mnt, &disk, block_index, 0, &block_no, &inode_dirty) != 0)
      break;

    if (block_no == 0) {
      for (size_t i = 0; i < chunk; ++i) dst[copied + i] = 0;
    } else {
      struct buffer_head *bh = buffer_get(mnt->dev, block_no);
      if (!bh) break;
      for (size_t i = 0; i < chunk; ++i) dst[copied + i] = bh->data[block_offset + i];
      buffer_release(bh);
    }
    copied += chunk;
  }
  return (long)copied;
}

long capyfs_write(struct file *file, const void *buffer, size_t size) {
  if (!file || (!buffer && size > 0)) return -1;
  if (size == 0) return 0;
  if (!file->dentry || !file->dentry->inode) return -1;
  struct inode *inode = file->dentry->inode;
  if ((inode->mode & VFS_MODE_DIR) != 0) return -1;
  struct capyfs_mount *mnt = inode_mount(inode);
  if (!mnt) return -1;

  struct capy_inode_disk disk;
  if (capyfs_read_inode_disk(mnt, inode->ino, &disk) != 0) return -1;

  const uint8_t *src = (const uint8_t *)buffer;
  if (file->position >= (uint64_t)UINT32_MAX) return -1;
  uint32_t pos = (uint32_t)file->position;
  size_t written = 0;
  int inode_dirty = 0;
  int meta_dirty = 0;
  uint32_t new_size = disk.size;
  const int bulk = capyfs_disk_is_bulk(&disk);
  if (size > UINT32_MAX - pos)
    return -1;

  while (written < size) {
    uint32_t absolute = pos + (uint32_t)written;
    uint32_t block_index = absolute / CAPYFS_BLOCK_SIZE;
    uint32_t block_offset = absolute % CAPYFS_BLOCK_SIZE;
    size_t left = size - written;

    if (block_offset == 0 && left >= CAPYFS_BLOCK_SIZE) {
      uint32_t first_phys = 0;
      if (capyfs_get_data_block_ex(mnt, &disk, block_index, 1, 1, &first_phys,
                                   &inode_dirty) != 0 ||
          first_phys == 0) {
        break;
      }
      meta_dirty = 1;
      uint32_t max_blocks = (uint32_t)(left / CAPYFS_BLOCK_SIZE);
      if (max_blocks > CAPYFS_IO_RUN_MAX_BLOCKS)
        max_blocks = CAPYFS_IO_RUN_MAX_BLOCKS;
      uint32_t run_len = 1u;
      uint32_t tail_phys = 0;
      while (run_len < max_blocks) {
        uint32_t next_phys = 0;
        if (capyfs_get_data_block_ex(mnt, &disk, block_index + run_len, 1, 1,
                                     &next_phys, &inode_dirty) != 0 ||
            next_phys == 0) {
          break;
        }
        if (next_phys != first_phys + run_len) {
          tail_phys = next_phys;
          break;
        }
        run_len++;
      }
      buffer_cache_invalidate_range(mnt->dev, first_phys, run_len);
      if (block_device_write_run(mnt->dev, first_phys, run_len,
                                 src + written) != 0) {
        break;
      }
      written += (size_t)run_len * CAPYFS_BLOCK_SIZE;
      if (tail_phys != 0) {
        buffer_cache_invalidate_range(mnt->dev, tail_phys, 1u);
        if (block_device_write(mnt->dev, tail_phys, src + written) != 0) {
          break;
        }
        written += CAPYFS_BLOCK_SIZE;
      }
#ifndef UNIT_TEST
      if (written < size && scheduler_running() && task_current() &&
          !scheduler_preempt_disabled()) {
        task_yield();
      }
#endif
      continue;
    }

    size_t chunk = CAPYFS_BLOCK_SIZE - block_offset;
    if (chunk > left) chunk = left;

    uint32_t block_no;
    if (capyfs_get_data_block(mnt, &disk, block_index, 1, &block_no, &inode_dirty) != 0 ||
        block_no == 0) {
      break;
    }
    struct buffer_head *bh = buffer_get(mnt->dev, block_no);
    if (!bh) break;
    for (size_t i = 0; i < chunk; ++i) bh->data[block_offset + i] = src[written + i];
    buffer_mark_dirty(bh);
    if (bulk && buffer_write_back(bh) != 0) {
      buffer_release(bh);
      break;
    }
    buffer_release(bh);
    written += chunk;
  }

  uint32_t final_size = pos + (uint32_t)written;
  if (final_size > new_size) new_size = final_size;
  if (new_size != disk.size) { disk.size = new_size; inode_dirty = 1; }
  if (inode_dirty) {
    if (capyfs_write_inode_disk(mnt, inode->ino, &disk) != 0) return bulk ? -1 : (long)written;
  } else if (bulk && meta_dirty) {
    if (buffer_cache_sync(mnt->dev) != 0) return -1;
  }
  inode->size = disk.size;
  return (long)written;
}

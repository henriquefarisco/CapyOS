#include "fs/fsck.h"
#include "fs/capyfs_v3.h"
#include "fs/fsck_geometry.h"
#include "memory/kmem.h"
#include <stddef.h>

static void fsck_memset(void *dst, int val, size_t len) {
  uint8_t *d = (uint8_t *)dst;
  for (size_t i = 0; i < len; i++) d[i] = (uint8_t)val;
}

static void fsck_add_error(struct fsck_result *r, enum fsck_error_type type,
                            uint32_t inode, uint32_t block, uint32_t detail) {
  if (r->error_count >= FSCK_MAX_ERRORS) return;
  struct fsck_error *e = &r->errors[r->error_count++];
  e->type = type;
  e->inode = inode;
  e->block = block;
  e->detail = detail;
}

static int fsck_read_block(struct block_device *dev, uint32_t block, void *buf) {
  if (!dev) return -1;
  return block_device_read(dev, block, buf);
}

static int fsck_write_block(struct block_device *dev, uint32_t block,
                             const void *buf) {
  if (!dev) return -1;
  return block_device_write(dev, block, buf);
}

struct fsck_refs {
  struct block_device *dev;
  struct fsck_result *result;
  uint8_t *seen;
  uint8_t *tables;
  uint32_t data_start;
  uint32_t block_count;
  uint32_t ino;
};

static int fsck_mark_ref(struct fsck_refs *refs, uint32_t block) {
  if (!block) return 0;
  struct fsck_result *r = refs->result;
  if (block < refs->data_start || block >= refs->block_count) {
    fsck_add_error(r, FSCK_ERR_BAD_INODE_LINK, refs->ino, block, 0);
    r->clean = 0;
    return -1;
  }
  const uint8_t bit = (uint8_t)(1u << (block % 8));
  if (refs->seen[block / 8] & bit) {
    fsck_add_error(r, FSCK_ERR_CROSS_LINKED, refs->ino, block, 0);
    r->cross_linked++;
    r->clean = 0;
    return -1;
  }
  refs->seen[block / 8] |= bit;
  r->blocks_used++;
  return 0;
}

static int fsck_scan_index(struct fsck_refs *refs, uint32_t block, unsigned level,
                           unsigned slot, int bulk_primary) {
  if (!block) return 0;
  if (fsck_mark_ref(refs, block) != 0) return -1;
  uint32_t *table = (uint32_t *)(refs->tables + slot * CAPYFS_BLOCK_SIZE);
  if (fsck_read_block(refs->dev, block, table) != 0) {
    fsck_add_error(refs->result, FSCK_ERR_BAD_INODE_LINK, refs->ino, block, 0);
    refs->result->clean = 0;
    return -1;
  }
  int rc = 0;
  for (size_t i = 0; i < CAPYFS_INDIRECT_ENTRIES; ++i) {
    int child;
    if (bulk_primary && i == CAPYFS_INDIRECT_ENTRIES - 1)
      child = fsck_scan_index(refs, table[i], 2, slot + 1, 0);
    else if (level > 1)
      child = fsck_scan_index(refs, table[i], level - 1, slot + 1, 0);
    else
      child = fsck_mark_ref(refs, table[i]);
    if (child != 0) rc = -1;
  }
  return rc;
}

static int fsck_scan_inode_refs(struct fsck_refs *refs, const struct capy_inode_disk *inode) {
  int rc = 0;
  for (size_t d = 0; d < sizeof(inode->direct) / sizeof(inode->direct[0]); ++d) {
    if (fsck_mark_ref(refs, inode->direct[d]) != 0)
      rc = -1;
  }
  const int bulk = inode->mode == VFS_MODE_FILE && inode->reserved == CAPYFS_INODE_BULK;
  return fsck_scan_index(refs, inode->indirect, 1, 0, bulk) == 0 ? rc : -1;
}

int fsck_check(struct block_device *dev, struct fsck_result *result) {
  if (!dev || !result) return -1;
  fsck_memset(result, 0, sizeof(*result));
  result->clean = 1;

  uint8_t *buf = (uint8_t *)kmalloc(dev->block_size);
  if (!buf) return -1;

  /* Read and validate superblock */
  if (fsck_read_block(dev, 0, buf) != 0) {
    fsck_add_error(result, FSCK_ERR_BAD_SUPERBLOCK, 0, 0, 0);
    result->clean = 0;
    kfree(buf);
    return -1;
  }

  struct capy_super *sb = (struct capy_super *)buf;
  if (sb->magic == CAPYFS_V3_MAGIC ||
      (sb->magic != CAPYFS_MAGIC && capyfs_v3_probe_super(dev, NULL) == 0)) {
    kfree(buf);
    return fsck_v3_check(dev, result);
  }
  if (sb->magic != CAPYFS_MAGIC) {
    fsck_add_error(result, FSCK_ERR_BAD_MAGIC, 0, 0, sb->magic);
    result->clean = 0;
    kfree(buf);
    return -1;
  }

  if (sb->version != CAPYFS_VERSION) {
    fsck_add_error(result, FSCK_ERR_BAD_VERSION, 0, 0, sb->version);
    result->clean = 0;
  }

  /* Fail closed on implausible / overflow-prone geometry before deriving
   * any bitmap sizes or walking inodes: a hostile superblock could
   * otherwise wrap the uint32 size math below and under-allocate the
   * tracking bitmaps this function then writes into. */
  if (!fsck_super_geometry_valid(sb, dev->block_count, dev->block_size)) {
    fsck_add_error(result, FSCK_ERR_BAD_SUPERBLOCK, 0, 0, 0);
    result->clean = 0;
    kfree(buf);
    return -1;
  }

  uint32_t inode_count = sb->inode_count;
  uint32_t block_count = sb->block_count;
  uint32_t imap_start = sb->imap_start;
  uint32_t bmap_start = sb->bmap_start;
  uint32_t inode_start = sb->inode_start;
  uint32_t data_start = sb->data_start;

  /* Allocate tracking bitmaps */
  uint32_t inode_bytes = (inode_count + 7) / 8;
  uint32_t block_bytes = (block_count + 7) / 8;
  uint8_t *inode_seen = (uint8_t *)kmalloc(inode_bytes);
  uint8_t *block_seen = (uint8_t *)kmalloc(block_bytes);
  uint8_t *tables = (uint8_t *)kmalloc(3 * CAPYFS_BLOCK_SIZE);
  if (!inode_seen || !block_seen || !tables) {
    if (inode_seen) kfree(inode_seen);
    if (block_seen) kfree(block_seen);
    if (tables) kfree(tables);
    kfree(buf);
    return -1;
  }
  fsck_memset(inode_seen, 0, inode_bytes);
  fsck_memset(block_seen, 0, block_bytes);
  struct fsck_refs refs = {dev, result, block_seen, tables, data_start, block_count, 0};

  /* Read inode bitmap from disk */
  uint32_t imap_blocks = (inode_bytes + dev->block_size - 1) / dev->block_size;
  uint8_t *disk_imap = (uint8_t *)kmalloc((size_t)imap_blocks * dev->block_size);
  if (disk_imap) {
    for (uint32_t i = 0; i < imap_blocks; i++)
      fsck_read_block(dev, imap_start + i, disk_imap + i * dev->block_size);
  }

  /* Read block bitmap from disk */
  uint32_t bmap_blocks = (block_bytes + dev->block_size - 1) / dev->block_size;
  uint8_t *disk_bmap = (uint8_t *)kmalloc((size_t)bmap_blocks * dev->block_size);
  if (disk_bmap) {
    for (uint32_t i = 0; i < bmap_blocks; i++)
      fsck_read_block(dev, bmap_start + i, disk_bmap + i * dev->block_size);
  }

  /* Walk all inodes and track referenced blocks */
  uint32_t inodes_per_block = dev->block_size / sizeof(struct capy_inode_disk);
  uint32_t inode_block_count = (inode_count + inodes_per_block - 1) / inodes_per_block;

  for (uint32_t ib = 0; ib < inode_block_count; ib++) {
    if (fsck_read_block(dev, inode_start + ib, buf) != 0) continue;

    for (uint32_t j = 0; j < inodes_per_block; j++) {
      uint32_t ino = ib * inodes_per_block + j;
      if (ino >= inode_count) break;

      struct capy_inode_disk *inode =
        (struct capy_inode_disk *)(buf + j * sizeof(struct capy_inode_disk));

      /* Check if inode is marked allocated in bitmap */
      int bitmap_alloc = 0;
      if (disk_imap && ino / 8 < inode_bytes)
        bitmap_alloc = (disk_imap[ino / 8] >> (ino % 8)) & 1;

      int has_data = (inode->mode != 0 || inode->size != 0 || inode->links != 0);

      if (has_data) {
        inode_seen[ino / 8] |= (uint8_t)(1 << (ino % 8));

        if (!bitmap_alloc) {
          fsck_add_error(result, FSCK_ERR_ORPHAN_INODE, ino, 0, 0);
          result->orphan_inodes++;
          result->clean = 0;
        }

        if (inode->mode & 0x2) result->dirs_found++;
        else result->files_found++;
        result->inodes_used++;

        refs.ino = ino;
        (void)fsck_scan_inode_refs(&refs, inode);
      } else if (bitmap_alloc) {
        fsck_add_error(result, FSCK_ERR_DOUBLE_ALLOC_INODE, ino, 0, 0);
        result->clean = 0;
      }
    }
  }

  /* Check for orphan blocks (allocated in bitmap but not referenced) */
  if (disk_bmap) {
    for (uint32_t b = data_start; b < block_count; b++) {
      int bmap_alloc = (disk_bmap[b / 8] >> (b % 8)) & 1;
      int seen = (block_seen[b / 8] >> (b % 8)) & 1;
      if (bmap_alloc && !seen) {
        fsck_add_error(result, FSCK_ERR_ORPHAN_BLOCK, 0, b, 0);
        result->orphan_blocks++;
        result->clean = 0;
      }
    }
  }

  result->inodes_free = inode_count - result->inodes_used;
  result->blocks_free = block_count - result->blocks_used;

  /* Validate root inode */
  if (fsck_read_block(dev, inode_start, buf) == 0) {
    struct capy_inode_disk *root = (struct capy_inode_disk *)buf;
    if (!(root->mode & 0x2)) {
      fsck_add_error(result, FSCK_ERR_BAD_ROOT, 0, 0, root->mode);
      result->clean = 0;
    }
  }

  if (disk_imap) kfree(disk_imap);
  if (disk_bmap) kfree(disk_bmap);
  kfree(inode_seen);
  kfree(block_seen);
  kfree(tables);
  kfree(buf);
  return 0;
}

int fsck_repair(struct block_device *dev, struct fsck_result *result) {
  if (!dev || !result) return -1;

  /* Rebuild bitmaps from actual inode references */
  uint8_t *buf = (uint8_t *)kmalloc(dev->block_size);
  if (!buf) return -1;

  if (fsck_read_block(dev, 0, buf) != 0) { kfree(buf); return -1; }
  const struct capy_super super = *(const struct capy_super *)buf;
  const struct capy_super *sb = &super;
  if (sb->magic == CAPYFS_V3_MAGIC ||
      (sb->magic != CAPYFS_MAGIC && capyfs_v3_probe_super(dev, NULL) == 0)) {
    kfree(buf);
    return fsck_v3_repair(dev, result);
  }

  /* Fail closed before rebuilding bitmaps: refuse to act on a bad
   * magic or implausible/overflow-prone geometry (same protection as
   * fsck_check; the repair path must not trust the superblock either). */
  if (sb->magic != CAPYFS_MAGIC || sb->version != CAPYFS_VERSION ||
      !fsck_super_geometry_valid(sb, dev->block_count, dev->block_size)) {
    kfree(buf);
    return -1;
  }

  uint32_t inode_count = sb->inode_count;
  uint32_t block_count = sb->block_count;
  uint32_t inode_bytes = (inode_count + 7) / 8;
  uint32_t block_bytes = (block_count + 7) / 8;

  uint8_t *new_imap = (uint8_t *)kmalloc(inode_bytes);
  uint8_t *new_bmap = (uint8_t *)kmalloc(block_bytes);
  uint8_t *tables = (uint8_t *)kmalloc(3 * CAPYFS_BLOCK_SIZE);
  int rc = -1;
  if (!new_imap || !new_bmap || !tables) goto done;
  struct fsck_result scan = {.clean = 1};
  struct fsck_refs refs = {dev, &scan, new_bmap, tables, sb->data_start, block_count, 0};
  fsck_memset(new_imap, 0, inode_bytes);
  fsck_memset(new_bmap, 0, block_bytes);

  /* Mark reserved blocks */
  for (uint32_t b = 0; b < sb->data_start && b < block_count; b++)
    new_bmap[b / 8] |= (uint8_t)(1 << (b % 8));

  /* Scan inodes */
  uint32_t inodes_per_block = dev->block_size / sizeof(struct capy_inode_disk);
  uint32_t inode_block_count = (inode_count + inodes_per_block - 1) / inodes_per_block;

  for (uint32_t ib = 0; ib < inode_block_count; ib++) {
    if (fsck_read_block(dev, sb->inode_start + ib, buf) != 0) goto done;
    for (uint32_t j = 0; j < inodes_per_block; j++) {
      uint32_t ino = ib * inodes_per_block + j;
      if (ino >= inode_count) break;
      struct capy_inode_disk *inode =
        (struct capy_inode_disk *)(buf + j * sizeof(struct capy_inode_disk));
      if (inode->mode == 0 && inode->size == 0 && inode->links == 0) continue;

      new_imap[ino / 8] |= (uint8_t)(1 << (ino % 8));
      refs.ino = ino;
      if (fsck_scan_inode_refs(&refs, inode) != 0) goto done;
    }
  }

  /* Write corrected bitmaps */
  uint32_t imap_blocks = (inode_bytes + dev->block_size - 1) / dev->block_size;
  for (uint32_t i = 0; i < imap_blocks; i++) {
    fsck_memset(buf, 0, dev->block_size);
    uint32_t off = i * dev->block_size;
    uint32_t len = inode_bytes - off;
    if (len > dev->block_size) len = dev->block_size;
    for (uint32_t b = 0; b < len; b++) buf[b] = new_imap[off + b];
    if (fsck_write_block(dev, sb->imap_start + i, buf) != 0) goto done;
  }

  uint32_t bmap_blocks = (block_bytes + dev->block_size - 1) / dev->block_size;
  for (uint32_t i = 0; i < bmap_blocks; i++) {
    fsck_memset(buf, 0, dev->block_size);
    uint32_t off = i * dev->block_size;
    uint32_t len = block_bytes - off;
    if (len > dev->block_size) len = dev->block_size;
    for (uint32_t b = 0; b < len; b++) buf[b] = new_bmap[off + b];
    if (fsck_write_block(dev, sb->bmap_start + i, buf) != 0) goto done;
  }

  result->repaired = 1;
  rc = 0;
done:
  kfree(new_imap);
  kfree(new_bmap);
  kfree(tables);
  kfree(buf);
  return rc;
}

static void fsck_itoa(uint32_t v, char *buf) {
  int p = 0;
  if (v == 0) { buf[0] = '0'; buf[1] = 0; return; }
  char tmp[12]; int tp = 0;
  while (v > 0) { tmp[tp++] = '0' + (v % 10); v /= 10; }
  for (int i = tp - 1; i >= 0; i--) buf[p++] = tmp[i];
  buf[p] = 0;
}

void fsck_print_result(const struct fsck_result *result,
                        void (*print)(const char *)) {
  if (!result || !print) return;
  char num[16];

  print("=== fsck.CAPYFS result ===\n");
  print("Status: "); print(result->clean ? "CLEAN\n" : "ERRORS FOUND\n");

  print("Inodes: used="); fsck_itoa(result->inodes_used, num); print(num);
  print(" free="); fsck_itoa(result->inodes_free, num); print(num); print("\n");

  print("Blocks: used="); fsck_itoa(result->blocks_used, num); print(num);
  print(" free="); fsck_itoa(result->blocks_free, num); print(num); print("\n");

  print("Dirs: "); fsck_itoa(result->dirs_found, num); print(num);
  print(" Files: "); fsck_itoa(result->files_found, num); print(num); print("\n");

  if (result->error_count > 0) {
    print("Errors: "); fsck_itoa(result->error_count, num); print(num); print("\n");
    for (uint32_t i = 0; i < result->error_count; i++) {
      const struct fsck_error *e = &result->errors[i];
      const char *etype = "unknown";
      switch (e->type) {
        case FSCK_ERR_BAD_SUPERBLOCK: etype = "bad-superblock"; break;
        case FSCK_ERR_BAD_MAGIC: etype = "bad-magic"; break;
        case FSCK_ERR_BAD_VERSION: etype = "bad-version"; break;
        case FSCK_ERR_ORPHAN_INODE: etype = "orphan-inode"; break;
        case FSCK_ERR_ORPHAN_BLOCK: etype = "orphan-block"; break;
        case FSCK_ERR_DOUBLE_ALLOC_BLOCK: etype = "double-alloc-block"; break;
        case FSCK_ERR_DOUBLE_ALLOC_INODE: etype = "double-alloc-inode"; break;
        case FSCK_ERR_BAD_DIR_ENTRY: etype = "bad-dirent"; break;
        case FSCK_ERR_BAD_INODE_LINK: etype = "bad-link"; break;
        case FSCK_ERR_CROSS_LINKED: etype = "cross-linked"; break;
        case FSCK_ERR_BAD_ROOT: etype = "bad-root"; break;
        default: break;
      }
      print("  "); print(etype);
      print(" inode="); fsck_itoa(e->inode, num); print(num);
      print(" block="); fsck_itoa(e->block, num); print(num);
      print("\n");
    }
  }

  if (result->repaired) print("Repair: bitmaps rebuilt\n");
  print("=========================\n");
}

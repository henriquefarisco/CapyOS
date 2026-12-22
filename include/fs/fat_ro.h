#ifndef FS_FAT_RO_H
#define FS_FAT_RO_H

#include <stddef.h>
#include <stdint.h>

/* Minimal read-only FAT16/FAT32 streaming reader for P04 (Etapa 16B).
 * Used to provision system binaries/assets from the EFI System Partition into
 * encrypted CapyFS v3 without embedding redundant blobs in capyos64.bin. */

#define FAT_RO_SECTOR_SIZE 512u

struct fat_ro_bdev {
  void *ctx;
  uint64_t total_sectors;
  /* Reads `count` 512-byte sectors starting at relative `lba`. Returns 0 on ok. */
  int (*read_sectors)(void *ctx, uint64_t lba, uint32_t count, void *buf);
};

struct fat_ro_fs {
  struct fat_ro_bdev bdev;
  int is_fat32;
  uint32_t spc;
  uint32_t cluster_bytes;
  uint32_t fat_lba;
  uint32_t fat_sectors;
  uint32_t root_dir_lba;     /* FAT16 only */
  uint32_t root_dir_sectors; /* FAT16 only */
  uint32_t root_cluster;     /* FAT32 only */
  uint32_t data_lba;
  uint32_t cluster_count;
  uint8_t sec_buf[FAT_RO_SECTOR_SIZE];
};

struct fat_ro_file {
  uint32_t first_cluster;
  uint32_t size;
  uint32_t cached_cluster;
  uint32_t cached_index;
};

int fat_ro_mount(struct fat_ro_fs *fs, const struct fat_ro_bdev *bdev);
/* Opens a relative path of 8.3 components, e.g. "BOOT/CAPYBRW.ELF". */
int fat_ro_open(struct fat_ro_fs *fs, const char *path,
                struct fat_ro_file *out);
/* Streaming random-access read (>0 bytes read, 0 EOF, <0 error). */
long fat_ro_read_at(struct fat_ro_fs *fs, struct fat_ro_file *file,
                    uint64_t offset, void *buf, size_t len);

#endif /* FS_FAT_RO_H */

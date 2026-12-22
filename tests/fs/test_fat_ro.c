/* Host test for read-only FAT16/FAT32 streaming reader against real images
 * produced by mk_efiboot_img (FAT16) and provision_gpt.py (FAT32). */
#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fs/fat_ro.h"

struct file_bdev {
  FILE *fp;
  uint64_t base_off;
  uint64_t total_sectors;
};

static int fb_read(void *ctx, uint64_t lba, uint32_t count, void *buf) {
  struct file_bdev *fb = (struct file_bdev *)ctx;
  if (lba >= fb->total_sectors || (uint64_t)count > fb->total_sectors - lba) {
    return -1;
  }
  if (fseeko(fb->fp, (off_t)(fb->base_off + lba * FAT_RO_SECTOR_SIZE), SEEK_SET) != 0) {
    return -1;
  }
  return fread(buf, FAT_RO_SECTOR_SIZE, count, fb->fp) == count ? 0 : -1;
}

static int verify_image(const char *img_path, uint64_t part_lba,
                        uint64_t part_secs, const char *fat_path,
                        const char *expected_path) {
  FILE *fp = fopen(img_path, "rb");
  FILE *ef = fopen(expected_path, "rb");
  struct file_bdev fb;
  struct fat_ro_bdev bdev;
  struct fat_ro_fs fs;
  struct fat_ro_file f;
  uint8_t buf1[4099];
  uint8_t buf2[4099];
  uint64_t off = 0ULL;
  long exp_sz;
  int rc = 1;

  if (!fp || !ef) goto out;
  fseeko(ef, 0, SEEK_END);
  exp_sz = (long)ftello(ef);
  fseeko(ef, 0, SEEK_SET);
  fb.fp = fp;
  fb.base_off = part_lba * FAT_RO_SECTOR_SIZE;
  fb.total_sectors = part_secs;
  bdev.ctx = &fb;
  bdev.total_sectors = part_secs;
  bdev.read_sectors = fb_read;
  if (fat_ro_mount(&fs, &bdev) != 0) {
    fprintf(stderr, "mount failed: %s\n", img_path);
    goto out;
  }
  if (fat_ro_open(&fs, fat_path, &f) != 0) {
    fprintf(stderr, "open failed: %s\n", fat_path);
    goto out;
  }
  if ((long)f.size != exp_sz) {
    fprintf(stderr, "size mismatch: got=%u exp=%ld\n", f.size, exp_sz);
    goto out;
  }
  while (off < (uint64_t)f.size) {
    long r1 = fat_ro_read_at(&fs, &f, off, buf1, sizeof(buf1));
    size_t r2;
    if (r1 <= 0) goto out;
    r2 = fread(buf2, 1u, (size_t)r1, ef);
    if (r2 != (size_t)r1 || memcmp(buf1, buf2, (size_t)r1) != 0) {
      fprintf(stderr, "byte mismatch at %llu\n", (unsigned long long)off);
      goto out;
    }
    off += (uint64_t)r1;
  }
  rc = 0;

out:
  if (ef) fclose(ef);
  if (fp) fclose(fp);
  return rc;
}

static uint64_t parse_u64(const char *s) {
  uint64_t v = 0ULL;
  while (*s >= '0' && *s <= '9') {
    v = v * 10ULL + (uint64_t)(*s - '0');
    s++;
  }
  return v;
}

int main(int argc, char **argv) {
  if (argc != 6) {
    fprintf(stderr, "usage: %s <img> <part_lba> <part_secs> <fat_path> <expected_file>\n",
            argv[0]);
    return 2;
  }
  return verify_image(argv[1], parse_u64(argv[2]),
                      parse_u64(argv[3]), argv[4], argv[5]);
}

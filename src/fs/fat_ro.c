/* Minimal read-only FAT16/FAT32 streaming reader for P04 (Etapa 16B).
 * Pure C11 freestanding, single 512-byte sector scratch buffer, cycle-guarded
 * FAT chain walking, overflow-safe BPB validation. */
#include "fs/fat_ro.h"

#include <stddef.h>
#include <stdint.h>

static uint16_t fr_le16(const uint8_t *p) {
  return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t fr_le32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}

static int fr_read_sector(struct fat_ro_fs *fs, uint64_t lba) {
  if (lba >= fs->bdev.total_sectors) return -1;
  return fs->bdev.read_sectors(fs->bdev.ctx, lba, 1u, fs->sec_buf);
}

static char fr_upper(char c) {
  if (c >= 'a' && c <= 'z') return (char)(c - ('a' - 'A'));
  return c;
}

static int fr_format_83(const char *seg, size_t len, uint8_t out11[11]) {
  size_t i;
  size_t dot = len;
  size_t name_len;
  size_t ext_len = 0u;
  if (len == 0u) return -1;
  for (i = 0u; i < 11u; ++i) out11[i] = ' ';
  for (i = 0u; i < len; ++i) {
    if (seg[i] == '.') {
      if (dot != len) return -1; /* reject multiple dots */
      dot = i;
    }
  }
  name_len = dot;
  if (name_len == 0u || name_len > 8u) return -1;
  if (dot < len) {
    ext_len = len - dot - 1u;
    if (ext_len > 3u) return -1;
  }
  for (i = 0u; i < name_len; ++i) out11[i] = (uint8_t)fr_upper(seg[i]);
  for (i = 0u; i < ext_len; ++i) out11[8u + i] = (uint8_t)fr_upper(seg[dot + 1u + i]);
  return 0;
}

static int fr_name_eq(const uint8_t entry11[11], const uint8_t want11[11]) {
  size_t i;
  for (i = 0u; i < 11u; ++i) {
    if (entry11[i] != want11[i]) return 0;
  }
  return 1;
}

static int fr_is_pow2(uint32_t v) {
  return v != 0u && (v & (v - 1u)) == 0u;
}

int fat_ro_mount(struct fat_ro_fs *fs, const struct fat_ro_bdev *bdev) {
  uint16_t bps;
  uint8_t spc;
  uint16_t reserved;
  uint8_t num_fats;
  uint16_t root_ents;
  uint32_t total_sec;
  uint32_t fat_sz;
  uint32_t root_dir_secs;
  uint64_t data_lba;
  uint64_t data_secs;
  uint64_t clusters;
  size_t i;

  if (!fs || !bdev || !bdev->read_sectors || bdev->total_sectors < 32u) {
    return -1;
  }
  for (i = 0u; i < sizeof(*fs); ++i) ((uint8_t *)fs)[i] = 0u;
  fs->bdev = *bdev;
  if (fr_read_sector(fs, 0ULL) != 0) return -1;
  if (fs->sec_buf[510] != 0x55u || fs->sec_buf[511] != 0xAAu) return -1;

  bps = fr_le16(&fs->sec_buf[11]);
  spc = fs->sec_buf[13];
  reserved = fr_le16(&fs->sec_buf[14]);
  num_fats = fs->sec_buf[16];
  root_ents = fr_le16(&fs->sec_buf[17]);
  total_sec = fr_le16(&fs->sec_buf[19]);
  if (total_sec == 0u) total_sec = fr_le32(&fs->sec_buf[32]);
  fat_sz = fr_le16(&fs->sec_buf[22]);
  if (fat_sz == 0u) fat_sz = fr_le32(&fs->sec_buf[36]);

  if (bps != FAT_RO_SECTOR_SIZE || !fr_is_pow2(spc) || spc > 128u ||
      reserved == 0u || num_fats == 0u || fat_sz == 0u || total_sec == 0u) {
    return -1;
  }
  if ((uint64_t)total_sec > fs->bdev.total_sectors) {
    total_sec = (uint32_t)fs->bdev.total_sectors;
  }
  root_dir_secs = ((uint32_t)root_ents * 32u + (bps - 1u)) / bps;
  data_lba = (uint64_t)reserved + (uint64_t)num_fats * (uint64_t)fat_sz +
             (uint64_t)root_dir_secs;
  if (data_lba >= (uint64_t)total_sec) return -1;
  data_secs = (uint64_t)total_sec - data_lba;
  clusters = data_secs / (uint64_t)spc;
  if (clusters < 4085ULL || clusters > 0x0FFFFFF0ULL) return -1;

  fs->spc = spc;
  fs->cluster_bytes = (uint32_t)spc * FAT_RO_SECTOR_SIZE;
  fs->fat_lba = reserved;
  fs->fat_sectors = fat_sz;
  fs->root_dir_lba = reserved + (uint32_t)((uint64_t)num_fats * (uint64_t)fat_sz);
  fs->root_dir_sectors = root_dir_secs;
  fs->data_lba = (uint32_t)data_lba;
  fs->cluster_count = (uint32_t)clusters;
  fs->is_fat32 = (clusters >= 65525ULL) ? 1 : 0;
  if (fs->is_fat32) {
    uint32_t rc = fr_le32(&fs->sec_buf[44]);
    if (rc < 2u || rc >= fs->cluster_count + 2u) return -1;
    fs->root_cluster = rc;
  }
  return 0;
}

static int fr_next_cluster(struct fat_ro_fs *fs, uint32_t cur, uint32_t *out) {
  uint64_t fat_off;
  uint32_t sec_idx;
  uint32_t ent_off;
  uint32_t val;
  if (cur < 2u || cur >= fs->cluster_count + 2u) return -1;
  fat_off = (uint64_t)cur * (fs->is_fat32 ? 4ULL : 2ULL);
  sec_idx = (uint32_t)(fat_off / FAT_RO_SECTOR_SIZE);
  ent_off = (uint32_t)(fat_off % FAT_RO_SECTOR_SIZE);
  if (sec_idx >= fs->fat_sectors) return -1;
  if (fr_read_sector(fs, (uint64_t)fs->fat_lba + sec_idx) != 0) return -1;
  if (fs->is_fat32) {
    val = fr_le32(&fs->sec_buf[ent_off]) & 0x0FFFFFFFu;
    if (val >= 0x0FFFFFF8u) {
      *out = 0u; /* EOC */
      return 0;
    }
  } else {
    val = (uint32_t)fr_le16(&fs->sec_buf[ent_off]);
    if (val >= 0xFFF8u) {
      *out = 0u; /* EOC */
      return 0;
    }
  }
  if (val < 2u || val >= fs->cluster_count + 2u) return -1;
  *out = val;
  return 0;
}

static uint64_t fr_cluster_lba(const struct fat_ro_fs *fs, uint32_t cluster) {
  return (uint64_t)fs->data_lba + (uint64_t)(cluster - 2u) * (uint64_t)fs->spc;
}

static int fr_scan_dir_sector(struct fat_ro_fs *fs, uint64_t lba,
                              const uint8_t want11[11], int want_dir,
                              uint32_t *out_cluster, uint32_t *out_size,
                              int *out_end) {
  uint32_t off;
  if (fr_read_sector(fs, lba) != 0) return -1;
  for (off = 0u; off < FAT_RO_SECTOR_SIZE; off += 32u) {
    const uint8_t *e = &fs->sec_buf[off];
    uint8_t attr = e[11];
    if (e[0] == 0x00u) {
      *out_end = 1;
      return 0;
    }
    if (e[0] == 0xE5u || attr == 0x0Fu || (attr & 0x08u)) continue;
    if (!fr_name_eq(e, want11)) continue;
    if (want_dir && !(attr & 0x10u)) return -1;
    if (!want_dir && (attr & 0x10u)) return -1;
    {
      uint32_t hi = fs->is_fat32 ? (uint32_t)fr_le16(&e[20]) : 0u;
      uint32_t lo = (uint32_t)fr_le16(&e[26]);
      *out_cluster = (hi << 16) | lo;
      *out_size = fr_le32(&e[28]);
      *out_end = 2; /* found */
      return 0;
    }
  }
  return 0;
}

static int fr_find_in_dir(struct fat_ro_fs *fs, uint32_t dir_cluster,
                          const uint8_t want11[11], int want_dir,
                          uint32_t *out_cluster, uint32_t *out_size) {
  uint32_t s;
  int found = 0;
  if (dir_cluster == 0u && !fs->is_fat32) {
    for (s = 0u; s < fs->root_dir_sectors; ++s) {
      if (fr_scan_dir_sector(fs, (uint64_t)fs->root_dir_lba + s, want11,
                             want_dir, out_cluster, out_size, &found) != 0) {
        return -1;
      }
      if (found == 2) return 0;
      if (found == 1) return -1;
    }
    return -1;
  }
  {
    uint32_t cur = dir_cluster == 0u ? fs->root_cluster : dir_cluster;
    uint32_t steps = 0u;
    while (cur != 0u && steps < fs->cluster_count) {
      uint64_t base = fr_cluster_lba(fs, cur);
      uint32_t next = 0u;
      for (s = 0u; s < fs->spc; ++s) {
        if (fr_scan_dir_sector(fs, base + s, want11, want_dir, out_cluster,
                               out_size, &found) != 0) {
          return -1;
        }
        if (found == 2) return 0;
        if (found == 1) return -1;
      }
      if (fr_next_cluster(fs, cur, &next) != 0) return -1;
      cur = next;
      steps++;
    }
  }
  return -1;
}

int fat_ro_open(struct fat_ro_fs *fs, const char *path,
                struct fat_ro_file *out) {
  const char *p = path;
  uint32_t cur_dir = 0u;
  uint32_t found_cl = 0u;
  uint32_t found_sz = 0u;
  if (!fs || !path || !out) return -1;
  while (*p == '/' || *p == '\\') p++;
  if (*p == '\0') return -1;

  for (;;) {
    const char *start = p;
    size_t len = 0u;
    int is_last;
    uint8_t want11[11];
    while (*p != '\0' && *p != '/' && *p != '\\') {
      p++;
      len++;
    }
    while (*p == '/' || *p == '\\') p++;
    is_last = (*p == '\0');
    if (fr_format_83(start, len, want11) != 0) return -1;
    if (fr_find_in_dir(fs, cur_dir, want11, is_last ? 0 : 1, &found_cl,
                       &found_sz) != 0) {
      return -1;
    }
    if (is_last) {
      out->first_cluster = found_cl;
      out->size = found_sz;
      out->cached_cluster = found_cl;
      out->cached_index = 0u;
      return 0;
    }
    cur_dir = found_cl;
  }
}

long fat_ro_read_at(struct fat_ro_fs *fs, struct fat_ro_file *file,
                    uint64_t offset, void *buf, size_t len) {
  uint8_t *dst = (uint8_t *)buf;
  uint32_t target_idx;
  uint32_t cl;
  uint32_t cl_idx;
  uint32_t in_cl_off;
  size_t done = 0u;
  size_t want;
  if (!fs || !file || !buf) return -1;
  if (offset >= (uint64_t)file->size || len == 0u) return 0;
  want = len;
  if ((uint64_t)want > (uint64_t)file->size - offset) {
    want = (size_t)((uint64_t)file->size - offset);
  }
  target_idx = (uint32_t)(offset / (uint64_t)fs->cluster_bytes);
  in_cl_off = (uint32_t)(offset % (uint64_t)fs->cluster_bytes);

  if (file->cached_cluster >= 2u && file->cached_index <= target_idx) {
    cl = file->cached_cluster;
    cl_idx = file->cached_index;
  } else {
    cl = file->first_cluster;
    cl_idx = 0u;
  }

  while (cl_idx < target_idx) {
    uint32_t next = 0u;
    if (cl < 2u || fr_next_cluster(fs, cl, &next) != 0 || next == 0u) return -1;
    cl = next;
    cl_idx++;
  }

  while (done < want) {
    uint32_t sec_in_cl = in_cl_off / FAT_RO_SECTOR_SIZE;
    uint32_t off_in_sec = in_cl_off % FAT_RO_SECTOR_SIZE;
    size_t take = (size_t)(FAT_RO_SECTOR_SIZE - off_in_sec);
    size_t i;
    if (take > want - done) take = want - done;
    if (fr_read_sector(fs, fr_cluster_lba(fs, cl) + sec_in_cl) != 0) return -1;
    for (i = 0u; i < take; ++i) dst[done + i] = fs->sec_buf[off_in_sec + i];
    done += take;
    in_cl_off += (uint32_t)take;
    if (in_cl_off >= fs->cluster_bytes && done < want) {
      uint32_t next = 0u;
      if (fr_next_cluster(fs, cl, &next) != 0 || next == 0u) return -1;
      cl = next;
      cl_idx++;
      in_cl_off = 0u;
    }
  }
  file->cached_cluster = cl;
  file->cached_index = cl_idx;
  return (long)done;
}

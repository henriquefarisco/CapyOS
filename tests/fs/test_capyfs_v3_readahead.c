#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "auth/session.h"
#include "fs/block.h"
#include "fs/buffer.h"
#include "fs/capyfs.h"
#include "fs/capyfs_journal_integration.h"
#include "fs/capyfs_v3.h"
#include "fs/vfs.h"
#include "kernel/log/klog.h"

void *kalloc(size_t size) { return calloc(1, size); }
void kfree(void *ptr) { free(ptr); }
struct session_context *session_active(void) { return NULL; }
const struct user_record *session_user(const struct session_context *ctx) {
  (void)ctx;
  return NULL;
}
void klog(int level, const char *msg) {
  (void)level;
  (void)msg;
}
void klog_hex(int level, const char *msg, uint64_t n) {
  (void)level;
  (void)msg;
  (void)n;
}

struct ra_disk {
  int fd;
  uint64_t read_blocks;
};

static int ra_read(void *ctx, uint32_t block, void *buf) {
  struct ra_disk *d = (struct ra_disk *)ctx;
  ssize_t got = pread(d->fd, buf, CAPYFS_V3_BLOCK_SIZE,
                      (off_t)block * (off_t)CAPYFS_V3_BLOCK_SIZE);
  if (got < 0) return -1;
  if ((size_t)got < CAPYFS_V3_BLOCK_SIZE) {
    memset((uint8_t *)buf + got, 0, CAPYFS_V3_BLOCK_SIZE - (size_t)got);
  }
  d->read_blocks++;
  return 0;
}

static int ra_write(void *ctx, uint32_t block, const void *buf) {
  struct ra_disk *d = (struct ra_disk *)ctx;
  return pwrite(d->fd, buf, CAPYFS_V3_BLOCK_SIZE,
                (off_t)block * (off_t)CAPYFS_V3_BLOCK_SIZE) ==
                 CAPYFS_V3_BLOCK_SIZE
             ? 0
             : -1;
}

static enum block_io_error_class ra_read_run(void *ctx, uint32_t first,
                                             uint32_t count, void *buf) {
  for (uint32_t i = 0u; i < count; ++i) {
    if (ra_read(ctx, first + i, (uint8_t *)buf + (size_t)i * 4096u) != 0)
      return BLOCK_IO_ERR_PERMANENT;
  }
  return BLOCK_IO_OK;
}

static enum block_io_error_class ra_write_run(void *ctx, uint32_t first,
                                              uint32_t count, const void *buf) {
  for (uint32_t i = 0u; i < count; ++i) {
    if (ra_write(ctx, first + i,
                 (const uint8_t *)buf + (size_t)i * 4096u) != 0)
      return BLOCK_IO_ERR_PERMANENT;
  }
  return BLOCK_IO_OK;
}

static int ra_flush(void *ctx) {
  (void)ctx;
  return 0;
}

static const struct block_device_ops g_ra_ops = {
    .read_block = ra_read,
    .write_block = ra_write,
    .flush = ra_flush,
    .read_run_ex = ra_read_run,
    .read_run_max = 16u,
    .write_run_ex = ra_write_run,
    .write_run_max = 16u,
};

static FILE *open_ra_dev(struct ra_disk *d, struct block_device *dev,
                         uint32_t blocks) {
  char path[128];
  snprintf(path, sizeof(path), "/var/tmp/capyfs-ra-%ld.img", (long)getpid());
  int tfd = open(path, O_CREAT | O_EXCL | O_RDWR, 0600);
  FILE *fp = NULL;
  if (tfd >= 0) {
    (void)unlink(path);
    fp = fdopen(tfd, "w+b");
    if (!fp) close(tfd);
  }
  if (!fp) fp = tmpfile();
  assert(fp != NULL);
  d->fd = fileno(fp);
  d->read_blocks = 0ULL;
  assert(ftruncate(d->fd, (off_t)blocks * 4096LL) == 0);
  memset(dev, 0, sizeof(*dev));
  dev->name = "v3-ra";
  dev->block_size = 4096u;
  dev->block_count = blocks;
  dev->ctx = d;
  dev->ops = &g_ra_ops;
  return fp;
}

int main(void) {
  static const uint8_t secret[] = "capyos-v3-merkle-root-secret-01!";
  const uint32_t blocks = 131072u; /* 512 MiB sparse */
  struct ra_disk disk;
  struct block_device dev;
  struct super_block sb;
  FILE *fp = open_ra_dev(&disk, &dev, blocks);

  capyfs_journal_install_root_secret(secret, (uint32_t)(sizeof(secret) - 1u));
  buffer_cache_init();
  assert(vfs_init() == 0);
  assert(capyfs_v3_format(&dev, blocks, NULL) == 0);
  memset(&sb, 0, sizeof(sb));
  assert(mount_capyfs(&dev, &sb) == 0);
  assert(vfs_mount_root(&sb) == 0);

  /* Create 6-extent file (6 * 64 KiB = 384 KiB). */
  struct vfs_metadata meta = {0, 0, 0600};
  assert(vfs_create("/stream.bin", VFS_MODE_FILE, &meta) == 0);
  struct file *f = vfs_open("/stream.bin", VFS_OPEN_READ | VFS_OPEN_WRITE);
  assert(f != NULL);

  const size_t ext_bytes = 65536u;
  const size_t n_ext = 6u;
  uint8_t *wbuf = (uint8_t *)malloc(ext_bytes);
  uint8_t *rbuf = (uint8_t *)malloc(ext_bytes);
  assert(wbuf && rbuf);

  for (size_t e = 0u; e < n_ext; ++e) {
    for (size_t i = 0u; i < ext_bytes; ++i) {
      wbuf[i] = (uint8_t)(((e + 1u) * 37u + i) & 0xFFu);
    }
    /* Embed unique marker inside first block of extent 5 for tamper test later. */
    if (e == 5u) {
      memcpy(wbuf, "TAMPER_TARGET_V3", 16u);
    }
    assert(vfs_write(f, wbuf, ext_bytes) == (long)ext_bytes);
  }
  assert(vfs_close(f) == 0);

  /* Sequential read across all 6 extents: prefetch + cache hits must trigger. */
  capyfs_v3_extent_cache_reset_stats();
  f = vfs_open("/stream.bin", VFS_OPEN_READ);
  assert(f != NULL);
  for (size_t e = 0u; e < n_ext; ++e) {
    assert(vfs_read(f, rbuf, ext_bytes) == (long)ext_bytes);
    assert(rbuf[123] == (uint8_t)(((e + 1u) * 37u + 123u) & 0xFFu));
  }
  assert(vfs_close(f) == 0);

  struct capyfs_v3_extent_cache_stats st1;
  capyfs_v3_extent_cache_stats(&st1);
  assert(st1.prefetches > 0u);
  assert(st1.hits > 0u);

  /* Warm second sequential pass: zero backend disk reads for extents. */
  uint64_t hits_before = st1.hits;
  uint64_t misses_before = st1.misses;
  f = vfs_open("/stream.bin", VFS_OPEN_READ);
  assert(f != NULL);
  for (size_t e = 0u; e < n_ext; ++e) {
    assert(vfs_read(f, rbuf, ext_bytes) == (long)ext_bytes);
  }
  assert(vfs_close(f) == 0);
  struct capyfs_v3_extent_cache_stats st2;
  capyfs_v3_extent_cache_stats(&st2);
  assert(st2.hits >= hits_before + n_ext);
  assert(st2.misses == misses_before);

  /* CoW overwrite of extent 0 invalidates cache and serves updated content. */
  f = vfs_open("/stream.bin", VFS_OPEN_READ | VFS_OPEN_WRITE);
  assert(f != NULL);
  uint8_t patch[16] = "UPDATED_EXTENT0!";
  assert(vfs_write(f, patch, sizeof(patch)) == (long)sizeof(patch));
  assert(vfs_close(f) == 0);
  struct capyfs_v3_extent_cache_stats st3;
  capyfs_v3_extent_cache_stats(&st3);
  assert(st3.invalidations > 0u);

  f = vfs_open("/stream.bin", VFS_OPEN_READ);
  assert(f != NULL);
  assert(vfs_read(f, rbuf, sizeof(patch)) == (long)sizeof(patch));
  assert(memcmp(rbuf, patch, sizeof(patch)) == 0);
  assert(vfs_close(f) == 0);

  /* Remount fresh & tamper raw backing block of extent 5 -> MAC must fail closed! */
  uint8_t blk_scan[4096];
  uint32_t tamper_blk = 0u;
  for (uint32_t b = 10u; b < blocks; ++b) {
    ssize_t n = pread(disk.fd, blk_scan, sizeof(blk_scan), (off_t)b * 4096LL);
    if (n == 4096 && memcmp(blk_scan, "TAMPER_TARGET_V3", 16u) == 0) {
      tamper_blk = b;
      blk_scan[32] ^= 0xFFu;
      assert(pwrite(disk.fd, blk_scan, 4096u, (off_t)b * 4096LL) == 4096);
      break;
    }
  }
  assert(tamper_blk != 0u);

  /* Force remount so both buffer_cache and extent cache are cleanly re-checked. */
  buffer_cache_invalidate(&dev);
  assert(vfs_init() == 0);
  memset(&sb, 0, sizeof(sb));
  assert(mount_capyfs(&dev, &sb) == 0);
  assert(vfs_mount_root(&sb) == 0);

  f = vfs_open("/stream.bin", VFS_OPEN_READ);
  assert(f != NULL);
  assert(vfs_seek(f, 5u * ext_bytes) == 0);
  assert(vfs_read(f, rbuf, ext_bytes) < 0);
  assert(vfs_close(f) == 0);

  free(wbuf);
  free(rbuf);
  fclose(fp);
  puts("[ok] test_capyfs_v3_readahead");
  return 0;
}

/* On-disk encrypted CapyFS v3 provisioning & fail-closed verifier for
 * /system/bin/capybrowser.elf and /system/share/fonts/noto_sans.bin (P04).
 * Uses a fixed 64 KiB PMM staging window, fat_ro for ESP streaming, and
 * pkg_stream_install for incremental SHA-256 + atomic commit. */
#include "kernel/system_browser_store.h"

#include "arch/x86_64/storage_runtime.h"
#include "auth/session.h"
#include "drivers/serial/serial_com1.h"
#include "fs/block.h"
#include "fs/fat_ro.h"
#include "fs/vfs.h"
#include "kernel/log/klog.h"
#include "kernel/process.h"
#include "memory/pmm.h"
#include "services/pkg_stream_install.h"

#include <stddef.h>
#include <stdint.h>

#define SBS_WINDOW_PAGES (PKG_STREAM_WINDOW_BYTES / PMM_PAGE_SIZE)

struct sbs_manifest {
  char version[PKG_STREAM_VER_MAX];
  char elf_sha256[PKG_STREAM_SHA256_HEX + 1u];
  char font_sha256[PKG_STREAM_SHA256_HEX + 1u];
  uint64_t elf_size;
  uint64_t font_size;
};

struct sbs_esp_ctx {
  struct block_device *raw;
  uint64_t base_lba;
  uint64_t count_lba;
};

struct sbs_fat_src_ctx {
  struct fat_ro_fs *fs;
  struct fat_ro_file *file;
};

static uint64_t g_esp_lba_start;
static uint64_t g_esp_lba_count;

void system_browser_store_set_esp(uint64_t lba_start, uint64_t lba_count) {
  g_esp_lba_start = lba_start;
  g_esp_lba_count = lba_count;
}

static void sbs_dbg(const char *s) {
  for (size_t i = 0u; s[i]; ++i) {
    __asm__ volatile("outb %0, %1" : : "a"(s[i]), "Nd"((uint16_t)0xE9));
  }
  com1_puts(s);
}

static void sbs_copy_str(char *dst, size_t cap, const char *src) {
  size_t i = 0u;
  if (!dst || cap == 0u) return;
  while (src && src[i] && i + 1u < cap) {
    dst[i] = src[i];
    i++;
  }
  dst[i] = '\0';
}

static int sbs_streq(const char *a, const char *b) {
  size_t i = 0u;
  while (a[i] && b[i]) {
    if (a[i] != b[i]) return 0;
    i++;
  }
  return a[i] == b[i];
}

static int sbs_parse_u64(const char *s, uint64_t *out) {
  uint64_t v = 0ULL;
  size_t i = 0u;
  if (!s || s[0] == '\0') return -1;
  while (s[i] >= '0' && s[i] <= '9') {
    uint64_t d = (uint64_t)(s[i] - '0');
    if (v > (UINT64_MAX - d) / 10ULL) return -1;
    v = v * 10ULL + d;
    i++;
  }
  if (s[i] != '\0' || i == 0u) return -1;
  *out = v;
  return 0;
}

static int sbs_parse_manifest(const char *text, size_t len,
                              struct sbs_manifest *out) {
  size_t i = 0u;
  if (!text || !out) return -1;
  for (size_t k = 0u; k < sizeof(*out); ++k) ((uint8_t *)out)[k] = 0u;
  while (i < len) {
    char line[192];
    size_t n = 0u;
    char *eq = NULL;
    while (i < len && text[i] != '\n' && text[i] != '\r') {
      if (n + 1u < sizeof(line)) line[n++] = text[i];
      i++;
    }
    line[n] = '\0';
    while (i < len && (text[i] == '\n' || text[i] == '\r')) i++;
    if (n == 0u) continue;
    for (size_t k = 0u; k < n; ++k) {
      if (line[k] == '=') {
        line[k] = '\0';
        eq = &line[k + 1u];
        break;
      }
    }
    if (!eq) continue;
    if (sbs_streq(line, "version")) {
      sbs_copy_str(out->version, sizeof(out->version), eq);
    } else if (sbs_streq(line, "elf_sha256")) {
      sbs_copy_str(out->elf_sha256, sizeof(out->elf_sha256), eq);
    } else if (sbs_streq(line, "font_sha256")) {
      sbs_copy_str(out->font_sha256, sizeof(out->font_sha256), eq);
    } else if (sbs_streq(line, "elf_size")) {
      if (sbs_parse_u64(eq, &out->elf_size) != 0) return -1;
    } else if (sbs_streq(line, "font_size")) {
      if (sbs_parse_u64(eq, &out->font_size) != 0) return -1;
    }
  }
  if (out->version[0] == '\0' || out->elf_size == 0ULL ||
      out->elf_sha256[0] == '\0') {
    return -1;
  }
  return 0;
}

static int sbs_esp_read_sectors(void *ctx, uint64_t lba, uint32_t count,
                                void *buf) {
  struct sbs_esp_ctx *ec = (struct sbs_esp_ctx *)ctx;
  uint8_t *dst = (uint8_t *)buf;
  uint32_t i;
  if (!ec || !ec->raw || !buf) return -1;
  if (ec->raw->block_size != FAT_RO_SECTOR_SIZE) return -1;
  if (lba >= ec->count_lba || (uint64_t)count > ec->count_lba - lba) return -1;
  for (i = 0u; i < count; ++i) {
    uint64_t abs_lba = ec->base_lba + lba + (uint64_t)i;
    if (abs_lba > 0xFFFFFFFFULL) return -1;
    if (block_device_read(ec->raw, (uint32_t)abs_lba,
                          dst + (size_t)i * FAT_RO_SECTOR_SIZE) != 0) {
      return -1;
    }
  }
  return 0;
}

static long sbs_fat_src_read(void *ctx, uint64_t offset, void *buf, size_t len) {
  struct sbs_fat_src_ctx *fc = (struct sbs_fat_src_ctx *)ctx;
  return fat_ro_read_at(fc->fs, fc->file, offset, buf, len);
}

static int sbs_vfs_stat(void *ctx, const char *path, uint64_t *out_size) {
  struct vfs_stat st;
  (void)ctx;
  if (vfs_stat_path(path, &st) != 0) return -1;
  *out_size = st.size;
  return 0;
}
static void *sbs_vfs_open_r(void *ctx, const char *path) {
  (void)ctx;
  return vfs_open(path, VFS_OPEN_READ);
}
static void *sbs_vfs_open_w(void *ctx, const char *path, int trunc) {
  struct file *f;
  (void)ctx;
  if (trunc) {
    struct vfs_metadata meta = {0u, 0u, 0x1FFu};
    (void)vfs_unlink(path);
    if (vfs_create(path, VFS_MODE_FILE, &meta) != 0) return NULL;
    return vfs_open(path, VFS_OPEN_WRITE);
  }
  f = vfs_open(path, VFS_OPEN_WRITE);
  if (!f) {
    struct vfs_metadata meta = {0u, 0u, 0x1FFu};
    if (vfs_create(path, VFS_MODE_FILE, &meta) != 0) return NULL;
    f = vfs_open(path, VFS_OPEN_WRITE);
  }
  return f;
}
static long sbs_vfs_read(void *ctx, void *h, void *buf, size_t len) {
  (void)ctx;
  return vfs_read((struct file *)h, buf, len);
}
static long sbs_vfs_write(void *ctx, void *h, const void *buf, size_t len) {
  (void)ctx;
  return vfs_write((struct file *)h, buf, len);
}
static int sbs_vfs_seek(void *ctx, void *h, uint64_t off) {
  (void)ctx;
  return vfs_seek((struct file *)h, off);
}
static int sbs_vfs_fsync(void *ctx, void *h) {
  (void)ctx;
  return vfs_fsync((struct file *)h);
}
static void sbs_vfs_close(void *ctx, void *h) {
  (void)ctx;
  (void)vfs_close((struct file *)h);
}
static int sbs_vfs_rename(void *ctx, const char *a, const char *b) {
  (void)ctx;
  return vfs_rename(a, b);
}
static int sbs_vfs_remove(void *ctx, const char *p) {
  struct vfs_stat st;
  (void)ctx;
  if (vfs_stat_path(p, &st) != 0) return 0;
  return vfs_unlink(p);
}

static const struct pkg_stream_io g_sbs_io = {
    NULL,          sbs_vfs_stat,  NULL,          sbs_vfs_open_r,
    sbs_vfs_open_w, sbs_vfs_read, sbs_vfs_write, sbs_vfs_seek,
    sbs_vfs_fsync, sbs_vfs_close, sbs_vfs_rename, sbs_vfs_remove,
};

static void sbs_ensure_dirs(void) {
  struct vfs_metadata meta = {0u, 0u, 0x1FFu};
  (void)vfs_create("/system", VFS_MODE_DIR, &meta);
  (void)vfs_create("/system/bin", VFS_MODE_DIR, &meta);
  (void)vfs_create("/system/share", VFS_MODE_DIR, &meta);
  (void)vfs_create("/system/share/fonts", VFS_MODE_DIR, &meta);
  (void)vfs_create("/system/share/capybrowser", VFS_MODE_DIR, &meta);
}

static int sbs_read_vfs_manifest(struct sbs_manifest *out) {
  char buf[512];
  struct file *f = vfs_open(SYSTEM_BROWSER_MANIFEST_PATH, VFS_OPEN_READ);
  long rd;
  if (!f) return -1;
  rd = vfs_read(f, buf, sizeof(buf) - 1u);
  (void)vfs_close(f);
  if (rd <= 0) return -1;
  buf[(size_t)rd] = '\0';
  return sbs_parse_manifest(buf, (size_t)rd, out);
}

static int sbs_install_from_esp(uint8_t *win) {
  struct block_device *raw = x64_storage_runtime_raw_device();
  struct sbs_esp_ctx ec;
  struct fat_ro_fs fs;
  struct fat_ro_file f_man, f_elf, f_font;
  char man_buf[512];
  long rd;
  struct sbs_manifest m;
  struct sbs_fat_src_ctx fc;
  struct pkg_stream_source src;
  struct pkg_stream_manifest pm;
  struct pkg_stream_install_opts opts;
  struct file *mw;
  int rc;

  if (!raw || g_esp_lba_count == 0ULL) return -1;
  ec.raw = raw;
  ec.base_lba = g_esp_lba_start;
  ec.count_lba = g_esp_lba_count;
  if (fat_ro_mount(&fs, &(struct fat_ro_bdev){&ec, g_esp_lba_count,
                                              sbs_esp_read_sectors}) != 0) {
    sbs_dbg("[capybrowser] FAIL: ESP FAT mount failed\n");
    return -1;
  }
  if (fat_ro_open(&fs, "BOOT/BRWMAN.CFG", &f_man) != 0 ||
      f_man.size == 0u || f_man.size >= sizeof(man_buf)) {
    sbs_dbg("[capybrowser] FAIL: BOOT/BRWMAN.CFG missing\n");
    return -1;
  }
  rd = fat_ro_read_at(&fs, &f_man, 0ULL, man_buf, f_man.size);
  if (rd != (long)f_man.size) return -1;
  man_buf[f_man.size] = '\0';
  if (sbs_parse_manifest(man_buf, f_man.size, &m) != 0) {
    sbs_dbg("[capybrowser] FAIL: invalid BOOT/BRWMAN.CFG\n");
    return -1;
  }
  if (fat_ro_open(&fs, "BOOT/CAPYBRW.ELF", &f_elf) != 0 ||
      (uint64_t)f_elf.size != m.elf_size) {
    sbs_dbg("[capybrowser] FAIL: BOOT/CAPYBRW.ELF missing or size mismatch\n");
    return -1;
  }

  sbs_ensure_dirs();
  for (size_t i = 0u; i < sizeof(pm); ++i) ((uint8_t *)&pm)[i] = 0u;
  sbs_copy_str(pm.name, sizeof(pm.name), "org.capyos.browser.gfx");
  sbs_copy_str(pm.version, sizeof(pm.version), m.version);
  sbs_copy_str(pm.sha256_hex, sizeof(pm.sha256_hex), m.elf_sha256);
  pm.size_bytes = m.elf_size;
  fc.fs = &fs;
  fc.file = &f_elf;
  src.ctx = &fc;
  src.total_size = m.elf_size;
  src.read_at = sbs_fat_src_read;
  for (size_t i = 0u; i < sizeof(opts); ++i) ((uint8_t *)&opts)[i] = 0u;
  opts.dest_path = SYSTEM_BROWSER_ELF_PATH;
  opts.staging_path = "/system/bin/capybrowser.staging";
  opts.backup_path = "/system/bin/capybrowser.prev";
  opts.allow_downgrade = 1;
  rc = pkg_stream_install(&g_sbs_io, &src, &pm, &opts, win,
                          PKG_STREAM_WINDOW_BYTES);
  if (rc != PKG_STREAM_OK) {
    sbs_dbg("[capybrowser] FAIL: ELF streaming install failed\n");
    return -1;
  }

  if (m.font_size > 0ULL && m.font_sha256[0] != '\0' &&
      fat_ro_open(&fs, "BOOT/NOTO.BIN", &f_font) == 0 &&
      (uint64_t)f_font.size == m.font_size) {
    sbs_copy_str(pm.name, sizeof(pm.name), "org.capyos.font.noto");
    sbs_copy_str(pm.sha256_hex, sizeof(pm.sha256_hex), m.font_sha256);
    pm.size_bytes = m.font_size;
    fc.file = &f_font;
    src.total_size = m.font_size;
    opts.dest_path = SYSTEM_BROWSER_FONT_PATH;
    opts.staging_path = "/system/share/fonts/noto_sans.staging";
    opts.backup_path = "/system/share/fonts/noto_sans.prev";
    if (pkg_stream_install(&g_sbs_io, &src, &pm, &opts, win,
                           PKG_STREAM_WINDOW_BYTES) != PKG_STREAM_OK) {
      sbs_dbg("[capybrowser] WARN: font streaming install failed\n");
    }
  }

  mw = (struct file *)sbs_vfs_open_w(NULL, SYSTEM_BROWSER_MANIFEST_PATH, 1);
  if (!mw) return -1;
  rc = vfs_write(mw, man_buf, f_man.size) == (long)f_man.size ? 0 : -1;
  if (rc == 0) (void)vfs_fsync(mw);
  (void)vfs_close(mw);
  if (rc != 0) return -1;
  sbs_dbg("[capybrowser] provisioned /system/bin/capybrowser.elf from ESP\n");
  return 0;
}

int system_browser_store_ensure_provisioned(void) {
  struct session_context *prev = session_active();
  uint64_t win_phys = 0ULL;
  uint8_t *win;
  uint64_t existing_sz = 0ULL;
  struct sbs_manifest m;
  int rc = -1;

  session_set_active(NULL);
  win_phys = pmm_alloc_pages(SBS_WINDOW_PAGES);
  if (!win_phys) {
    session_set_active(prev);
    return -1;
  }
  win = (uint8_t *)(uintptr_t)win_phys;

  if (sbs_vfs_stat(NULL, SYSTEM_BROWSER_ELF_PATH, &existing_sz) == 0) {
    if (sbs_read_vfs_manifest(&m) != 0 ||
        pkg_stream_verify_file(&g_sbs_io, SYSTEM_BROWSER_ELF_PATH, m.elf_size,
                               m.elf_sha256, win,
                               PKG_STREAM_WINDOW_BYTES) != PKG_STREAM_OK) {
      sbs_dbg("[capybrowser] FAIL: on-disk integrity mismatch; refusing silent fallback\n");
      klog(KLOG_ERROR, "[capybrowser] integrity mismatch on disk");
      rc = -1;
    } else {
      rc = 0;
    }
  } else {
    rc = sbs_install_from_esp(win);
  }

  pmm_free_pages(win_phys, SBS_WINDOW_PAGES);
  session_set_active(prev);
  return rc;
}

int system_browser_store_resolve_for_launch(char *out_path, size_t out_cap) {
  struct session_context *prev;
  uint64_t win_phys;
  uint8_t *win;
  struct sbs_manifest m;
  int rc;

  if (!out_path || out_cap < sizeof(SYSTEM_BROWSER_ELF_PATH)) return -1;
  if (system_browser_store_ensure_provisioned() != 0) return -1;

  prev = session_active();
  session_set_active(NULL);
  win_phys = pmm_alloc_pages(SBS_WINDOW_PAGES);
  if (!win_phys) {
    session_set_active(prev);
    return -1;
  }
  win = (uint8_t *)(uintptr_t)win_phys;
  rc = (sbs_read_vfs_manifest(&m) == 0 &&
        pkg_stream_verify_file(&g_sbs_io, SYSTEM_BROWSER_ELF_PATH, m.elf_size,
                               m.elf_sha256, win,
                               PKG_STREAM_WINDOW_BYTES) == PKG_STREAM_OK)
           ? 0
           : -1;
  pmm_free_pages(win_phys, SBS_WINDOW_PAGES);
  session_set_active(prev);

  if (rc != 0) {
    sbs_dbg("[capybrowser] FAIL: launch verification failed; no fallback\n");
    return -1;
  }
  sbs_copy_str(out_path, out_cap, SYSTEM_BROWSER_ELF_PATH);
  sbs_dbg("[capybrowser] source=disk path=/system/bin/capybrowser.elf version=");
  sbs_dbg(m.version);
  sbs_dbg(" sha256=");
  sbs_dbg(m.elf_sha256);
  sbs_dbg("\n");
  return 0;
}

int system_browser_store_load_into_process(struct process *proc,
                                           void (*progress)(void)) {
  extern int elf_load_from_file_argv(struct process *proc, const char *path,
                                     const char *const *argv, size_t argc,
                                     const char *const *envp, size_t envc);
  const char *bargv[1] = {SYSTEM_BROWSER_ELF_PATH};
  int rc;
  if (!proc) return -1;
  if (progress) progress();
  rc = elf_load_from_file_argv(proc, SYSTEM_BROWSER_ELF_PATH, bargv, 1u,
                               NULL, 0u);
  if (progress) progress();
  return rc;
}

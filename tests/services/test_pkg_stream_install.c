/* T04 (P04, Etapa 16B) — Streaming package/asset install, Ed25519 + SHA-256,
 * resume, ENOSPC cleanup, downgrade rejection, A/B rollback, and >128 MiB +
 * 1 GiB constant-64-KiB-window verification (ASan/UBSan + LeakSanitizer). */
#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "security/ed25519.h"
#include "security/sha256.h"
#include "services/pkg_stream_install.h"

struct posix_io_ctx {
  uint64_t fake_free_bytes;
  int use_fake_free;
};

static int p_stat(void *ctx, const char *path, uint64_t *out_size) {
  struct stat st;
  (void)ctx;
  if (stat(path, &st) != 0) return -1;
  *out_size = (uint64_t)st.st_size;
  return 0;
}
static int p_free(void *ctx, const char *dir, uint64_t *out_free) {
  struct posix_io_ctx *pc = (struct posix_io_ctx *)ctx;
  (void)dir;
  if (pc->use_fake_free) {
    *out_free = pc->fake_free_bytes;
    return 0;
  }
  *out_free = 2ULL * 1024ULL * 1024ULL * 1024ULL;
  return 0;
}
static void *p_open_r(void *ctx, const char *path) {
  (void)ctx;
  return fopen(path, "rb");
}
static void *p_open_w(void *ctx, const char *path, int trunc) {
  FILE *fp;
  (void)ctx;
  if (trunc) return fopen(path, "wb");
  fp = fopen(path, "r+b");
  if (!fp) fp = fopen(path, "wb");
  return fp;
}
static long p_read(void *ctx, void *h, void *buf, size_t len) {
  (void)ctx;
  return (long)fread(buf, 1u, len, (FILE *)h);
}
static long p_write(void *ctx, void *h, const void *buf, size_t len) {
  (void)ctx;
  return (long)fwrite(buf, 1u, len, (FILE *)h);
}
static int p_seek(void *ctx, void *h, uint64_t off) {
  (void)ctx;
  return fseeko((FILE *)h, (off_t)off, SEEK_SET);
}
static int p_fsync(void *ctx, void *h) {
  (void)ctx;
  if (fflush((FILE *)h) != 0) return -1;
  return fsync(fileno((FILE *)h));
}
static void p_close(void *ctx, void *h) {
  (void)ctx;
  fclose((FILE *)h);
}
static int p_rename(void *ctx, const char *a, const char *b) {
  (void)ctx;
  return rename(a, b);
}
static int p_remove(void *ctx, const char *p) {
  (void)ctx;
  if (unlink(p) == 0) return 0;
  return access(p, F_OK) != 0 ? 0 : -1;
}

struct pattern_src {
  uint64_t total;
  uint8_t seed;
  int corrupt_at_end;
};

static long pat_read(void *ctx, uint64_t off, void *buf, size_t len) {
  struct pattern_src *ps = (struct pattern_src *)ctx;
  uint8_t *dst = (uint8_t *)buf;
  size_t i;
  if (off >= ps->total) return 0;
  if ((uint64_t)len > ps->total - off) len = (size_t)(ps->total - off);
  /* Fill quickly in 64-bit aligned blocks; still deterministic per byte. */
  for (i = 0u; i < len; ++i) {
    uint64_t pos = off + (uint64_t)i;
    dst[i] = (uint8_t)(((pos >> 12) ^ (pos * 31ULL) ^ ps->seed) & 0xFFu);
  }
  if (ps->corrupt_at_end && off + len == ps->total && len > 0u) {
    dst[len - 1u] ^= 0x01u;
  }
  return (long)len;
}

static void to_hex(const uint8_t d[32], char out[65]) {
  static const char h[] = "0123456789abcdef";
  size_t i;
  for (i = 0u; i < 32u; ++i) {
    out[i * 2u] = h[(d[i] >> 4) & 0xFu];
    out[i * 2u + 1u] = h[d[i] & 0xFu];
  }
  out[64] = '\0';
}

static void make_signed_manifest(struct pkg_stream_manifest *m,
                                 const char *ver, uint64_t size, uint8_t seed,
                                 const uint8_t pub[32], const uint8_t priv[64],
                                 uint8_t *win) {
  struct pattern_src ps = {size, seed, 0};
  struct sha256_ctx sha;
  uint8_t digest[32];
  uint64_t off = 0ULL;
  char desc[512];
  size_t desc_len = 0u;

  memset(m, 0, sizeof(*m));
  strcpy(m->name, "org.capyos.browser.elf");
  strcpy(m->version, ver);
  strcpy(m->payload_url, "https://local.capyos.invalid/capybrowser.elf");
  m->size_bytes = size;
  sha256_init(&sha);
  while (off < size) {
    size_t want = PKG_STREAM_WINDOW_BYTES;
    long r;
    if ((uint64_t)want > size - off) want = (size_t)(size - off);
    r = pat_read(&ps, off, win, want);
    sha256_update(&sha, win, (size_t)r);
    off += (uint64_t)r;
  }
  sha256_final(&sha, digest);
  to_hex(digest, m->sha256_hex);
  pkg_stream_format_descriptor(m, desc, sizeof(desc), &desc_len);
  ed25519_sign(m->signature, (const uint8_t *)desc, desc_len, pub, priv);
  m->has_signature = 1;
}

static int run_large_sink_test(uint64_t size, const uint8_t pub[32],
                               const uint8_t priv[64], uint8_t *win) {
  /* Streams 130 MiB or 1 GiB through a disposable temp file via the exact
   * pkg_stream_install + pkg_stream_verify_file 64 KiB window path, then
   * unlinks immediately so disk stays clean. */
  char dst[] = "/tmp/capy-t04-dst";
  char stg[] = "/tmp/capy-t04-dst.staging";
  char bak[] = "/tmp/capy-t04-dst.prev";
  char man[] = "/tmp/capy-t04-man.cfg";
  struct posix_io_ctx pc = {size + 1024ULL * 1024ULL, 1};
  struct pkg_stream_io io = {&pc, p_stat, p_free, p_open_r, p_open_w, p_read,
                             p_write, p_seek, p_fsync, p_close, p_rename, p_remove};
  struct pkg_stream_manifest m;
  struct pattern_src ps = {size, 0x5Au, 0};
  struct pkg_stream_source src = {&ps, size, pat_read};
  struct pkg_stream_install_opts opts;
  int rc;

  unlink(dst);
  unlink(stg);
  unlink(bak);
  unlink(man);
  make_signed_manifest(&m, "1.0.0", size, 0x5Au, pub, priv, win);
  memset(&opts, 0, sizeof(opts));
  opts.dest_path = dst;
  opts.staging_path = stg;
  opts.backup_path = bak;
  opts.active_manifest_path = man;
  opts.space_dir_path = "/tmp";
  opts.trusted_pubkey = pub;
  opts.require_signature = 1;

  rc = pkg_stream_install(&io, &src, &m, &opts, win, PKG_STREAM_WINDOW_BYTES);
  if (rc == PKG_STREAM_OK) {
    rc = pkg_stream_verify_file(&io, dst, size, m.sha256_hex, win,
                                PKG_STREAM_WINDOW_BYTES);
  }
  unlink(dst);
  unlink(stg);
  unlink(bak);
  unlink(man);
  return rc == PKG_STREAM_OK ? 0 : 1;
}

int main(void) {
  char dst[] = "/tmp/capy-t04-unit-dst";
  char stg[] = "/tmp/capy-t04-unit-dst.staging";
  char bak[] = "/tmp/capy-t04-unit-dst.prev";
  char man[] = "/tmp/capy-t04-unit-man.cfg";
  struct posix_io_ctx pc = {0ULL, 0};
  struct pkg_stream_io io = {&pc, p_stat, p_free, p_open_r, p_open_w, p_read,
                             p_write, p_seek, p_fsync, p_close, p_rename, p_remove};
  uint8_t seed[32], pub[32], priv[64];
  uint8_t *win = (uint8_t *)malloc(PKG_STREAM_WINDOW_BYTES);
  struct pkg_stream_manifest m1, m2, m_bad;
  struct pattern_src ps;
  struct pkg_stream_source src;
  struct pkg_stream_install_opts opts;
  uint64_t sz = 0ULL;
  int f = 0;

  if (!win) return 1;
  memset(seed, 0x42, sizeof(seed));
  ed25519_create_keypair(pub, priv, seed);
  unlink(dst); unlink(stg); unlink(bak); unlink(man);

  /* 1. Clean install (256 KiB). */
  make_signed_manifest(&m1, "1.0.0", 262144ULL, 0x11u, pub, priv, win);
  ps = (struct pattern_src){262144ULL, 0x11u, 0};
  src = (struct pkg_stream_source){&ps, 262144ULL, pat_read};
  memset(&opts, 0, sizeof(opts));
  opts.dest_path = dst; opts.staging_path = stg; opts.backup_path = bak;
  opts.active_manifest_path = man; opts.space_dir_path = "/tmp";
  opts.trusted_pubkey = pub; opts.require_signature = 1;
  if (pkg_stream_install(&io, &src, &m1, &opts, win, PKG_STREAM_WINDOW_BYTES) != 0) f++;
  if (pkg_stream_verify_file(&io, dst, m1.size_bytes, m1.sha256_hex, win, PKG_STREAM_WINDOW_BYTES) != 0) f++;

  /* 2. Upgrade 1.0.0 -> 1.1.0. */
  make_signed_manifest(&m2, "1.1.0", 393216ULL, 0x22u, pub, priv, win);
  ps = (struct pattern_src){393216ULL, 0x22u, 0};
  src = (struct pkg_stream_source){&ps, 393216ULL, pat_read};
  opts.current_version = "1.0.0";
  if (pkg_stream_install(&io, &src, &m2, &opts, win, PKG_STREAM_WINDOW_BYTES) != 0) f++;
  if (pkg_stream_verify_file(&io, dst, m2.size_bytes, m2.sha256_hex, win, PKG_STREAM_WINDOW_BYTES) != 0) f++;

  /* 3. Downgrade rejected, active v1.1.0 intact. */
  ps = (struct pattern_src){262144ULL, 0x11u, 0};
  src = (struct pkg_stream_source){&ps, 262144ULL, pat_read};
  opts.current_version = "1.1.0";
  if (pkg_stream_install(&io, &src, &m1, &opts, win, PKG_STREAM_WINDOW_BYTES) != PKG_STREAM_ERR_DOWNGRADE) f++;
  if (pkg_stream_verify_file(&io, dst, m2.size_bytes, m2.sha256_hex, win, PKG_STREAM_WINDOW_BYTES) != 0) f++;

  /* 4. Bad Ed25519 signature rejected. */
  m_bad = m2; strcpy(m_bad.version, "1.2.0");
  m_bad.signature[0] ^= 0xFFu;
  ps = (struct pattern_src){393216ULL, 0x22u, 0};
  src = (struct pkg_stream_source){&ps, 393216ULL, pat_read};
  if (pkg_stream_install(&io, &src, &m_bad, &opts, win, PKG_STREAM_WINDOW_BYTES) != PKG_STREAM_ERR_SIG) f++;

  /* 5. Corrupt SHA-256 (1-bit flip in final chunk) cleans staging, keeps v1.1.0. */
  make_signed_manifest(&m_bad, "1.2.0", 393216ULL, 0x33u, pub, priv, win);
  ps = (struct pattern_src){393216ULL, 0x33u, 1};
  src = (struct pkg_stream_source){&ps, 393216ULL, pat_read};
  if (pkg_stream_install(&io, &src, &m_bad, &opts, win, PKG_STREAM_WINDOW_BYTES) != PKG_STREAM_ERR_INTEGRITY) f++;
  if (p_stat(&pc, stg, &sz) == 0) f++;
  if (pkg_stream_verify_file(&io, dst, m2.size_bytes, m2.sha256_hex, win, PKG_STREAM_WINDOW_BYTES) != 0) f++;

  /* 6. ENOSPC rejected, staging absent, v1.1.0 intact. */
  pc.use_fake_free = 1; pc.fake_free_bytes = 1024ULL;
  ps = (struct pattern_src){393216ULL, 0x33u, 0};
  src = (struct pkg_stream_source){&ps, 393216ULL, pat_read};
  if (pkg_stream_install(&io, &src, &m_bad, &opts, win, PKG_STREAM_WINDOW_BYTES) != PKG_STREAM_ERR_NOSPC) f++;
  if (pkg_stream_verify_file(&io, dst, m2.size_bytes, m2.sha256_hex, win, PKG_STREAM_WINDOW_BYTES) != 0) f++;
  pc.use_fake_free = 0;

  /* 7. Fault before slot swap & fault after slot swap -> automatic A/B rollback. */
  opts.fail_hook = 1;
  if (pkg_stream_install(&io, &src, &m_bad, &opts, win, PKG_STREAM_WINDOW_BYTES) != PKG_STREAM_ERR_IO) f++;
  if (pkg_stream_verify_file(&io, dst, m2.size_bytes, m2.sha256_hex, win, PKG_STREAM_WINDOW_BYTES) != 0) f++;
  opts.fail_hook = 2;
  if (pkg_stream_install(&io, &src, &m_bad, &opts, win, PKG_STREAM_WINDOW_BYTES) != PKG_STREAM_ERR_IO) f++;
  if (pkg_stream_verify_file(&io, dst, m2.size_bytes, m2.sha256_hex, win, PKG_STREAM_WINDOW_BYTES) != 0) f++;
  opts.fail_hook = 0;

  /* 8. Resume from partial staging (first 128 KiB pre-written). */
  {
    FILE *fp = fopen(stg, "wb");
    if (!fp) { f++; }
    else {
      size_t off = 0u;
      while (off < 131072u) {
        size_t take = PKG_STREAM_WINDOW_BYTES;
        if (take > 131072u - off) take = 131072u - off;
        pat_read(&ps, off, win, take);
        fwrite(win, 1u, take, fp);
        off += take;
      }
      fclose(fp);
    }
    opts.resume_offset = 131072ULL;
    if (pkg_stream_install(&io, &src, &m_bad, &opts, win, PKG_STREAM_WINDOW_BYTES) != 0) f++;
    if (pkg_stream_verify_file(&io, dst, m_bad.size_bytes, m_bad.sha256_hex, win, PKG_STREAM_WINDOW_BYTES) != 0) f++;
  }

  /* 9. Missing file verification fails closed. */
  if (pkg_stream_verify_file(&io, "/tmp/capy-t04-missing", 10u, m2.sha256_hex,
                             win, PKG_STREAM_WINDOW_BYTES) != PKG_STREAM_ERR_NOTFOUND) f++;

  /* 10. >128 MiB (130 MiB) synthetic package streamed through 64 KiB window. */
  f += run_large_sink_test(130ULL * 1024ULL * 1024ULL, pub, priv, win);

  /* 11. 1 GiB synthetic package streamed through 64 KiB window (disposable). */
  f += run_large_sink_test(1024ULL * 1024ULL * 1024ULL, pub, priv, win);

  unlink(dst); unlink(stg); unlink(bak); unlink(man);
  free(win);
  printf("[test_pkg_stream_install] failures=%d\n", f);
  return f ? 1 : 0;
}

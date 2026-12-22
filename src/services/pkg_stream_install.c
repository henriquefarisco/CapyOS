/* Streaming package/asset installer, incremental SHA-256 + Ed25519 verifier,
 * and atomic A/B committer for P04 (Etapa 16B). Zero hardcoded 64 MiB cap;
 * caller provides a fixed 64 KiB window buffer. */
#include "services/pkg_stream_install.h"

#include "security/ed25519.h"
#include "security/sha256.h"

#include <stddef.h>
#include <stdint.h>

static size_t psi_strlen(const char *s, size_t max_len) {
  size_t n = 0u;
  if (!s) return 0u;
  while (n < max_len && s[n] != '\0') n++;
  return n;
}

static int psi_append(char *out, size_t cap, size_t *pos, const char *s) {
  size_t i = 0u;
  if (!out || !pos || !s) return -1;
  while (s[i] != '\0') {
    if (*pos + 1u >= cap) return -1;
    out[*pos] = s[i];
    (*pos)++;
    i++;
  }
  out[*pos] = '\0';
  return 0;
}

static int psi_hex_nibble(char c) {
  if (c >= '0' && c <= '9') return (int)(c - '0');
  if (c >= 'a' && c <= 'f') return 10 + (int)(c - 'a');
  if (c >= 'A' && c <= 'F') return 10 + (int)(c - 'A');
  return -1;
}

static void psi_to_hex(const uint8_t in[SHA256_DIGEST_SIZE], char out[65]) {
  static const char k_hex[] = "0123456789abcdef";
  size_t i;
  for (i = 0u; i < SHA256_DIGEST_SIZE; ++i) {
    out[i * 2u] = k_hex[(in[i] >> 4) & 0xFu];
    out[i * 2u + 1u] = k_hex[in[i] & 0xFu];
  }
  out[64] = '\0';
}

static int psi_sha256_eq_hex(const uint8_t digest[SHA256_DIGEST_SIZE],
                             const char *hex) {
  size_t i;
  uint8_t diff = 0u;
  if (!hex || psi_strlen(hex, 66u) != PKG_STREAM_SHA256_HEX) return 0;
  for (i = 0u; i < SHA256_DIGEST_SIZE; ++i) {
    int hi = psi_hex_nibble(hex[i * 2u]);
    int lo = psi_hex_nibble(hex[i * 2u + 1u]);
    if (hi < 0 || lo < 0) return 0;
    diff |= (uint8_t)(digest[i] ^ (uint8_t)((hi << 4) | lo));
  }
  return diff == 0u;
}

static int psi_parse_part(const char **cursor, uint64_t *out) {
  const char *p = *cursor;
  uint64_t v = 0ULL;
  int digits = 0;
  while (*p >= '0' && *p <= '9') {
    uint64_t d = (uint64_t)(*p - '0');
    if (v > (UINT64_MAX - d) / 10ULL) return -1;
    v = v * 10ULL + d;
    p++;
    digits++;
  }
  if (digits == 0) return -1;
  *cursor = p;
  *out = v;
  return 0;
}

int pkg_stream_version_cmp(const char *a, const char *b) {
  const char *pa = a;
  const char *pb = b;
  int part;
  if (!a || !b || a[0] == '\0' || b[0] == '\0') return -2;
  for (part = 0; part < 3; ++part) {
    uint64_t va = 0ULL;
    uint64_t vb = 0ULL;
    if (psi_parse_part(&pa, &va) != 0 || psi_parse_part(&pb, &vb) != 0) {
      return -2;
    }
    if (va < vb) return -1;
    if (va > vb) return 1;
    if (part < 2) {
      if (*pa != '.' || *pb != '.') return -2;
      pa++;
      pb++;
    }
  }
  if (*pa != '\0' || *pb != '\0') return -2;
  return 0;
}

int pkg_stream_format_descriptor(const struct pkg_stream_manifest *m,
                                 char *out, size_t out_cap, size_t *out_len) {
  size_t pos = 0u;
  if (!m || !out || out_cap < 32u) return PKG_STREAM_ERR_INVAL;
  out[0] = '\0';
  if (psi_append(out, out_cap, &pos, "name=") != 0 ||
      psi_append(out, out_cap, &pos, m->name) != 0 ||
      psi_append(out, out_cap, &pos, "|version=") != 0 ||
      psi_append(out, out_cap, &pos, m->version) != 0 ||
      psi_append(out, out_cap, &pos, "|payload_sha256=") != 0 ||
      psi_append(out, out_cap, &pos, m->sha256_hex) != 0 ||
      psi_append(out, out_cap, &pos, "|payload_url=") != 0 ||
      psi_append(out, out_cap, &pos, m->payload_url) != 0 ||
      psi_append(out, out_cap, &pos, "\n") != 0) {
    return PKG_STREAM_ERR_INVAL;
  }
  if (out_len) *out_len = pos;
  return PKG_STREAM_OK;
}

static int psi_write_all(const struct pkg_stream_io *io, void *h,
                         const uint8_t *buf, size_t len) {
  size_t done = 0u;
  while (done < len) {
    long w = io->write(io->ctx, h, buf + done, len - done);
    if (w <= 0 || (size_t)w > len - done) return PKG_STREAM_ERR_IO;
    done += (size_t)w;
  }
  return PKG_STREAM_OK;
}

static int psi_hash_existing(const struct pkg_stream_io *io, const char *path,
                             uint64_t limit, struct sha256_ctx *sha,
                             uint8_t *win, size_t win_cap, uint64_t *out_read) {
  void *rh = io->open_read(io->ctx, path);
  uint64_t done = 0ULL;
  if (!rh) return PKG_STREAM_ERR_NOTFOUND;
  while (done < limit) {
    size_t want = win_cap;
    long r;
    if ((uint64_t)want > limit - done) want = (size_t)(limit - done);
    r = io->read(io->ctx, rh, win, want);
    if (r <= 0 || (size_t)r > want) {
      io->close(io->ctx, rh);
      return PKG_STREAM_ERR_IO;
    }
    sha256_update(sha, win, (size_t)r);
    done += (uint64_t)r;
  }
  io->close(io->ctx, rh);
  if (out_read) *out_read = done;
  return PKG_STREAM_OK;
}

int pkg_stream_verify_file(
    const struct pkg_stream_io *io, const char *path, uint64_t expected_size,
    const char expected_sha256_hex[PKG_STREAM_SHA256_HEX + 1u],
    uint8_t *window_buf, size_t window_cap) {
  uint64_t actual = 0ULL;
  uint64_t hashed = 0ULL;
  struct sha256_ctx sha;
  uint8_t digest[SHA256_DIGEST_SIZE];
  int rc;
  if (!io || !io->stat_size || !io->open_read || !io->read || !io->close ||
      !path || !expected_sha256_hex || !window_buf || window_cap == 0u) {
    return PKG_STREAM_ERR_INVAL;
  }
  if (io->stat_size(io->ctx, path, &actual) != 0) {
    return PKG_STREAM_ERR_NOTFOUND;
  }
  if (actual != expected_size) return PKG_STREAM_ERR_INTEGRITY;
  sha256_init(&sha);
  rc = psi_hash_existing(io, path, actual, &sha, window_buf, window_cap, &hashed);
  if (rc != PKG_STREAM_OK || hashed != actual) {
    sha256_clear(&sha);
    return rc == PKG_STREAM_OK ? PKG_STREAM_ERR_IO : rc;
  }
  sha256_final(&sha, digest);
  sha256_clear(&sha);
  return psi_sha256_eq_hex(digest, expected_sha256_hex)
             ? PKG_STREAM_OK
             : PKG_STREAM_ERR_INTEGRITY;
}

int pkg_stream_rollback(const struct pkg_stream_io *io, const char *dest_path,
                        const char *staging_path, const char *backup_path) {
  uint64_t bak_sz = 0ULL;
  if (!io || !io->rename || !io->remove || !dest_path) {
    return PKG_STREAM_ERR_INVAL;
  }
  if (staging_path) (void)io->remove(io->ctx, staging_path);
  if (backup_path && io->stat_size &&
      io->stat_size(io->ctx, backup_path, &bak_sz) == 0) {
    return io->rename(io->ctx, backup_path, dest_path) == 0
               ? PKG_STREAM_OK
               : PKG_STREAM_ERR_IO;
  }
  return PKG_STREAM_OK;
}

static int psi_write_active_manifest(const struct pkg_stream_io *io,
                                     const char *path,
                                     const struct pkg_stream_manifest *m,
                                     const uint8_t digest[SHA256_DIGEST_SIZE]) {
  char buf[512];
  char hex[65];
  size_t pos = 0u;
  void *wh;
  int rc;
  if (!path) return PKG_STREAM_OK;
  psi_to_hex(digest, hex);
  buf[0] = '\0';
  if (psi_append(buf, sizeof(buf), &pos, "name=") != 0 ||
      psi_append(buf, sizeof(buf), &pos, m->name) != 0 ||
      psi_append(buf, sizeof(buf), &pos, "\nversion=") != 0 ||
      psi_append(buf, sizeof(buf), &pos, m->version) != 0 ||
      psi_append(buf, sizeof(buf), &pos, "\nsha256=") != 0 ||
      psi_append(buf, sizeof(buf), &pos, hex) != 0 ||
      psi_append(buf, sizeof(buf), &pos, "\n") != 0) {
    return PKG_STREAM_ERR_INVAL;
  }
  wh = io->open_write(io->ctx, path, 1);
  if (!wh) return PKG_STREAM_ERR_IO;
  rc = psi_write_all(io, wh, (const uint8_t *)buf, pos);
  if (rc == PKG_STREAM_OK && io->fsync && io->fsync(io->ctx, wh) != 0) {
    rc = PKG_STREAM_ERR_IO;
  }
  io->close(io->ctx, wh);
  return rc;
}

int pkg_stream_install(const struct pkg_stream_io *io,
                       const struct pkg_stream_source *src,
                       const struct pkg_stream_manifest *manifest,
                       const struct pkg_stream_install_opts *opts,
                       uint8_t *window_buf, size_t window_cap) {
  struct sha256_ctx sha;
  uint8_t digest[SHA256_DIGEST_SIZE];
  uint64_t offset = 0ULL;
  uint64_t existing_sz = 0ULL;
  int had_dest = 0;
  void *wh = NULL;
  int rc = PKG_STREAM_OK;

  if (!io || !io->stat_size || !io->open_read || !io->open_write || !io->read ||
      !io->write || !io->close || !io->rename || !io->remove || !src ||
      !src->read_at || !manifest || !opts || !opts->dest_path ||
      !opts->staging_path || !window_buf || window_cap == 0u) {
    return PKG_STREAM_ERR_INVAL;
  }
  if (manifest->size_bytes == 0ULL || src->total_size != manifest->size_bytes) {
    return PKG_STREAM_ERR_INTEGRITY;
  }
  if (opts->current_version && opts->current_version[0] != '\0' &&
      !opts->allow_downgrade) {
    int cmp = pkg_stream_version_cmp(manifest->version, opts->current_version);
    if (cmp == -2) return PKG_STREAM_ERR_INVAL;
    if (cmp < 0) return PKG_STREAM_ERR_DOWNGRADE;
  }
  if (opts->require_signature) {
    char desc[512];
    size_t desc_len = 0u;
    if (!manifest->has_signature || !opts->trusted_pubkey) {
      return PKG_STREAM_ERR_SIG;
    }
    rc = pkg_stream_format_descriptor(manifest, desc, sizeof(desc), &desc_len);
    if (rc != PKG_STREAM_OK) return PKG_STREAM_ERR_SIG;
    if (ed25519_verify(manifest->signature, (const uint8_t *)desc, desc_len,
                       opts->trusted_pubkey) != 0) {
      return PKG_STREAM_ERR_SIG;
    }
  }
  if (io->free_bytes && opts->space_dir_path) {
    uint64_t free_b = 0ULL;
    uint64_t need = manifest->size_bytes;
    if (opts->resume_offset < need) need -= opts->resume_offset;
    if (io->free_bytes(io->ctx, opts->space_dir_path, &free_b) != 0 ||
        free_b < need) {
      (void)io->remove(io->ctx, opts->staging_path);
      return PKG_STREAM_ERR_NOSPC;
    }
  }

  sha256_init(&sha);
  if (opts->resume_offset > 0ULL && opts->resume_offset <= manifest->size_bytes) {
    uint64_t stg_sz = 0ULL;
    if (io->stat_size(io->ctx, opts->staging_path, &stg_sz) == 0 &&
        stg_sz >= opts->resume_offset) {
      uint64_t hashed = 0ULL;
      if (psi_hash_existing(io, opts->staging_path, opts->resume_offset, &sha,
                            window_buf, window_cap, &hashed) == PKG_STREAM_OK &&
          hashed == opts->resume_offset) {
        offset = opts->resume_offset;
      } else {
        sha256_clear(&sha);
        sha256_init(&sha);
        offset = 0ULL;
      }
    }
  }

  wh = io->open_write(io->ctx, opts->staging_path, offset == 0ULL ? 1 : 0);
  if (!wh) {
    sha256_clear(&sha);
    return PKG_STREAM_ERR_IO;
  }
  if (offset > 0ULL && io->seek && io->seek(io->ctx, wh, offset) != 0) {
    io->close(io->ctx, wh);
    sha256_clear(&sha);
    (void)io->remove(io->ctx, opts->staging_path);
    return PKG_STREAM_ERR_IO;
  }

  while (offset < manifest->size_bytes) {
    size_t want = window_cap;
    long r;
    if ((uint64_t)want > manifest->size_bytes - offset) {
      want = (size_t)(manifest->size_bytes - offset);
    }
    r = src->read_at(src->ctx, offset, window_buf, want);
    if (r <= 0 || (size_t)r > want) {
      rc = PKG_STREAM_ERR_IO;
      goto fail_staging;
    }
    sha256_update(&sha, window_buf, (size_t)r);
    rc = psi_write_all(io, wh, window_buf, (size_t)r);
    if (rc != PKG_STREAM_OK) goto fail_staging;
    offset += (uint64_t)r;
  }
  if (io->fsync && io->fsync(io->ctx, wh) != 0) {
    rc = PKG_STREAM_ERR_IO;
    goto fail_staging;
  }
  io->close(io->ctx, wh);
  wh = NULL;

  sha256_final(&sha, digest);
  sha256_clear(&sha);
  if (!psi_sha256_eq_hex(digest, manifest->sha256_hex)) {
    (void)io->remove(io->ctx, opts->staging_path);
    return PKG_STREAM_ERR_INTEGRITY;
  }
  if (opts->fail_hook == 1) {
    (void)io->remove(io->ctx, opts->staging_path);
    return PKG_STREAM_ERR_IO;
  }

  had_dest = io->stat_size(io->ctx, opts->dest_path, &existing_sz) == 0;
  if (had_dest && opts->backup_path) {
    (void)io->remove(io->ctx, opts->backup_path);
    if (io->rename(io->ctx, opts->dest_path, opts->backup_path) != 0) {
      (void)io->remove(io->ctx, opts->staging_path);
      return PKG_STREAM_ERR_IO;
    }
  }
  if (io->rename(io->ctx, opts->staging_path, opts->dest_path) != 0) {
    if (had_dest && opts->backup_path) {
      (void)io->rename(io->ctx, opts->backup_path, opts->dest_path);
    }
    (void)io->remove(io->ctx, opts->staging_path);
    return PKG_STREAM_ERR_IO;
  }
  if (opts->fail_hook == 2 ||
      psi_write_active_manifest(io, opts->active_manifest_path, manifest,
                                digest) != PKG_STREAM_OK) {
    (void)pkg_stream_rollback(io, opts->dest_path, opts->staging_path,
                              had_dest ? opts->backup_path : NULL);
    return PKG_STREAM_ERR_IO;
  }
  if (had_dest && opts->backup_path) {
    (void)io->remove(io->ctx, opts->backup_path);
  }
  return PKG_STREAM_OK;

fail_staging:
  if (wh) io->close(io->ctx, wh);
  sha256_clear(&sha);
  (void)io->remove(io->ctx, opts->staging_path);
  return rc;
}

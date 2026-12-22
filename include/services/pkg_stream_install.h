#ifndef SERVICES_PKG_STREAM_INSTALL_H
#define SERVICES_PKG_STREAM_INSTALL_H

#include <stddef.h>
#include <stdint.h>

/* Streaming package/asset staging, verification, and atomic A/B commit for P04
 * (Etapa 16B). Uses a fixed 64 KiB transfer window so 1 MiB, 130 MiB, and 1 GiB
 * payloads share O(1) RAM with zero hardcoded 64 MiB buffer cap. */

#define PKG_STREAM_WINDOW_BYTES 65536u
#define PKG_STREAM_PATH_MAX     160u
#define PKG_STREAM_NAME_MAX     64u
#define PKG_STREAM_VER_MAX      32u
#define PKG_STREAM_URL_MAX      160u
#define PKG_STREAM_SHA256_HEX   64u
#define PKG_STREAM_SIG_BYTES    64u
#define PKG_STREAM_PUBKEY_BYTES 32u

#define PKG_STREAM_OK            0
#define PKG_STREAM_ERR_INVAL    (-22)
#define PKG_STREAM_ERR_IO       (-5)
#define PKG_STREAM_ERR_NOSPC    (-28)
#define PKG_STREAM_ERR_INTEGRITY (-74)
#define PKG_STREAM_ERR_SIG      (-13)
#define PKG_STREAM_ERR_DOWNGRADE (-17)
#define PKG_STREAM_ERR_NOTFOUND (-2)
#define PKG_STREAM_ERR_NOMEM    (-12)

struct pkg_stream_io {
  void *ctx;
  /* Returns 0 and sets *out_size on success; nonzero if missing/error. */
  int (*stat_size)(void *ctx, const char *path, uint64_t *out_size);
  /* Optional free-space query. When NULL, free-space preflight is skipped. */
  int (*free_bytes)(void *ctx, const char *dir_path, uint64_t *out_free);
  void *(*open_read)(void *ctx, const char *path);
  /* create_trunc=1 truncates/creates; create_trunc=0 opens for append/resume. */
  void *(*open_write)(void *ctx, const char *path, int create_trunc);
  long (*read)(void *ctx, void *handle, void *buf, size_t len);
  long (*write)(void *ctx, void *handle, const void *buf, size_t len);
  int (*seek)(void *ctx, void *handle, uint64_t offset);
  int (*fsync)(void *ctx, void *handle);
  void (*close)(void *ctx, void *handle);
  int (*rename)(void *ctx, const char *src, const char *dst);
  /* Removing an absent file should return 0. */
  int (*remove)(void *ctx, const char *path);
};

struct pkg_stream_source {
  void *ctx;
  uint64_t total_size;
  /* Reads up to `len` bytes starting at `offset` (>0, 0 EOF, <0 error). */
  long (*read_at)(void *ctx, uint64_t offset, void *buf, size_t len);
};

struct pkg_stream_manifest {
  char name[PKG_STREAM_NAME_MAX];
  char version[PKG_STREAM_VER_MAX];
  char payload_url[PKG_STREAM_URL_MAX];
  char sha256_hex[PKG_STREAM_SHA256_HEX + 1u];
  uint64_t size_bytes;
  int has_signature;
  uint8_t signature[PKG_STREAM_SIG_BYTES];
};

struct pkg_stream_install_opts {
  const char *dest_path;
  const char *staging_path;
  const char *backup_path;
  const char *active_manifest_path;
  const char *space_dir_path;
  const char *current_version;
  const uint8_t *trusted_pubkey; /* ED25519 32 B; NULL iff !require_signature */
  int require_signature;
  int allow_downgrade;
  uint64_t resume_offset;
  /* Optional fault-injection seam for tests: 0=none, 1=before swap, 2=after swap */
  int fail_hook;
};

/* Formats canonical signed descriptor matching services/capypkg.h:
 * name=<N>|version=<V>|payload_sha256=<H>|payload_url=<U>\n */
int pkg_stream_format_descriptor(const struct pkg_stream_manifest *m,
                                 char *out, size_t out_cap, size_t *out_len);

/* Compares dotted numeric versions MAJOR.MINOR.PATCH. Returns -1/0/+1 or -2. */
int pkg_stream_version_cmp(const char *a, const char *b);

/* Stages payload with optional resume offset, hashes incrementally with SHA-256,
 * checks exact size, signature, and version, then atomically commits A/B. */
int pkg_stream_install(const struct pkg_stream_io *io,
                       const struct pkg_stream_source *src,
                       const struct pkg_stream_manifest *manifest,
                       const struct pkg_stream_install_opts *opts,
                       uint8_t *window_buf, size_t window_cap);

/* Verifies an installed file on disk using the caller-provided 64 KiB window. */
int pkg_stream_verify_file(const struct pkg_stream_io *io, const char *path,
                           uint64_t expected_size,
                           const char expected_sha256_hex[PKG_STREAM_SHA256_HEX + 1u],
                           uint8_t *window_buf, size_t window_cap);

/* Restores backup_path -> dest_path and deletes staging_path. */
int pkg_stream_rollback(const struct pkg_stream_io *io,
                        const char *dest_path,
                        const char *staging_path,
                        const char *backup_path);

#endif /* SERVICES_PKG_STREAM_INSTALL_H */

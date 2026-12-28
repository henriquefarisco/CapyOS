/*
 * userland/lib/capylibc-tls/capy_tls13_internal.h
 *
 * Wave 9a: Minimal pure C11 freestanding TLS 1.3 (RFC 8446) client state
 * built strictly over existing BearSSL constant-time primitives and
 * br_x509_minimal_context. Lives inside struct capy_tls_context (.bss).
 */
#ifndef CAPYLIBC_TLS_CAPY_TLS13_INTERNAL_H
#define CAPYLIBC_TLS_CAPY_TLS13_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

#include "bearssl.h"

#define CAPY_T13_OK             0
#define CAPY_T13_FALLBACK_TLS12 1
#define CAPY_T13_ERR_INVAL      (-1)
#define CAPY_T13_ERR_IO         (-2)
#define CAPY_T13_ERR_PROTO      (-3)
#define CAPY_T13_ERR_CERT       (-4)
#define CAPY_T13_ERR_SIG        (-5)
#define CAPY_T13_ERR_ALERT      (-6)
#define CAPY_T13_ERR_DOWNGRADE  (-7)

#define CAPY_T13_CS_AES_128_GCM_SHA256 0x1301u
#define CAPY_T13_CS_AES_256_GCM_SHA384 0x1302u
#define CAPY_T13_CS_CHACHA20_POLY1305  0x1303u

#define CAPY_T13_GRP_SECP256R1 0x0017u
#define CAPY_T13_GRP_X25519    0x001Du

#define CAPY_T13_CT_CCS       20u
#define CAPY_T13_CT_ALERT     21u
#define CAPY_T13_CT_HANDSHAKE 22u
#define CAPY_T13_CT_APPDATA   23u

#define CAPY_T13_HS_CLIENT_HELLO       1u
#define CAPY_T13_HS_SERVER_HELLO       2u
#define CAPY_T13_HS_NEW_SESSION_TICKET 4u
#define CAPY_T13_HS_ENCRYPTED_EXT      8u
#define CAPY_T13_HS_CERTIFICATE        11u
#define CAPY_T13_HS_CERT_REQUEST       13u
#define CAPY_T13_HS_CERT_VERIFY        15u
#define CAPY_T13_HS_FINISHED           20u
#define CAPY_T13_HS_KEY_UPDATE         24u

#define CAPY_T13_MAX_HASH      48u
#define CAPY_T13_MAX_KEY       32u
#define CAPY_T13_IV_LEN        12u
#define CAPY_T13_TAG_LEN       16u
#define CAPY_T13_MAX_PLAINTEXT 16384u
#define CAPY_T13_MAX_INNER     (CAPY_T13_MAX_PLAINTEXT + 256u)
#define CAPY_T13_RX_SPLIT      16688u /* room for 5B hdr + 16384 + 256 + 16 + pad */

struct capy_t13_traffic {
  uint8_t secret[CAPY_T13_MAX_HASH];
  uint8_t key[CAPY_T13_MAX_KEY];
  uint8_t iv[CAPY_T13_IV_LEN];
  uint64_t seq;
  br_aes_ct64_ctr_keys aes_keys;
  br_gcm_context gcm;
  int active;
};

struct capy_t13_io {
  int (*read)(void *ctx, uint8_t *buf, size_t len);
  int (*write)(void *ctx, const uint8_t *buf, size_t len);
  void *ctx;
};

struct capy_t13_state {
  struct capy_t13_io io;
  uint16_t cipher_suite;
  uint16_t group;
  size_t hash_len;
  size_t key_len;
  const br_hash_class *hash_vtable;
  int is_chacha;
  int handshake_done;
  int peer_closed;
  int fatal_err;

  struct capy_t13_traffic rx;
  struct capy_t13_traffic tx;

  /* Dual transcript hashes (SHA-256 + SHA-384) active until ServerHello picks cipher. */
  br_sha256_context th256;
  br_sha384_context th384;

  /* Handshake staging / app rx buffer (points into bearssl_iobuf — zero extra RAM). */
  uint8_t *rec_buf;     /* [0 .. CAPY_T13_RX_SPLIT - 1] */
  uint8_t *app_buf;     /* [CAPY_T13_RX_SPLIT .. iobuf_len - 1] */
  size_t app_buf_cap;
  size_t app_off;
  size_t app_len;
  uint8_t hs_rem_ct;    /* queued bytes from previous HS record */
  size_t hs_off;
  size_t hs_len;

  /* Negotiated ALPN string & handshake secrets (wiped when handshake ends). */
  char alpn[32];
  uint8_t early_secret[CAPY_T13_MAX_HASH];
  uint8_t hs_secret[CAPY_T13_MAX_HASH];
  uint8_t c_hs_secret[CAPY_T13_MAX_HASH];
  uint8_t s_hs_secret[CAPY_T13_MAX_HASH];
};

/* Helpers */
void capy_t13_zero(void *p, size_t n);
int capy_t13_ct_eq(const uint8_t *a, const uint8_t *b, size_t n);
void capy_t13_put16(uint8_t *p, uint16_t v);
void capy_t13_put24(uint8_t *p, uint32_t v);
uint16_t capy_t13_get16(const uint8_t *p);
uint32_t capy_t13_get24(const uint8_t *p);

/* KDF (capy_tls13_kdf.c) */
int capy_t13_set_cipher(struct capy_t13_state *st, uint16_t cs);
void capy_t13_hkdf_extract(const br_hash_class *hf, const uint8_t *salt,
                           size_t salt_len, const uint8_t *ikm, size_t ikm_len,
                           uint8_t out[CAPY_T13_MAX_HASH]);
void capy_t13_hkdf_expand_label(const br_hash_class *hf,
                                const uint8_t *secret, size_t secret_len,
                                const char *label, const uint8_t *ctx,
                                size_t ctx_len, uint8_t *out, size_t out_len);
void capy_t13_derive_secret(const br_hash_class *hf, const uint8_t *secret,
                            size_t secret_len, const char *label,
                            const uint8_t *tr_hash, size_t tr_len,
                            uint8_t out[CAPY_T13_MAX_HASH]);
void capy_t13_install_keys(struct capy_t13_state *st,
                           struct capy_t13_traffic *tr,
                           const uint8_t *secret);
void capy_t13_schedule_handshake(struct capy_t13_state *st,
                                 const uint8_t *ecdhe, size_t ecdhe_len,
                                 const uint8_t *tr_sh, size_t tr_len);
void capy_t13_schedule_master(struct capy_t13_state *st,
                              const uint8_t *tr_sfin, size_t tr_len);
void capy_t13_compute_finished(const br_hash_class *hf, size_t hlen,
                               const uint8_t *base_secret,
                               const uint8_t *tr_hash,
                               uint8_t out[CAPY_T13_MAX_HASH]);
void capy_t13_ratchet_secret(struct capy_t13_state *st,
                             struct capy_t13_traffic *tr);
void capy_t13_make_nonce(const uint8_t iv[CAPY_T13_IV_LEN], uint64_t seq,
                         uint8_t out[CAPY_T13_IV_LEN]);
void capy_t13_th_init(struct capy_t13_state *st);
void capy_t13_th_update(struct capy_t13_state *st, const uint8_t *data, size_t len);
void capy_t13_th_digest(const struct capy_t13_state *st,
                        uint8_t out[CAPY_T13_MAX_HASH]);

/* Record layer (capy_tls13_rec.c) */
int capy_t13_read_exact(struct capy_t13_state *st, uint8_t *buf, size_t len);
int capy_t13_write_all(struct capy_t13_state *st, const uint8_t *buf, size_t len);
int capy_t13_rec_write_plain(struct capy_t13_state *st, uint8_t ct,
                             const uint8_t *data, size_t len);
int capy_t13_rec_write_enc(struct capy_t13_state *st, uint8_t inner_ct,
                           const uint8_t *data, size_t len);
int capy_t13_rec_read(struct capy_t13_state *st, uint8_t *out_ct,
                      uint8_t *out_buf, size_t out_cap, size_t *out_len);
void capy_t13_send_alert(struct capy_t13_state *st, uint8_t level, uint8_t desc);
int capy_t13_send_app(struct capy_t13_state *st, const void *data, size_t len);
int capy_t13_recv_app(struct capy_t13_state *st, void *buf, size_t len);
int capy_t13_close(struct capy_t13_state *st);

/* Handshake (capy_tls13_hs.c) */
int capy_t13_connect(struct capy_t13_state *st, struct capy_t13_io io,
                     uint8_t *iobuf, size_t iobuf_len,
                     const char *hostname,
                     const char *const *alpn, size_t alpn_count,
                     br_x509_minimal_context *xc,
                     const br_x509_trust_anchor *anchors, size_t anchor_count,
                     uint32_t now_days, uint32_t now_seconds,
                     const uint8_t *entropy, size_t entropy_len);

#endif /* CAPYLIBC_TLS_CAPY_TLS13_INTERNAL_H */

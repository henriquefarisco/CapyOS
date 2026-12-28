/*
 * userland/lib/capylibc-tls/capy_tls13_kdf.c
 *
 * Wave 9a: RFC 8446 §7.1 TLS 1.3 key schedule, HKDF-Expand-Label, nonce XOR,
 * Finished MAC, KeyUpdate ratcheting, and transcript hashing built strictly
 * over BearSSL's br_hkdf_*, br_hmac_*, br_sha256, and br_sha384 primitives.
 */
#include "capy_tls13_internal.h"

void capy_t13_zero(void *p, size_t n) {
  volatile uint8_t *b = (volatile uint8_t *)p;
  if (!b) return;
  while (n-- > 0u) *b++ = 0u;
}

int capy_t13_ct_eq(const uint8_t *a, const uint8_t *b, size_t n) {
  uint8_t diff = 0u;
  size_t i;
  for (i = 0u; i < n; ++i) diff |= (uint8_t)(a[i] ^ b[i]);
  return diff == 0u ? 1 : 0;
}

void capy_t13_put16(uint8_t *p, uint16_t v) {
  p[0] = (uint8_t)(v >> 8);
  p[1] = (uint8_t)(v & 0xFFu);
}

void capy_t13_put24(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)((v >> 16) & 0xFFu);
  p[1] = (uint8_t)((v >> 8) & 0xFFu);
  p[2] = (uint8_t)(v & 0xFFu);
}

uint16_t capy_t13_get16(const uint8_t *p) {
  return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

uint32_t capy_t13_get24(const uint8_t *p) {
  return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
}

static size_t t13_strlen(const char *s) {
  size_t n = 0u;
  while (s && s[n]) n++;
  return n;
}

int capy_t13_set_cipher(struct capy_t13_state *st, uint16_t cs) {
  if (!st) return CAPY_T13_ERR_INVAL;
  if (cs == CAPY_T13_CS_AES_128_GCM_SHA256) {
    st->cipher_suite = cs;
    st->hash_len = 32u;
    st->key_len = 16u;
    st->hash_vtable = &br_sha256_vtable;
    st->is_chacha = 0;
    return CAPY_T13_OK;
  }
  if (cs == CAPY_T13_CS_AES_256_GCM_SHA384) {
    st->cipher_suite = cs;
    st->hash_len = 48u;
    st->key_len = 32u;
    st->hash_vtable = &br_sha384_vtable;
    st->is_chacha = 0;
    return CAPY_T13_OK;
  }
  if (cs == CAPY_T13_CS_CHACHA20_POLY1305) {
    st->cipher_suite = cs;
    st->hash_len = 32u;
    st->key_len = 32u;
    st->hash_vtable = &br_sha256_vtable;
    st->is_chacha = 1;
    return CAPY_T13_OK;
  }
  return CAPY_T13_ERR_PROTO;
}

/* HKDF-Extract(salt, ikm) -> out[hash_len] via BearSSL br_hmac_init/out. */
void capy_t13_hkdf_extract(const br_hash_class *hf, const uint8_t *salt,
                           size_t salt_len, const uint8_t *ikm, size_t ikm_len,
                           uint8_t out[CAPY_T13_MAX_HASH]) {
  static const uint8_t k_zero_salt[CAPY_T13_MAX_HASH] = { 0 };
  br_hmac_key_context kc;
  br_hmac_context hc;
  size_t hlen = (hf->desc >> BR_HASHDESC_OUT_OFF) & BR_HASHDESC_OUT_MASK;
  if (!salt || salt_len == 0u) {
    salt = k_zero_salt;
    salt_len = hlen;
  }
  br_hmac_key_init(&kc, hf, salt, salt_len);
  br_hmac_init(&hc, &kc, 0u);
  if (ikm && ikm_len > 0u) br_hmac_update(&hc, ikm, ikm_len);
  (void)br_hmac_out(&hc, out);
  capy_t13_zero(&kc, sizeof(kc));
  capy_t13_zero(&hc, sizeof(hc));
}

/* RFC 8446 §7.1: HKDF-Expand-Label(Secret, Label, Context, Length) */
void capy_t13_hkdf_expand_label(const br_hash_class *hf,
                                const uint8_t *secret, size_t secret_len,
                                const char *label, const uint8_t *ctx,
                                size_t ctx_len, uint8_t *out, size_t out_len) {
  uint8_t info[2u + 1u + 6u + 32u + 1u + 64u];
  size_t llen = t13_strlen(label);
  size_t pos = 0u, i;
  uint8_t t[CAPY_T13_MAX_HASH];
  br_hmac_key_context kc;
  br_hmac_context hc;
  size_t hlen = (hf->desc >> BR_HASHDESC_OUT_OFF) & BR_HASHDESC_OUT_MASK;
  size_t done = 0u;
  uint8_t ctr = 1u;

  if (llen > 32u || ctx_len > 64u || out_len > 255u) {
    capy_t13_zero(out, out_len);
    return;
  }
  capy_t13_put16(info + pos, (uint16_t)out_len);
  pos += 2u;
  info[pos++] = (uint8_t)(6u + llen);
  info[pos++] = 't'; info[pos++] = 'l'; info[pos++] = 's';
  info[pos++] = '1'; info[pos++] = '3'; info[pos++] = ' ';
  for (i = 0u; i < llen; ++i) info[pos++] = (uint8_t)label[i];
  info[pos++] = (uint8_t)ctx_len;
  for (i = 0u; i < ctx_len; ++i) info[pos++] = ctx[i];

  br_hmac_key_init(&kc, hf, secret, secret_len);
  while (done < out_len) {
    size_t copy = out_len - done;
    br_hmac_init(&hc, &kc, 0u);
    if (ctr > 1u) br_hmac_update(&hc, t, hlen);
    br_hmac_update(&hc, info, pos);
    br_hmac_update(&hc, &ctr, 1u);
    (void)br_hmac_out(&hc, t);
    if (copy > hlen) copy = hlen;
    for (i = 0u; i < copy; ++i) out[done + i] = t[i];
    done += copy;
    ctr++;
  }
  capy_t13_zero(t, sizeof(t));
  capy_t13_zero(&kc, sizeof(kc));
  capy_t13_zero(&hc, sizeof(hc));
}

static void t13_empty_hash(const br_hash_class *hf,
                           uint8_t out[CAPY_T13_MAX_HASH]) {
  br_hash_compat_context hc;
  hf->init(&hc.vtable);
  hf->out(&hc.vtable, out);
}

void capy_t13_derive_secret(const br_hash_class *hf, const uint8_t *secret,
                            size_t secret_len, const char *label,
                            const uint8_t *tr_hash, size_t tr_len,
                            uint8_t out[CAPY_T13_MAX_HASH]) {
  size_t hlen = (hf->desc >> BR_HASHDESC_OUT_OFF) & BR_HASHDESC_OUT_MASK;
  uint8_t empty[CAPY_T13_MAX_HASH];
  if (!tr_hash || tr_len == 0u) {
    t13_empty_hash(hf, empty);
    tr_hash = empty;
    tr_len = hlen;
  }
  capy_t13_hkdf_expand_label(hf, secret, secret_len, label, tr_hash, tr_len,
                             out, hlen);
}

void capy_t13_install_keys(struct capy_t13_state *st,
                           struct capy_t13_traffic *tr,
                           const uint8_t *secret) {
  size_t i;
  for (i = 0u; i < st->hash_len; ++i) tr->secret[i] = secret[i];
  capy_t13_hkdf_expand_label(st->hash_vtable, secret, st->hash_len, "key",
                             NULL, 0u, tr->key, st->key_len);
  capy_t13_hkdf_expand_label(st->hash_vtable, secret, st->hash_len, "iv",
                             NULL, 0u, tr->iv, CAPY_T13_IV_LEN);
  tr->seq = 0u;
  if (!st->is_chacha) {
    br_aes_ct64_ctr_init(&tr->aes_keys, tr->key, st->key_len);
    br_gcm_init(&tr->gcm, &tr->aes_keys.vtable, br_ghash_ctmul64);
  }
  tr->active = 1;
}

void capy_t13_schedule_handshake(struct capy_t13_state *st,
                                 const uint8_t *ecdhe, size_t ecdhe_len,
                                 const uint8_t *tr_sh, size_t tr_len) {
  static const uint8_t k_zero[CAPY_T13_MAX_HASH] = { 0 };
  uint8_t derived[CAPY_T13_MAX_HASH];
  capy_t13_hkdf_extract(st->hash_vtable, k_zero, st->hash_len,
                        k_zero, st->hash_len, st->early_secret);
  capy_t13_derive_secret(st->hash_vtable, st->early_secret, st->hash_len,
                         "derived", NULL, 0u, derived);
  capy_t13_hkdf_extract(st->hash_vtable, derived, st->hash_len,
                        ecdhe, ecdhe_len, st->hs_secret);
  capy_t13_derive_secret(st->hash_vtable, st->hs_secret, st->hash_len,
                         "c hs traffic", tr_sh, tr_len, st->c_hs_secret);
  capy_t13_derive_secret(st->hash_vtable, st->hs_secret, st->hash_len,
                         "s hs traffic", tr_sh, tr_len, st->s_hs_secret);
  capy_t13_zero(derived, sizeof(derived));
}

void capy_t13_schedule_master(struct capy_t13_state *st,
                              const uint8_t *tr_sfin, size_t tr_len) {
  static const uint8_t k_zero[CAPY_T13_MAX_HASH] = { 0 };
  uint8_t derived[CAPY_T13_MAX_HASH];
  uint8_t master[CAPY_T13_MAX_HASH];
  uint8_t c_ap[CAPY_T13_MAX_HASH];
  uint8_t s_ap[CAPY_T13_MAX_HASH];
  capy_t13_derive_secret(st->hash_vtable, st->hs_secret, st->hash_len,
                         "derived", NULL, 0u, derived);
  capy_t13_hkdf_extract(st->hash_vtable, derived, st->hash_len,
                        k_zero, st->hash_len, master);
  capy_t13_derive_secret(st->hash_vtable, master, st->hash_len,
                         "c ap traffic", tr_sfin, tr_len, c_ap);
  capy_t13_derive_secret(st->hash_vtable, master, st->hash_len,
                         "s ap traffic", tr_sfin, tr_len, s_ap);
  capy_t13_install_keys(st, &st->tx, c_ap);
  capy_t13_install_keys(st, &st->rx, s_ap);
  capy_t13_zero(derived, sizeof(derived));
  capy_t13_zero(master, sizeof(master));
  capy_t13_zero(c_ap, sizeof(c_ap));
  capy_t13_zero(s_ap, sizeof(s_ap));
}

void capy_t13_compute_finished(const br_hash_class *hf, size_t hlen,
                               const uint8_t *base_secret,
                               const uint8_t *tr_hash,
                               uint8_t out[CAPY_T13_MAX_HASH]) {
  uint8_t fkey[CAPY_T13_MAX_HASH];
  br_hmac_key_context kc;
  br_hmac_context hc;
  capy_t13_hkdf_expand_label(hf, base_secret, hlen, "finished", NULL, 0u,
                             fkey, hlen);
  br_hmac_key_init(&kc, hf, fkey, hlen);
  br_hmac_init(&hc, &kc, 0u);
  br_hmac_update(&hc, tr_hash, hlen);
  (void)br_hmac_out(&hc, out);
  capy_t13_zero(fkey, sizeof(fkey));
  capy_t13_zero(&kc, sizeof(kc));
  capy_t13_zero(&hc, sizeof(hc));
}

void capy_t13_ratchet_secret(struct capy_t13_state *st,
                             struct capy_t13_traffic *tr) {
  uint8_t next[CAPY_T13_MAX_HASH];
  capy_t13_hkdf_expand_label(st->hash_vtable, tr->secret, st->hash_len,
                             "traffic upd", NULL, 0u, next, st->hash_len);
  capy_t13_install_keys(st, tr, next);
  capy_t13_zero(next, sizeof(next));
}

void capy_t13_make_nonce(const uint8_t iv[CAPY_T13_IV_LEN], uint64_t seq,
                         uint8_t out[CAPY_T13_IV_LEN]) {
  size_t i;
  for (i = 0u; i < CAPY_T13_IV_LEN; ++i) out[i] = iv[i];
  for (i = 0u; i < 8u; ++i) {
    out[CAPY_T13_IV_LEN - 1u - i] ^= (uint8_t)(seq >> (i * 8u));
  }
}

void capy_t13_th_init(struct capy_t13_state *st) {
  br_sha256_init(&st->th256);
  br_sha384_init(&st->th384);
}

void capy_t13_th_update(struct capy_t13_state *st,
                        const uint8_t *data, size_t len) {
  if (!data || len == 0u) return;
  if (!st->hash_vtable || st->hash_len == 32u)
    br_sha256_update(&st->th256, data, len);
  if (!st->hash_vtable || st->hash_len == 48u)
    br_sha384_update(&st->th384, data, len);
}

void capy_t13_th_digest(const struct capy_t13_state *st,
                        uint8_t out[CAPY_T13_MAX_HASH]) {
  if (st->hash_len == 48u) {
    br_sha384_out(&st->th384, out);
  } else {
    br_sha256_out(&st->th256, out);
  }
}

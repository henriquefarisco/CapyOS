#include "net/wifi_wpa.h"

#include "bearssl.h"

static void wpa_mem_copy(void *dst, const void *src, size_t n) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  for (size_t i = 0; i < n; ++i) d[i] = s[i];
}

static size_t wpa_str_len(const char *s) {
  size_t n = 0;
  if (!s) return 0;
  while (s[n] != '\0') ++n;
  return n;
}

static int wpa_mem_cmp_lex(const uint8_t *a, const uint8_t *b, size_t n) {
  for (size_t i = 0; i < n; ++i) {
    if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
  }
  return 0;
}

void wpa_zeroize(void *buf, size_t len) {
  volatile uint8_t *p = (volatile uint8_t *)buf;
  if (!p) return;
  for (size_t i = 0; i < len; ++i) p[i] = 0u;
}

int wpa_ct_equal(const uint8_t *a, const uint8_t *b, size_t len) {
  uint8_t diff = 0u;
  if (!a || !b) return 0;
  for (size_t i = 0; i < len; ++i) diff |= (uint8_t)(a[i] ^ b[i]);
  return diff == 0u;
}

void wpa_aes128_ecb_enc_internal(const uint8_t key[16], const uint8_t in[16],
                                 uint8_t out[16]) {
  br_aes_ct_cbcenc_keys kc;
  uint8_t iv[16] = {0};
  br_aes_ct_cbcenc_init(&kc, key, 16u);
  wpa_mem_copy(out, in, 16u);
  br_aes_ct_cbcenc_run(&kc, iv, out, 16u);
  wpa_zeroize(&kc, sizeof(kc));
  wpa_zeroize(iv, sizeof(iv));
}

void wpa_aes128_ecb_dec_internal(const uint8_t key[16], const uint8_t in[16],
                                 uint8_t out[16]) {
  br_aes_ct_cbcdec_keys kc;
  uint8_t iv[16] = {0};
  br_aes_ct_cbcdec_init(&kc, key, 16u);
  wpa_mem_copy(out, in, 16u);
  br_aes_ct_cbcdec_run(&kc, iv, out, 16u);
  wpa_zeroize(&kc, sizeof(kc));
  wpa_zeroize(iv, sizeof(iv));
}

int wpa_pbkdf2_sha1(const char *passphrase, size_t pass_len,
                    const uint8_t *ssid, size_t ssid_len, uint32_t iterations,
                    uint8_t out_pmk[WPA_PMK_LEN]) {
  br_hmac_key_context kc;
  br_hmac_context ctx;
  uint8_t u[20];
  uint8_t t[20];
  uint8_t be_idx[4];
  uint8_t derived[40];

  if (!passphrase || !ssid || !out_pmk || pass_len == 0u ||
      pass_len > WIFI_PASS_MAX || ssid_len == 0u || ssid_len > WIFI_SSID_MAX ||
      iterations == 0u) {
    return -1;
  }

  br_hmac_key_init(&kc, &br_sha1_vtable, passphrase, pass_len);
  for (uint32_t block = 1u; block <= 2u; ++block) {
    be_idx[0] = 0u;
    be_idx[1] = 0u;
    be_idx[2] = 0u;
    be_idx[3] = (uint8_t)block;

    br_hmac_init(&ctx, &kc, 0u);
    br_hmac_update(&ctx, ssid, ssid_len);
    br_hmac_update(&ctx, be_idx, 4u);
    br_hmac_out(&ctx, u);
    wpa_mem_copy(t, u, sizeof(t));

    for (uint32_t iter = 1u; iter < iterations; ++iter) {
      br_hmac_init(&ctx, &kc, 0u);
      br_hmac_update(&ctx, u, sizeof(u));
      br_hmac_out(&ctx, u);
      for (size_t k = 0; k < sizeof(t); ++k) t[k] ^= u[k];
    }
    wpa_mem_copy(derived + (size_t)(block - 1u) * 20u, t, 20u);
  }

  wpa_mem_copy(out_pmk, derived, WPA_PMK_LEN);
  wpa_zeroize(&kc, sizeof(kc));
  wpa_zeroize(&ctx, sizeof(ctx));
  wpa_zeroize(u, sizeof(u));
  wpa_zeroize(t, sizeof(t));
  wpa_zeroize(derived, sizeof(derived));
  return 0;
}

int wpa_hmac_sha1_128(const uint8_t *key, size_t key_len, const uint8_t *data,
                      size_t data_len, uint8_t out[WPA_MIC_LEN]) {
  br_hmac_key_context kc;
  br_hmac_context ctx;
  uint8_t digest[20];
  if (!key || !data || !out || key_len == 0u) return -1;
  br_hmac_key_init(&kc, &br_sha1_vtable, key, key_len);
  br_hmac_init(&ctx, &kc, 0u);
  br_hmac_update(&ctx, data, data_len);
  br_hmac_out(&ctx, digest);
  wpa_mem_copy(out, digest, WPA_MIC_LEN);
  wpa_zeroize(&kc, sizeof(kc));
  wpa_zeroize(&ctx, sizeof(ctx));
  wpa_zeroize(digest, sizeof(digest));
  return 0;
}

int wpa_prf_384(const uint8_t *key, size_t key_len, const char *label,
                const uint8_t *data, size_t data_len, uint8_t out[48]) {
  br_hmac_key_context kc;
  br_hmac_context ctx;
  uint8_t digest[20];
  uint8_t full[60];
  uint8_t zero = 0u;
  size_t label_len = wpa_str_len(label);

  if (!key || !label || !data || !out || key_len == 0u || label_len == 0u) {
    return -1;
  }

  br_hmac_key_init(&kc, &br_sha1_vtable, key, key_len);
  for (uint8_t i = 0u; i < 3u; ++i) {
    br_hmac_init(&ctx, &kc, 0u);
    br_hmac_update(&ctx, label, label_len);
    br_hmac_update(&ctx, &zero, 1u);
    br_hmac_update(&ctx, data, data_len);
    br_hmac_update(&ctx, &i, 1u);
    br_hmac_out(&ctx, digest);
    wpa_mem_copy(full + (size_t)i * 20u, digest, 20u);
  }
  wpa_mem_copy(out, full, 48u);
  wpa_zeroize(&kc, sizeof(kc));
  wpa_zeroize(&ctx, sizeof(ctx));
  wpa_zeroize(digest, sizeof(digest));
  wpa_zeroize(full, sizeof(full));
  return 0;
}

int wpa_kdf_sha256_n_internal(const uint8_t *key, size_t key_len,
                              const char *label, const uint8_t *data,
                              size_t data_len, uint8_t *out, size_t out_len) {
  br_hmac_key_context kc;
  br_hmac_context ctx;
  uint8_t digest[32];
  uint8_t le_iter[2];
  uint8_t le_bits[2];
  size_t label_len = wpa_str_len(label);
  size_t offset = 0u;
  uint16_t iter = 1u;
  uint16_t bits;

  if (!key || !label || !data || !out || key_len == 0u || label_len == 0u ||
      out_len == 0u || out_len > 256u) {
    return -1;
  }

  bits = (uint16_t)(out_len * 8u);
  le_bits[0] = (uint8_t)(bits & 0xFFu);
  le_bits[1] = (uint8_t)(bits >> 8);
  br_hmac_key_init(&kc, &br_sha256_vtable, key, key_len);

  while (offset < out_len) {
    size_t chunk = out_len - offset;
    if (chunk > 32u) chunk = 32u;
    le_iter[0] = (uint8_t)(iter & 0xFFu);
    le_iter[1] = (uint8_t)(iter >> 8);
    br_hmac_init(&ctx, &kc, 0u);
    br_hmac_update(&ctx, le_iter, 2u);
    br_hmac_update(&ctx, label, label_len);
    br_hmac_update(&ctx, data, data_len);
    br_hmac_update(&ctx, le_bits, 2u);
    br_hmac_out(&ctx, digest);
    wpa_mem_copy(out + offset, digest, chunk);
    offset += chunk;
    iter++;
  }

  wpa_zeroize(&kc, sizeof(kc));
  wpa_zeroize(&ctx, sizeof(ctx));
  wpa_zeroize(digest, sizeof(digest));
  return 0;
}

int wpa_kdf_sha256_384(const uint8_t *key, size_t key_len, const char *label,
                       const uint8_t *data, size_t data_len, uint8_t out[48]) {
  return wpa_kdf_sha256_n_internal(key, key_len, label, data, data_len, out,
                                   48u);
}

static void cmac_left_shift_one(const uint8_t in[16], uint8_t out[16]) {
  uint8_t overflow = 0u;
  for (int i = 15; i >= 0; --i) {
    uint8_t b = in[i];
    out[i] = (uint8_t)((b << 1) | overflow);
    overflow = (uint8_t)((b & 0x80u) ? 1u : 0u);
  }
}

static void cmac_subkeys(const uint8_t key[16], uint8_t k1[16],
                         uint8_t k2[16]) {
  uint8_t z[16] = {0};
  uint8_t l[16];
  wpa_aes128_ecb_enc_internal(key, z, l);
  cmac_left_shift_one(l, k1);
  if (l[0] & 0x80u) k1[15] ^= 0x87u;
  cmac_left_shift_one(k1, k2);
  if (k1[0] & 0x80u) k2[15] ^= 0x87u;
  wpa_zeroize(l, sizeof(l));
}

int wpa_aes_cmac_128(const uint8_t key[16], const uint8_t *data,
                     size_t data_len, uint8_t out_mac[16]) {
  uint8_t k1[16], k2[16], x[16], y[16], last[16];
  size_t n_blocks;
  int complete;

  if (!key || !out_mac || (data_len > 0u && !data)) return -1;
  cmac_subkeys(key, k1, k2);

  if (data_len == 0u) {
    n_blocks = 1u;
    complete = 0;
  } else {
    n_blocks = (data_len + 15u) / 16u;
    complete = (data_len % 16u) == 0u;
  }

  wpa_zeroize(x, sizeof(x));
  for (size_t b = 0u; b + 1u < n_blocks; ++b) {
    for (size_t i = 0u; i < 16u; ++i) {
      y[i] = (uint8_t)(x[i] ^ data[b * 16u + i]);
    }
    wpa_aes128_ecb_enc_internal(key, y, x);
  }

  wpa_zeroize(last, sizeof(last));
  if (complete) {
    const uint8_t *src = data + (n_blocks - 1u) * 16u;
    for (size_t i = 0u; i < 16u; ++i) last[i] = (uint8_t)(src[i] ^ k1[i]);
  } else {
    size_t rem = data_len == 0u ? 0u : (data_len - (n_blocks - 1u) * 16u);
    const uint8_t *src = data_len == 0u ? NULL : (data + (n_blocks - 1u) * 16u);
    for (size_t i = 0u; i < rem; ++i) last[i] = src[i];
    last[rem] = 0x80u;
    for (size_t i = 0u; i < 16u; ++i) last[i] ^= k2[i];
  }
  for (size_t i = 0u; i < 16u; ++i) y[i] = (uint8_t)(x[i] ^ last[i]);
  wpa_aes128_ecb_enc_internal(key, y, out_mac);

  wpa_zeroize(k1, sizeof(k1));
  wpa_zeroize(k2, sizeof(k2));
  wpa_zeroize(x, sizeof(x));
  wpa_zeroize(y, sizeof(y));
  wpa_zeroize(last, sizeof(last));
  return 0;
}

int wpa_aes_key_wrap(const uint8_t kek[16], const uint8_t *plain,
                     size_t plain_len, uint8_t *out_wrapped, size_t out_cap,
                     size_t *out_len) {
  uint8_t a[8], b[16], inp[16];
  size_t n;

  if (!kek || !plain || !out_wrapped || !out_len || plain_len < 16u ||
      (plain_len % 8u) != 0u || out_cap < plain_len + 8u) {
    return -1;
  }
  n = plain_len / 8u;
  for (size_t i = 0u; i < 8u; ++i) a[i] = 0xA6u;
  wpa_mem_copy(out_wrapped + 8u, plain, plain_len);

  for (uint32_t j = 0u; j <= 5u; ++j) {
    for (size_t i = 1u; i <= n; ++i) {
      uint64_t t = (uint64_t)n * (uint64_t)j + (uint64_t)i;
      wpa_mem_copy(inp, a, 8u);
      wpa_mem_copy(inp + 8u, out_wrapped + i * 8u, 8u);
      wpa_aes128_ecb_enc_internal(kek, inp, b);
      wpa_mem_copy(a, b, 8u);
      for (size_t k = 0u; k < 8u; ++k) {
        a[7u - k] ^= (uint8_t)((t >> (8u * k)) & 0xFFu);
      }
      wpa_mem_copy(out_wrapped + i * 8u, b + 8u, 8u);
    }
  }
  wpa_mem_copy(out_wrapped, a, 8u);
  *out_len = plain_len + 8u;
  wpa_zeroize(a, sizeof(a));
  wpa_zeroize(b, sizeof(b));
  wpa_zeroize(inp, sizeof(inp));
  return 0;
}

int wpa_aes_key_unwrap(const uint8_t kek[16], const uint8_t *wrapped,
                       size_t wrapped_len, uint8_t *out_plain, size_t out_cap,
                       size_t *out_len) {
  uint8_t a[8], expected_iv[8], b[16], inp[16];
  size_t n;

  if (!kek || !wrapped || !out_plain || !out_len || wrapped_len < 24u ||
      (wrapped_len % 8u) != 0u || out_cap < wrapped_len - 8u) {
    return -1;
  }
  n = (wrapped_len / 8u) - 1u;
  for (size_t i = 0u; i < 8u; ++i) expected_iv[i] = 0xA6u;
  wpa_mem_copy(a, wrapped, 8u);
  wpa_mem_copy(out_plain, wrapped + 8u, n * 8u);

  for (int j = 5; j >= 0; --j) {
    for (size_t i = n; i >= 1u; --i) {
      uint64_t t = (uint64_t)n * (uint64_t)j + (uint64_t)i;
      wpa_mem_copy(inp, a, 8u);
      for (size_t k = 0u; k < 8u; ++k) {
        inp[7u - k] ^= (uint8_t)((t >> (8u * k)) & 0xFFu);
      }
      wpa_mem_copy(inp + 8u, out_plain + (i - 1u) * 8u, 8u);
      wpa_aes128_ecb_dec_internal(kek, inp, b);
      wpa_mem_copy(a, b, 8u);
      wpa_mem_copy(out_plain + (i - 1u) * 8u, b + 8u, 8u);
    }
  }

  if (!wpa_ct_equal(a, expected_iv, 8u)) {
    wpa_zeroize(out_plain, n * 8u);
    wpa_zeroize(a, sizeof(a));
    wpa_zeroize(b, sizeof(b));
    wpa_zeroize(inp, sizeof(inp));
    return -1;
  }
  *out_len = n * 8u;
  wpa_zeroize(a, sizeof(a));
  wpa_zeroize(b, sizeof(b));
  wpa_zeroize(inp, sizeof(inp));
  return 0;
}

int wpa_derive_ptk(uint8_t akm_mode, const uint8_t pmk[WPA_PMK_LEN],
                   const uint8_t aa[6], const uint8_t spa[6],
                   const uint8_t anonce[WPA_NONCE_LEN],
                   const uint8_t snonce[WPA_NONCE_LEN],
                   struct wpa_ptk *out_ptk) {
  uint8_t ctx_buf[76];
  uint8_t ptk_bytes[48];
  int rc;

  if (!pmk || !aa || !spa || !anonce || !snonce || !out_ptk) return -1;

  if (wpa_mem_cmp_lex(aa, spa, 6u) < 0) {
    wpa_mem_copy(ctx_buf + 0u, aa, 6u);
    wpa_mem_copy(ctx_buf + 6u, spa, 6u);
  } else {
    wpa_mem_copy(ctx_buf + 0u, spa, 6u);
    wpa_mem_copy(ctx_buf + 6u, aa, 6u);
  }

  if (wpa_mem_cmp_lex(anonce, snonce, WPA_NONCE_LEN) < 0) {
    wpa_mem_copy(ctx_buf + 12u, anonce, WPA_NONCE_LEN);
    wpa_mem_copy(ctx_buf + 44u, snonce, WPA_NONCE_LEN);
  } else {
    wpa_mem_copy(ctx_buf + 12u, snonce, WPA_NONCE_LEN);
    wpa_mem_copy(ctx_buf + 44u, anonce, WPA_NONCE_LEN);
  }

  if (akm_mode == WIFI_SEC_WPA2_PSK) {
    rc = wpa_prf_384(pmk, WPA_PMK_LEN, "Pairwise key expansion", ctx_buf,
                     sizeof(ctx_buf), ptk_bytes);
  } else if (akm_mode == WIFI_SEC_WPA2_PSK_SHA256 ||
             akm_mode == WIFI_SEC_WPA3_SAE) {
    rc = wpa_kdf_sha256_384(pmk, WPA_PMK_LEN, "Pairwise key expansion", ctx_buf,
                            sizeof(ctx_buf), ptk_bytes);
  } else {
    rc = -1;
  }

  if (rc == 0) {
    wpa_mem_copy(out_ptk->kck, ptk_bytes + 0u, 16u);
    wpa_mem_copy(out_ptk->kek, ptk_bytes + 16u, 16u);
    wpa_mem_copy(out_ptk->tk, ptk_bytes + 32u, 16u);
  }
  wpa_zeroize(ctx_buf, sizeof(ctx_buf));
  wpa_zeroize(ptk_bytes, sizeof(ptk_bytes));
  return rc;
}

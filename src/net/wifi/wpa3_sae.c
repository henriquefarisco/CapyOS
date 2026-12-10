#include "net/wifi_wpa.h"

#include "bearssl.h"

int wpa_kdf_sha256_n_internal(const uint8_t *key, size_t key_len,
                              const char *label, const uint8_t *data,
                              size_t data_len, uint8_t *out, size_t out_len);

static const uint8_t P256_P[32] = {
    0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x00u, 0x00u, 0x00u, 0x01u,
    0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
    0x00u, 0x00u, 0x00u, 0x00u, 0xFFu, 0xFFu, 0xFFu, 0xFFu,
    0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu,
};

static const uint8_t P256_B[32] = {
    0x5Au, 0xC6u, 0x35u, 0xD8u, 0xAAu, 0x3Au, 0x93u, 0xE7u,
    0xB3u, 0xEBu, 0xBDu, 0x55u, 0x76u, 0x98u, 0x86u, 0xBCu,
    0x65u, 0x1Du, 0x06u, 0xB0u, 0xCCu, 0x53u, 0xB0u, 0xF6u,
    0x3Bu, 0xCEu, 0x3Cu, 0x3Eu, 0x27u, 0xD2u, 0x60u, 0x4Bu,
};

static const uint8_t P256_N[32] = {
    0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x00u, 0x00u, 0x00u, 0x00u,
    0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu,
    0xBCu, 0xE6u, 0xFAu, 0xADu, 0xA7u, 0x17u, 0x9Eu, 0x84u,
    0xF3u, 0xB9u, 0xCAu, 0xC2u, 0xFCu, 0x63u, 0x25u, 0x51u,
};

/* (p + 1) / 4 for square-root via Fermat/Euler exponentiation on P-256 */
static const uint8_t P256_P1_DIV4[32] = {
    0x3Fu, 0xFFu, 0xFFu, 0xFFu, 0xC0u, 0x00u, 0x00u, 0x00u,
    0x40u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
    0x00u, 0x00u, 0x00u, 0x00u, 0x40u, 0x00u, 0x00u, 0x00u,
    0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
};

static void sae_copy(void *dst, const void *src, size_t n) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  for (size_t i = 0; i < n; ++i) d[i] = s[i];
}

static int be256_cmp(const uint8_t a[32], const uint8_t b[32]) {
  for (size_t i = 0; i < 32u; ++i) {
    if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
  }
  return 0;
}

static int be256_is_valid_scalar(const uint8_t x[32], const uint8_t mod[32]) {
  int gt_one = 0;
  for (size_t i = 0; i < 31u; ++i) {
    if (x[i] != 0u) { gt_one = 1; break; }
  }
  if (!gt_one && x[31] <= 1u) return 0;
  return be256_cmp(x, mod) < 0;
}

static uint8_t be256_add_raw(const uint8_t a[32], const uint8_t b[32],
                             uint8_t out[32]) {
  uint16_t carry = 0u;
  for (int i = 31; i >= 0; --i) {
    uint16_t sum = (uint16_t)a[i] + (uint16_t)b[i] + carry;
    out[i] = (uint8_t)(sum & 0xFFu);
    carry = sum >> 8;
  }
  return (uint8_t)carry;
}

static uint8_t be256_sub_raw(const uint8_t a[32], const uint8_t b[32],
                             uint8_t out[32]) {
  int16_t borrow = 0;
  for (int i = 31; i >= 0; --i) {
    int16_t diff = (int16_t)a[i] - (int16_t)b[i] - borrow;
    if (diff < 0) {
      diff += 256;
      borrow = 1;
    } else {
      borrow = 0;
    }
    out[i] = (uint8_t)diff;
  }
  return (uint8_t)borrow;
}

static void mod_add(const uint8_t mod[32], const uint8_t a[32],
                    const uint8_t b[32], uint8_t out[32]) {
  uint8_t c = be256_add_raw(a, b, out);
  if (c || be256_cmp(out, mod) >= 0) be256_sub_raw(out, mod, out);
}

static void mod_sub(const uint8_t mod[32], const uint8_t a[32],
                    const uint8_t b[32], uint8_t out[32]) {
  if (be256_sub_raw(a, b, out)) be256_add_raw(out, mod, out);
}

static void fe_mul(const uint8_t a[32], const uint8_t b[32], uint8_t out[32]) {
  uint8_t acc[32] = {0};
  for (size_t byte = 0; byte < 32u; ++byte) {
    for (int bit = 7; bit >= 0; --bit) {
      mod_add(P256_P, acc, acc, acc);
      if ((a[byte] >> bit) & 1u) mod_add(P256_P, acc, b, acc);
    }
  }
  sae_copy(out, acc, 32u);
}

static void fe_pow_sqrt(const uint8_t base[32], uint8_t out[32]) {
  uint8_t acc[32] = {0};
  acc[31] = 1u;
  for (size_t byte = 0; byte < 32u; ++byte) {
    for (int bit = 7; bit >= 0; --bit) {
      fe_mul(acc, acc, acc);
      if ((P256_P1_DIV4[byte] >> bit) & 1u) fe_mul(acc, base, acc);
    }
  }
  sae_copy(out, acc, 32u);
}

static void sae_reduce_mod_n(const uint8_t seed[32], uint8_t out[32]) {
  sae_copy(out, seed, 32u);
  if (be256_cmp(out, P256_N) >= 0) be256_sub_raw(out, P256_N, out);
  if (!be256_is_valid_scalar(out, P256_N)) {
    wpa_zeroize(out, 32u);
    out[31] = 2u;
  }
}

void wpa3_sae_init(struct wpa_sae_ctx *ctx, const uint8_t sta_mac[6],
                   const uint8_t ap_mac[6]) {
  if (!ctx) return;
  wpa_zeroize(ctx, sizeof(*ctx));
  if (sta_mac) sae_copy(ctx->sta_mac, sta_mac, 6u);
  if (ap_mac) sae_copy(ctx->ap_mac, ap_mac, 6u);
  ctx->state = WPA_SAE_INIT;
}

void wpa3_sae_reset(struct wpa_sae_ctx *ctx) {
  if (!ctx) return;
  wpa_zeroize(ctx, sizeof(*ctx));
}

int wpa3_sae_derive_pwe(struct wpa_sae_ctx *ctx, const char *passphrase,
                        size_t pass_len) {
  uint8_t addrs[12];
  uint8_t pwd_seed[32];
  uint8_t x[32], x2[32], x3[32], three_x[32], rhs[32], y[32], y2[32];
  br_hmac_key_context kc;
  br_hmac_context hctx;
  int swap_mac = 0;

  if (!ctx || !passphrase || pass_len == 0u || pass_len > WIFI_PASS_MAX) {
    return -1;
  }

  for (size_t i = 0; i < 6u; ++i) {
    if (ctx->sta_mac[i] != ctx->ap_mac[i]) {
      swap_mac = ctx->ap_mac[i] > ctx->sta_mac[i];
      break;
    }
  }
  if (swap_mac) {
    sae_copy(addrs, ctx->ap_mac, 6u);
    sae_copy(addrs + 6u, ctx->sta_mac, 6u);
  } else {
    sae_copy(addrs, ctx->sta_mac, 6u);
    sae_copy(addrs + 6u, ctx->ap_mac, 6u);
  }

  for (uint16_t counter = 1u; counter <= 64u; ++counter) {
    uint8_t cnt = (uint8_t)counter;
    br_hmac_key_init(&kc, &br_sha256_vtable, addrs, sizeof(addrs));
    br_hmac_init(&hctx, &kc, 0u);
    br_hmac_update(&hctx, passphrase, pass_len);
    br_hmac_update(&hctx, &cnt, 1u);
    br_hmac_out(&hctx, pwd_seed);

    if (wpa_kdf_sha256_n_internal(pwd_seed, sizeof(pwd_seed),
                                  "SAE Hunting and Pecking", P256_P,
                                  sizeof(P256_P), x, sizeof(x)) != 0) {
      continue;
    }
    if (be256_cmp(x, P256_P) >= 0) continue;

    /* y^2 = x^3 - 3x + b mod p */
    fe_mul(x, x, x2);
    fe_mul(x2, x, x3);
    mod_add(P256_P, x, x, three_x);
    mod_add(P256_P, three_x, x, three_x);
    mod_sub(P256_P, x3, three_x, rhs);
    mod_add(P256_P, rhs, P256_B, rhs);

    fe_pow_sqrt(rhs, y);
    fe_mul(y, y, y2);
    if (wpa_ct_equal(y2, rhs, 32u)) {
      if ((y[31] & 1u) != (pwd_seed[31] & 1u)) mod_sub(P256_P, P256_P, y, y);
      ctx->pwe[0] = 0x04u;
      sae_copy(ctx->pwe + 1u, x, 32u);
      sae_copy(ctx->pwe + 33u, y, 32u);
      ctx->state = WPA_SAE_PWE_READY;
      wpa_zeroize(&kc, sizeof(kc));
      wpa_zeroize(&hctx, sizeof(hctx));
      wpa_zeroize(pwd_seed, sizeof(pwd_seed));
      return 0;
    }
  }

  wpa_zeroize(&kc, sizeof(kc));
  wpa_zeroize(&hctx, sizeof(hctx));
  wpa_zeroize(pwd_seed, sizeof(pwd_seed));
  return -1;
}

int wpa3_sae_build_commit(struct wpa_sae_ctx *ctx, const uint8_t rand_seed[32],
                          const uint8_t mask_seed[32], uint8_t *out, size_t cap,
                          size_t *out_len) {
  uint8_t neg_mask[32];

  if (!ctx || ctx->state != WPA_SAE_PWE_READY || !rand_seed || !mask_seed ||
      !out || !out_len || cap < WPA_SAE_COMMIT_LEN) {
    return -1;
  }

  sae_reduce_mod_n(rand_seed, ctx->rand);
  sae_reduce_mod_n(mask_seed, ctx->mask);
  mod_add(P256_N, ctx->rand, ctx->mask, ctx->scalar);
  if (!be256_is_valid_scalar(ctx->scalar, P256_N)) {
    ctx->mask[31] ^= 1u;
    mod_add(P256_N, ctx->rand, ctx->mask, ctx->scalar);
  }
  mod_sub(P256_N, P256_N, ctx->mask, neg_mask);

  sae_copy(ctx->element, ctx->pwe, 65u);
  if (br_ec_p256_m31.mul(ctx->element, 65u, neg_mask, 32u,
                          BR_EC_secp256r1) != 1u) {
    wpa_zeroize(neg_mask, sizeof(neg_mask));
    return -1;
  }
  wpa_zeroize(neg_mask, sizeof(neg_mask));

  out[0] = (uint8_t)(WPA_SAE_GROUP_P256 & 0xFFu);
  out[1] = (uint8_t)(WPA_SAE_GROUP_P256 >> 8);
  sae_copy(out + 2u, ctx->scalar, 32u);
  sae_copy(out + 34u, ctx->element + 1u, 64u);
  *out_len = WPA_SAE_COMMIT_LEN;
  ctx->state = WPA_SAE_COMMITTED;
  return 0;
}

int wpa3_sae_process_commit(struct wpa_sae_ctx *ctx, const uint8_t *msg,
                            size_t msg_len) {
  uint8_t temp[65];
  uint8_t k_pt[65];
  uint8_t one[32] = {0};
  uint8_t zero_key[32] = {0};
  uint8_t context[64];
  uint8_t key_material[64];
  uint8_t scalar_sum[32];
  uint8_t pmkid_in[20];
  br_hmac_key_context kc;
  br_hmac_context hctx;
  uint16_t group;

  if (!ctx || ctx->state != WPA_SAE_COMMITTED || !msg ||
      msg_len < WPA_SAE_COMMIT_LEN) {
    return -1;
  }

  group = (uint16_t)msg[0] | ((uint16_t)msg[1] << 8);
  if (group != WPA_SAE_GROUP_P256) return -1;

  sae_copy(ctx->peer_scalar, msg + 2u, 32u);
  ctx->peer_element[0] = 0x04u;
  sae_copy(ctx->peer_element + 1u, msg + 34u, 64u);

  if (!be256_is_valid_scalar(ctx->peer_scalar, P256_N)) return -1;
  if (wpa_ct_equal(ctx->peer_scalar, ctx->scalar, 32u) &&
      wpa_ct_equal(ctx->peer_element, ctx->element, 65u)) {
    return -1; /* Reflection attack check */
  }

  /* temp = peer_scalar * PWE + 1 * peer_element */
  one[31] = 1u;
  sae_copy(temp, ctx->peer_element, 65u);
  if (br_ec_p256_m31.muladd(temp, ctx->pwe, 65u, one, 32u, ctx->peer_scalar,
                             32u, BR_EC_secp256r1) != 1u) {
    return -1;
  }

  sae_copy(k_pt, temp, 65u);
  if (br_ec_p256_m31.mul(k_pt, 65u, ctx->rand, 32u, BR_EC_secp256r1) != 1u) {
    return -1;
  }

  /* KCK || PMK = KDF-Hash-512(0^32, "SAE KCK and PMK", K.x || (s1+s2 mod q)) */
  mod_add(P256_N, ctx->scalar, ctx->peer_scalar, scalar_sum);
  sae_copy(context, k_pt + 1u, 32u);
  sae_copy(context + 32u, scalar_sum, 32u);
  if (wpa_kdf_sha256_n_internal(zero_key, sizeof(zero_key), "SAE KCK and PMK",
                                context, sizeof(context), key_material,
                                sizeof(key_material)) != 0) {
    wpa_zeroize(k_pt, sizeof(k_pt));
    return -1;
  }

  sae_copy(ctx->kck, key_material, 32u);
  sae_copy(ctx->pmk, key_material + 32u, 32u);

  /* PMKID = Truncate-128(HMAC-SHA256(PMK, "PMK Name" || AP || STA)) */
  sae_copy(pmkid_in, "PMK Name", 8u);
  sae_copy(pmkid_in + 8u, ctx->ap_mac, 6u);
  sae_copy(pmkid_in + 14u, ctx->sta_mac, 6u);
  br_hmac_key_init(&kc, &br_sha256_vtable, ctx->pmk, WPA_PMK_LEN);
  br_hmac_init(&hctx, &kc, 0u);
  br_hmac_update(&hctx, pmkid_in, sizeof(pmkid_in));
  br_hmac_out(&hctx, context);
  sae_copy(ctx->pmkid, context, 16u);

  ctx->send_confirm = 1u;
  ctx->state = WPA_SAE_CONFIRMED;

  wpa_zeroize(temp, sizeof(temp));
  wpa_zeroize(k_pt, sizeof(k_pt));
  wpa_zeroize(context, sizeof(context));
  wpa_zeroize(key_material, sizeof(key_material));
  wpa_zeroize(&kc, sizeof(kc));
  wpa_zeroize(&hctx, sizeof(hctx));
  return 0;
}

static void sae_compute_confirm_tag(const uint8_t kck[32], uint16_t send_confirm,
                                    const uint8_t s1[32], const uint8_t e1[65],
                                    const uint8_t s2[32], const uint8_t e2[65],
                                    uint8_t out_tag[32]) {
  br_hmac_key_context kc;
  br_hmac_context hctx;
  uint8_t le_sc[2];

  le_sc[0] = (uint8_t)(send_confirm & 0xFFu);
  le_sc[1] = (uint8_t)(send_confirm >> 8);
  br_hmac_key_init(&kc, &br_sha256_vtable, kck, 32u);
  br_hmac_init(&hctx, &kc, 0u);
  br_hmac_update(&hctx, le_sc, 2u);
  br_hmac_update(&hctx, s1, 32u);
  br_hmac_update(&hctx, e1 + 1u, 64u);
  br_hmac_update(&hctx, s2, 32u);
  br_hmac_update(&hctx, e2 + 1u, 64u);
  br_hmac_out(&hctx, out_tag);
  wpa_zeroize(&kc, sizeof(kc));
  wpa_zeroize(&hctx, sizeof(hctx));
}

int wpa3_sae_build_confirm(struct wpa_sae_ctx *ctx, uint8_t *out, size_t cap,
                           size_t *out_len) {
  if (!ctx || ctx->state < WPA_SAE_CONFIRMED || !out || !out_len ||
      cap < WPA_SAE_CONFIRM_LEN) {
    return -1;
  }
  out[0] = (uint8_t)(ctx->send_confirm & 0xFFu);
  out[1] = (uint8_t)(ctx->send_confirm >> 8);
  sae_compute_confirm_tag(ctx->kck, ctx->send_confirm, ctx->scalar,
                          ctx->element, ctx->peer_scalar, ctx->peer_element,
                          out + 2u);
  *out_len = WPA_SAE_CONFIRM_LEN;
  return 0;
}

int wpa3_sae_process_confirm(struct wpa_sae_ctx *ctx, const uint8_t *msg,
                             size_t msg_len) {
  uint8_t expected[32];
  uint16_t peer_sc;

  if (!ctx || ctx->state < WPA_SAE_CONFIRMED || !msg ||
      msg_len < WPA_SAE_CONFIRM_LEN) {
    return -1;
  }
  peer_sc = (uint16_t)msg[0] | ((uint16_t)msg[1] << 8);
  sae_compute_confirm_tag(ctx->kck, peer_sc, ctx->peer_scalar,
                          ctx->peer_element, ctx->scalar, ctx->element,
                          expected);
  if (!wpa_ct_equal(msg + 2u, expected, 32u)) {
    wpa_zeroize(expected, sizeof(expected));
    return -1;
  }
  ctx->peer_confirm_ok = 1u;
  ctx->state = WPA_SAE_ACCEPTED;
  wpa_zeroize(expected, sizeof(expected));
  return 0;
}

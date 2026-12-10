#include "net/wifi_wpa.h"

#include "net/wifi_80211.h"

static void supp_copy(void *dst, const void *src, size_t n) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  for (size_t i = 0; i < n; ++i) d[i] = s[i];
}

static size_t supp_strlen(const char *s) {
  size_t n = 0u;
  if (!s) return 0u;
  while (s[n] != '\0') ++n;
  return n;
}

static uint16_t be16_get(const uint8_t *p) {
  return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static void be16_put(uint8_t *p, uint16_t v) {
  p[0] = (uint8_t)(v >> 8);
  p[1] = (uint8_t)(v & 0xFFu);
}

static uint64_t be64_get(const uint8_t *p) {
  uint64_t v = 0u;
  for (size_t i = 0u; i < 8u; ++i) v = (v << 8) | (uint64_t)p[i];
  return v;
}

static void be64_put(uint8_t *p, uint64_t v) {
  for (size_t i = 0u; i < 8u; ++i) {
    p[7u - i] = (uint8_t)((v >> (8u * i)) & 0xFFu);
  }
}

int wpa_eapol_parse(const uint8_t *buf, size_t len,
                    struct wpa_eapol_key_frame *out) {
  uint16_t body_len;
  uint16_t kd_len;

  if (!buf || !out || len < WPA_EAPOL_HDR_LEN) return -1;
  wpa_zeroize(out, sizeof(*out));
  out->version = buf[0];
  out->packet_type = buf[1];
  body_len = be16_get(buf + 2u);
  if (out->packet_type != WPA_EAPOL_TYPE_KEY || body_len < 95u ||
      (size_t)body_len + 4u > len) {
    return -1;
  }
  out->body_len = body_len;
  out->descriptor_type = buf[4];
  if (out->descriptor_type != WPA_EAPOL_DESC_RSN) return -1;
  out->key_info = be16_get(buf + 5u);
  out->key_len = be16_get(buf + 7u);
  out->replay_counter = be64_get(buf + 9u);
  supp_copy(out->nonce, buf + 17u, WPA_NONCE_LEN);
  supp_copy(out->key_iv, buf + 49u, 16u);
  supp_copy(out->rsc, buf + 65u, 8u);
  supp_copy(out->mic, buf + 81u, WPA_MIC_LEN);
  kd_len = be16_get(buf + 97u);
  if ((size_t)kd_len + WPA_EAPOL_HDR_LEN > (size_t)body_len + 4u ||
      kd_len > WPA_EAPOL_MAX_KEYDATA) {
    return -1;
  }
  out->key_data_len = kd_len;
  if (kd_len > 0u) supp_copy(out->key_data, buf + 99u, kd_len);
  return 0;
}

int wpa_eapol_build(const struct wpa_eapol_key_frame *kf, uint8_t *out,
                    size_t cap, size_t *out_len) {
  size_t total;
  if (!kf || !out || !out_len || kf->key_data_len > WPA_EAPOL_MAX_KEYDATA) {
    return -1;
  }
  total = WPA_EAPOL_HDR_LEN + kf->key_data_len;
  if (cap < total) return -1;

  wpa_zeroize(out, total);
  out[0] = kf->version ? kf->version : WPA_EAPOL_VERSION;
  out[1] = WPA_EAPOL_TYPE_KEY;
  be16_put(out + 2u, (uint16_t)(total - 4u));
  out[4] = WPA_EAPOL_DESC_RSN;
  be16_put(out + 5u, kf->key_info);
  be16_put(out + 7u, kf->key_len);
  be64_put(out + 9u, kf->replay_counter);
  supp_copy(out + 17u, kf->nonce, WPA_NONCE_LEN);
  supp_copy(out + 49u, kf->key_iv, 16u);
  supp_copy(out + 65u, kf->rsc, 8u);
  supp_copy(out + 81u, kf->mic, WPA_MIC_LEN);
  be16_put(out + 97u, kf->key_data_len);
  if (kf->key_data_len > 0u) {
    supp_copy(out + 99u, kf->key_data, kf->key_data_len);
  }
  *out_len = total;
  return 0;
}

int wpa_eapol_compute_mic(uint16_t key_info, const uint8_t kck[WPA_KEY_LEN],
                          const uint8_t *eapol_frame, size_t frame_len,
                          uint8_t out_mic[WPA_MIC_LEN]) {
  uint8_t scratch[WPA_EAPOL_HDR_LEN + WPA_EAPOL_MAX_KEYDATA];
  uint16_t desc_ver = (uint16_t)(key_info & WPA_KEY_INFO_DESC_MASK);

  if (!kck || !eapol_frame || !out_mic || frame_len < WPA_EAPOL_HDR_LEN ||
      frame_len > sizeof(scratch)) {
    return -1;
  }
  supp_copy(scratch, eapol_frame, frame_len);
  wpa_zeroize(scratch + 81u, WPA_MIC_LEN);

  if (desc_ver == WPA_KEY_INFO_DESC_HMAC_SHA1) {
    int rc = wpa_hmac_sha1_128(kck, WPA_KEY_LEN, scratch, frame_len, out_mic);
    wpa_zeroize(scratch, frame_len);
    return rc;
  }
  if (desc_ver == WPA_KEY_INFO_DESC_AES_CMAC) {
    int rc = wpa_aes_cmac_128(kck, scratch, frame_len, out_mic);
    wpa_zeroize(scratch, frame_len);
    return rc;
  }
  wpa_zeroize(scratch, frame_len);
  return -1;
}

int wpa_eapol_verify_mic(const uint8_t kck[WPA_KEY_LEN],
                         const uint8_t *eapol_frame, size_t frame_len) {
  uint8_t expected[WPA_MIC_LEN];
  uint16_t key_info;
  int ok;

  if (!kck || !eapol_frame || frame_len < WPA_EAPOL_HDR_LEN) return -1;
  key_info = be16_get(eapol_frame + 5u);
  if (wpa_eapol_compute_mic(key_info, kck, eapol_frame, frame_len, expected) !=
      0) {
    return -1;
  }
  ok = wpa_ct_equal(expected, eapol_frame + 81u, WPA_MIC_LEN);
  wpa_zeroize(expected, sizeof(expected));
  return ok ? 0 : -1;
}

static uint16_t supp_desc_ver(uint8_t akm_mode) {
  return akm_mode == WIFI_SEC_WPA2_PSK ? WPA_KEY_INFO_DESC_HMAC_SHA1
                                         : WPA_KEY_INFO_DESC_AES_CMAC;
}

void wpa_supplicant_init(struct wpa_supplicant_ctx *ctx) {
  if (!ctx) return;
  wpa_zeroize(ctx, sizeof(*ctx));
  ctx->state = WPA_SUPP_IDLE;
}

void wpa_supplicant_reset(struct wpa_supplicant_ctx *ctx) {
  if (!ctx) return;
  wpa_zeroize(ctx, sizeof(*ctx));
}

static int supp_setup_common(struct wpa_supplicant_ctx *ctx, uint8_t akm_mode,
                             const uint8_t sta_mac[6], const uint8_t ap_mac[6],
                             const uint8_t snonce[WPA_NONCE_LEN]) {
  if (!ctx || !sta_mac || !ap_mac || !snonce) return -1;
  ctx->akm_mode = akm_mode;
  supp_copy(ctx->sta_mac, sta_mac, 6u);
  supp_copy(ctx->ap_mac, ap_mac, 6u);
  supp_copy(ctx->snonce, snonce, WPA_NONCE_LEN);
  wpa_zeroize(&ctx->ptk, sizeof(ctx->ptk));
  wpa_zeroize(&ctx->gtk, sizeof(ctx->gtk));
  ctx->replay_counter = 0u;
  ctx->has_msg1 = 0u;
  ctx->ptk_installed = 0u;
  if (ieee80211_build_rsn_ie(akm_mode, ctx->rsn_ie, sizeof(ctx->rsn_ie),
                             &ctx->rsn_ie_len) != 0) {
    return -1;
  }
  ctx->state = WPA_SUPP_WAIT_MSG1;
  return 0;
}

int wpa_supplicant_set_wpa2_psk(struct wpa_supplicant_ctx *ctx,
                                const uint8_t sta_mac[6],
                                const uint8_t ap_mac[6], const char *ssid,
                                const char *passphrase,
                                const uint8_t snonce[WPA_NONCE_LEN]) {
  if (!ctx || !ssid || !passphrase) return -1;
  wpa_supplicant_init(ctx);
  if (wpa_pbkdf2_sha1(passphrase, supp_strlen(passphrase),
                      (const uint8_t *)ssid, supp_strlen(ssid), 4096u,
                      ctx->pmk) != 0) {
    return -1;
  }
  return supp_setup_common(ctx, WIFI_SEC_WPA2_PSK, sta_mac, ap_mac, snonce);
}

int wpa_supplicant_set_wpa3_pmk(struct wpa_supplicant_ctx *ctx,
                                const uint8_t sta_mac[6],
                                const uint8_t ap_mac[6],
                                const uint8_t pmk[WPA_PMK_LEN],
                                const uint8_t snonce[WPA_NONCE_LEN]) {
  if (!ctx || !pmk) return -1;
  wpa_supplicant_init(ctx);
  supp_copy(ctx->pmk, pmk, WPA_PMK_LEN);
  return supp_setup_common(ctx, WIFI_SEC_WPA3_SAE, sta_mac, ap_mac, snonce);
}

static void parse_gtk_kde(const uint8_t *kd, size_t kd_len,
                          struct wpa_gtk *out_gtk) {
  size_t pos = 0u;
  while (pos + 2u <= kd_len) {
    uint8_t tag = kd[pos];
    uint8_t elen = kd[pos + 1u];
    if (tag == 0xDDu && elen == 0u) break; /* KDE padding ends at 0xDD 0x00 */
    if (pos + 2u + elen > kd_len) break;
    /* GTK KDE: Tag=0xDD, OUI=00-0F-AC, Type=0x01, Info(1), Tx(1), GTK(16) */
    if (tag == 0xDDu && elen >= 22u && kd[pos + 2u] == 0x00u &&
        kd[pos + 3u] == 0x0Fu && kd[pos + 4u] == 0xACu &&
        kd[pos + 5u] == 0x01u) {
      out_gtk->key_id = (uint8_t)(kd[pos + 6u] & 0x03u);
      supp_copy(out_gtk->key, kd + pos + 8u, WPA_KEY_LEN);
      out_gtk->valid = 1u;
      return;
    }
    pos += 2u + elen;
  }
}

int wpa_supplicant_process_eapol(struct wpa_supplicant_ctx *ctx,
                                 const uint8_t *eapol_in, size_t in_len,
                                 uint8_t *eapol_out, size_t out_cap,
                                 size_t *out_len) {
  struct wpa_eapol_key_frame rx;
  struct wpa_eapol_key_frame tx;
  uint16_t desc_ver;

  if (!ctx || !eapol_in || !eapol_out || !out_len ||
      ctx->state == WPA_SUPP_IDLE) {
    return -1;
  }
  *out_len = 0u;
  if (wpa_eapol_parse(eapol_in, in_len, &rx) != 0) return -1;

  desc_ver = (uint16_t)(rx.key_info & WPA_KEY_INFO_DESC_MASK);
  if (desc_ver != supp_desc_ver(ctx->akm_mode) ||
      (rx.key_info & WPA_KEY_INFO_PAIRWISE) == 0u ||
      (rx.key_info & WPA_KEY_INFO_ACK) == 0u) {
    return -1;
  }

  /* Message 1/4: MIC=0, Install=0 */
  if ((rx.key_info & WPA_KEY_INFO_MIC) == 0u &&
      (rx.key_info & WPA_KEY_INFO_INSTALL) == 0u) {
    if (ctx->has_msg1 && rx.replay_counter <= ctx->replay_counter) return -1;
    supp_copy(ctx->anonce, rx.nonce, WPA_NONCE_LEN);
    if (wpa_derive_ptk(ctx->akm_mode, ctx->pmk, ctx->ap_mac, ctx->sta_mac,
                       ctx->anonce, ctx->snonce, &ctx->ptk) != 0) {
      return -1;
    }
    ctx->replay_counter = rx.replay_counter;
    ctx->has_msg1 = 1u;
    ctx->state = WPA_SUPP_WAIT_MSG3;

    wpa_zeroize(&tx, sizeof(tx));
    tx.version = WPA_EAPOL_VERSION;
    tx.packet_type = WPA_EAPOL_TYPE_KEY;
    tx.descriptor_type = WPA_EAPOL_DESC_RSN;
    tx.key_info = (uint16_t)(desc_ver | WPA_KEY_INFO_PAIRWISE | WPA_KEY_INFO_MIC);
    tx.key_len = 0u;
    tx.replay_counter = rx.replay_counter;
    supp_copy(tx.nonce, ctx->snonce, WPA_NONCE_LEN);
    tx.key_data_len = (uint16_t)ctx->rsn_ie_len;
    supp_copy(tx.key_data, ctx->rsn_ie, ctx->rsn_ie_len);
    if (wpa_eapol_build(&tx, eapol_out, out_cap, out_len) != 0) return -1;
    return wpa_eapol_compute_mic(tx.key_info, ctx->ptk.kck, eapol_out, *out_len,
                                 eapol_out + 81u);
  }

  /* Message 3/4: MIC=1, Install=1, Secure=1 */
  if ((rx.key_info & WPA_KEY_INFO_MIC) != 0u &&
      (rx.key_info & WPA_KEY_INFO_INSTALL) != 0u) {
    uint8_t unwrapped[WPA_EAPOL_MAX_KEYDATA];
    size_t unwrapped_len = 0u;

    if (!ctx->has_msg1 || ctx->state != WPA_SUPP_WAIT_MSG3) return -1;
    if (rx.replay_counter <= ctx->replay_counter) return -1;
    if (!wpa_ct_equal(rx.nonce, ctx->anonce, WPA_NONCE_LEN)) return -1;
    if (wpa_eapol_verify_mic(ctx->ptk.kck, eapol_in, in_len) != 0) return -1;

    if ((rx.key_info & WPA_KEY_INFO_ENC_KEY_DATA) != 0u &&
        rx.key_data_len > 0u) {
      if (wpa_aes_key_unwrap(ctx->ptk.kek, rx.key_data, rx.key_data_len,
                             unwrapped, sizeof(unwrapped),
                             &unwrapped_len) != 0) {
        return -1;
      }
      parse_gtk_kde(unwrapped, unwrapped_len, &ctx->gtk);
      wpa_zeroize(unwrapped, sizeof(unwrapped));
    }

    ctx->replay_counter = rx.replay_counter;
    ctx->ptk_installed = 1u;
    ctx->state = WPA_SUPP_COMPLETED;

    wpa_zeroize(&tx, sizeof(tx));
    tx.version = WPA_EAPOL_VERSION;
    tx.packet_type = WPA_EAPOL_TYPE_KEY;
    tx.descriptor_type = WPA_EAPOL_DESC_RSN;
    tx.key_info = (uint16_t)(desc_ver | WPA_KEY_INFO_PAIRWISE |
                             WPA_KEY_INFO_MIC | WPA_KEY_INFO_SECURE);
    tx.replay_counter = rx.replay_counter;
    if (wpa_eapol_build(&tx, eapol_out, out_cap, out_len) != 0) return -1;
    return wpa_eapol_compute_mic(tx.key_info, ctx->ptk.kck, eapol_out, *out_len,
                                 eapol_out + 81u);
  }

  return -1;
}

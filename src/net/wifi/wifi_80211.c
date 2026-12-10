#include "net/wifi_80211.h"

#include "net/wifi_wpa.h"

static const uint8_t BROADCAST_MAC[6] = {0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu,
                                         0xFFu};
static const uint8_t RSN_OUI[3] = {0x00u, 0x0Fu, 0xACu};
static const uint8_t SNAP_HDR[6] = {0xAAu, 0xAAu, 0x03u, 0x00u, 0x00u, 0x00u};

static void mac_copy(void *dst, const void *src, size_t n) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  for (size_t i = 0; i < n; ++i) d[i] = s[i];
}

static size_t mac_strlen(const char *s) {
  size_t n = 0u;
  if (!s) return 0u;
  while (s[n] != '\0') ++n;
  return n;
}

static uint16_t le16_read(const uint8_t *p) {
  return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static void le16_write(uint8_t *p, uint16_t v) {
  p[0] = (uint8_t)(v & 0xFFu);
  p[1] = (uint8_t)(v >> 8);
}

static int oui_match(const uint8_t *suite, uint8_t *out_type) {
  if (suite[0] == RSN_OUI[0] && suite[1] == RSN_OUI[1] &&
      suite[2] == RSN_OUI[2]) {
    *out_type = suite[3];
    return 1;
  }
  return 0;
}

int ieee80211_parse_rsn_ie(const uint8_t *ie_body, size_t len,
                           struct ieee80211_rsn_info *out) {
  size_t pos = 0u;
  uint16_t pairwise_cnt;
  uint16_t akm_cnt;

  if (!ie_body || !out || len < 8u) return -1;
  wpa_zeroize(out, sizeof(*out));
  out->version = le16_read(ie_body);
  if (out->version != 1u) return -1;
  pos = 2u;

  if (pos + 4u > len) return -1;
  out->group_cipher = ie_body[pos + 3u];
  pos += 4u;

  if (pos + 2u > len) return -1;
  pairwise_cnt = le16_read(ie_body + pos);
  pos += 2u;
  if (pos + (size_t)pairwise_cnt * 4u > len) return -1;
  for (uint16_t i = 0u; i < pairwise_cnt; ++i) {
    uint8_t st = 0u;
    if (oui_match(ie_body + pos + (size_t)i * 4u, &st) && st == 4u) {
      out->pairwise_ccmp = 1u;
    }
  }
  pos += (size_t)pairwise_cnt * 4u;

  if (pos + 2u > len) return -1;
  akm_cnt = le16_read(ie_body + pos);
  pos += 2u;
  if (pos + (size_t)akm_cnt * 4u > len) return -1;
  for (uint16_t i = 0u; i < akm_cnt; ++i) {
    uint8_t st = 0u;
    if (oui_match(ie_body + pos + (size_t)i * 4u, &st)) {
      if (st == 2u) out->akm_psk = 1u;
      if (st == 6u) out->akm_psk_sha256 = 1u;
      if (st == 8u) out->akm_sae = 1u;
    }
  }
  pos += (size_t)akm_cnt * 4u;

  if (pos + 2u <= len) out->rsn_caps = le16_read(ie_body + pos);
  return 0;
}

int ieee80211_build_rsn_ie(uint8_t akm_mode, uint8_t *out, size_t cap,
                           size_t *out_len) {
  uint8_t akm_type = 2u;
  uint16_t rsn_caps = 0u;

  if (!out || !out_len || cap < 22u) return -1;
  if (akm_mode == WIFI_SEC_WPA2_PSK) {
    akm_type = 2u;
    rsn_caps = 0x0000u;
  } else if (akm_mode == WIFI_SEC_WPA2_PSK_SHA256) {
    akm_type = 6u;
    rsn_caps = 0x0000u;
  } else if (akm_mode == WIFI_SEC_WPA3_SAE) {
    akm_type = 8u;
    rsn_caps = 0x00C0u; /* MFPR | MFPC required for WPA3 */
  } else {
    return -1;
  }

  out[0] = IEEE80211_EID_RSN;
  out[1] = 20u;
  le16_write(out + 2u, 1u); /* Version 1 */
  /* Group cipher: CCMP-128 (00-0F-AC:4) */
  mac_copy(out + 4u, RSN_OUI, 3u);
  out[7] = 4u;
  /* Pairwise count = 1, CCMP-128 */
  le16_write(out + 8u, 1u);
  mac_copy(out + 10u, RSN_OUI, 3u);
  out[13] = 4u;
  /* AKM count = 1 */
  le16_write(out + 14u, 1u);
  mac_copy(out + 16u, RSN_OUI, 3u);
  out[19] = akm_type;
  le16_write(out + 20u, rsn_caps);
  *out_len = 22u;
  return 0;
}

int ieee80211_parse_beacon(const uint8_t *frame, size_t len, int8_t rssi,
                           struct wifi_bss_info *out) {
  const struct ieee80211_hdr *hdr;
  uint16_t fc;
  uint16_t subtype;
  size_t pos;
  int have_rsn = 0;

  if (!frame || !out || len < IEEE80211_HDR_LEN + 12u) return -1;
  hdr = (const struct ieee80211_hdr *)frame;
  fc = hdr->frame_ctrl;
  if ((fc & IEEE80211_FC_TYPE_MASK) != IEEE80211_FC_TYPE_MGMT) return -1;
  subtype = (uint16_t)(fc & IEEE80211_FC_SUBTYPE_MASK);
  if (subtype != IEEE80211_FC_SUBTYPE_BEACON &&
      subtype != IEEE80211_FC_SUBTYPE_PROBE_RESP) {
    return -1;
  }

  wpa_zeroize(out, sizeof(*out));
  mac_copy(out->bssid, hdr->addr3, 6u);
  out->rssi = rssi;
  out->beacon_interval = le16_read(frame + IEEE80211_HDR_LEN + 8u);
  out->security = WIFI_SEC_OPEN;
  pos = IEEE80211_HDR_LEN + 12u;

  while (pos + 2u <= len) {
    uint8_t eid = frame[pos];
    uint8_t elen = frame[pos + 1u];
    const uint8_t *body = frame + pos + 2u;
    if (pos + 2u + elen > len) break;

    if (eid == IEEE80211_EID_SSID && elen <= WIFI_SSID_MAX) {
      mac_copy(out->ssid, body, elen);
      out->ssid[elen] = '\0';
      out->ssid_len = elen;
    } else if (eid == IEEE80211_EID_DS_PARAM && elen >= 1u) {
      out->channel = body[0];
    } else if (eid == IEEE80211_EID_RSN) {
      struct ieee80211_rsn_info rsn;
      if (ieee80211_parse_rsn_ie(body, elen, &rsn) == 0 && rsn.pairwise_ccmp) {
        have_rsn = 1;
        out->rsn_caps = rsn.rsn_caps;
        if (rsn.akm_sae) {
          out->security = WIFI_SEC_WPA3_SAE;
        } else if (rsn.akm_psk_sha256) {
          out->security = WIFI_SEC_WPA2_PSK_SHA256;
        } else if (rsn.akm_psk) {
          out->security = WIFI_SEC_WPA2_PSK;
        }
      }
    }
    pos += 2u + elen;
  }

  if (!have_rsn && (le16_read(frame + IEEE80211_HDR_LEN + 10u) & 0x0010u)) {
    /* Privacy cap bit without valid RSN CCMP: mark non-open safely */
    out->security = WIFI_SEC_WPA2_PSK;
  }
  return 0;
}

static void init_mgmt_hdr(struct ieee80211_hdr *hdr, uint16_t subtype,
                          const uint8_t dst[6], const uint8_t src[6],
                          const uint8_t bssid[6], uint16_t seq_ctrl) {
  wpa_zeroize(hdr, sizeof(*hdr));
  hdr->frame_ctrl = (uint16_t)(IEEE80211_FC_TYPE_MGMT | subtype);
  mac_copy(hdr->addr1, dst, 6u);
  mac_copy(hdr->addr2, src, 6u);
  mac_copy(hdr->addr3, bssid, 6u);
  hdr->seq_ctrl = seq_ctrl;
}

int ieee80211_build_probe_req(const uint8_t sta_mac[6], const char *ssid,
                              uint16_t seq, uint8_t *out, size_t cap,
                              size_t *out_len) {
  struct ieee80211_hdr *hdr;
  size_t ssid_len = mac_strlen(ssid);
  size_t need = IEEE80211_HDR_LEN + 2u + ssid_len + 6u;

  if (!sta_mac || !out || !out_len || ssid_len > WIFI_SSID_MAX || cap < need) {
    return -1;
  }
  hdr = (struct ieee80211_hdr *)out;
  init_mgmt_hdr(hdr, IEEE80211_FC_SUBTYPE_PROBE_REQ, BROADCAST_MAC, sta_mac,
                BROADCAST_MAC, (uint16_t)(seq << 4));
  size_t pos = IEEE80211_HDR_LEN;
  out[pos++] = IEEE80211_EID_SSID;
  out[pos++] = (uint8_t)ssid_len;
  if (ssid_len > 0u) {
    mac_copy(out + pos, ssid, ssid_len);
    pos += ssid_len;
  }
  out[pos++] = IEEE80211_EID_RATES;
  out[pos++] = 4u;
  out[pos++] = 0x82u;
  out[pos++] = 0x84u;
  out[pos++] = 0x8Bu;
  out[pos++] = 0x96u;
  *out_len = pos;
  return 0;
}

int ieee80211_build_auth_open(const uint8_t sta_mac[6], const uint8_t bssid[6],
                              uint16_t seq_num, uint16_t seq_ctrl, uint8_t *out,
                              size_t cap, size_t *out_len) {
  struct ieee80211_hdr *hdr;
  if (!sta_mac || !bssid || !out || !out_len || cap < IEEE80211_HDR_LEN + 6u) {
    return -1;
  }
  hdr = (struct ieee80211_hdr *)out;
  init_mgmt_hdr(hdr, IEEE80211_FC_SUBTYPE_AUTH, bssid, sta_mac, bssid,
                seq_ctrl);
  le16_write(out + IEEE80211_HDR_LEN + 0u, IEEE80211_AUTH_ALG_OPEN);
  le16_write(out + IEEE80211_HDR_LEN + 2u, seq_num);
  le16_write(out + IEEE80211_HDR_LEN + 4u, 0u); /* Status: Success */
  *out_len = IEEE80211_HDR_LEN + 6u;
  return 0;
}

int ieee80211_build_assoc_req(const uint8_t sta_mac[6], const uint8_t bssid[6],
                              const char *ssid, uint8_t akm_mode,
                              uint16_t seq_ctrl, uint8_t *out, size_t cap,
                              size_t *out_len) {
  struct ieee80211_hdr *hdr;
  size_t ssid_len = mac_strlen(ssid);
  size_t rsn_len = 0u;
  size_t pos;

  if (!sta_mac || !bssid || !ssid || !out || !out_len ||
      ssid_len > WIFI_SSID_MAX || cap < IEEE80211_HDR_LEN + 64u) {
    return -1;
  }
  hdr = (struct ieee80211_hdr *)out;
  init_mgmt_hdr(hdr, IEEE80211_FC_SUBTYPE_ASSOC_REQ, bssid, sta_mac, bssid,
                seq_ctrl);
  pos = IEEE80211_HDR_LEN;
  le16_write(out + pos, akm_mode == WIFI_SEC_OPEN ? 0x0001u : 0x0011u);
  pos += 2u;
  le16_write(out + pos, 10u); /* Listen interval */
  pos += 2u;

  out[pos++] = IEEE80211_EID_SSID;
  out[pos++] = (uint8_t)ssid_len;
  mac_copy(out + pos, ssid, ssid_len);
  pos += ssid_len;

  out[pos++] = IEEE80211_EID_RATES;
  out[pos++] = 4u;
  out[pos++] = 0x82u;
  out[pos++] = 0x84u;
  out[pos++] = 0x8Bu;
  out[pos++] = 0x96u;

  if (akm_mode != WIFI_SEC_OPEN) {
    if (ieee80211_build_rsn_ie(akm_mode, out + pos, cap - pos, &rsn_len) != 0) {
      return -1;
    }
    pos += rsn_len;
  }
  *out_len = pos;
  return 0;
}

int ieee80211_build_deauth(const uint8_t dst[6], const uint8_t src[6],
                           const uint8_t bssid[6], uint16_t reason,
                           uint16_t seq_ctrl, uint8_t *out, size_t cap,
                           size_t *out_len) {
  struct ieee80211_hdr *hdr;
  if (!dst || !src || !bssid || !out || !out_len ||
      cap < IEEE80211_HDR_LEN + 2u) {
    return -1;
  }
  hdr = (struct ieee80211_hdr *)out;
  init_mgmt_hdr(hdr, IEEE80211_FC_SUBTYPE_DEAUTH, dst, src, bssid, seq_ctrl);
  le16_write(out + IEEE80211_HDR_LEN, reason);
  *out_len = IEEE80211_HDR_LEN + 2u;
  return 0;
}

int ieee80211_encap_data(const uint8_t sta_mac[6], const uint8_t bssid[6],
                         uint16_t seq_ctrl, const uint8_t *eth_frame,
                         size_t eth_len, uint8_t *out_80211, size_t cap,
                         size_t *out_len) {
  struct ieee80211_hdr *hdr;
  size_t payload_len;
  size_t total;

  if (!sta_mac || !bssid || !eth_frame || !out_80211 || !out_len ||
      eth_len < IEEE80211_ETH_HDR_LEN) {
    return -1;
  }
  payload_len = eth_len - IEEE80211_ETH_HDR_LEN;
  total = IEEE80211_HDR_LEN + IEEE80211_SNAP_LEN + payload_len;
  if (cap < total) return -1;

  hdr = (struct ieee80211_hdr *)out_80211;
  wpa_zeroize(hdr, sizeof(*hdr));
  hdr->frame_ctrl =
      (uint16_t)(IEEE80211_FC_TYPE_DATA | IEEE80211_FC_SUBTYPE_DATA |
                 IEEE80211_FC_TODS);
  /* ToDS: addr1 = BSSID, addr2 = SA (STA), addr3 = DA */
  mac_copy(hdr->addr1, bssid, 6u);
  mac_copy(hdr->addr2, sta_mac, 6u);
  mac_copy(hdr->addr3, eth_frame + 0u, 6u);
  hdr->seq_ctrl = seq_ctrl;

  mac_copy(out_80211 + IEEE80211_HDR_LEN, SNAP_HDR, 6u);
  out_80211[IEEE80211_HDR_LEN + 6u] = eth_frame[12];
  out_80211[IEEE80211_HDR_LEN + 7u] = eth_frame[13];
  if (payload_len > 0u) {
    mac_copy(out_80211 + IEEE80211_HDR_LEN + IEEE80211_SNAP_LEN,
             eth_frame + IEEE80211_ETH_HDR_LEN, payload_len);
  }
  *out_len = total;
  return 0;
}

int ieee80211_decap_data(const uint8_t *frame_80211, size_t frame_len,
                         const uint8_t expected_sta[6], uint8_t *out_eth,
                         size_t cap, size_t *out_len, uint16_t *out_ethertype) {
  const struct ieee80211_hdr *hdr;
  const uint8_t *snap;
  const uint8_t *src_mac;
  const uint8_t *dst_mac;
  size_t payload_len;
  uint16_t fc;

  if (!frame_80211 || !out_eth || !out_len ||
      frame_len < IEEE80211_HDR_LEN + IEEE80211_SNAP_LEN) {
    return -1;
  }
  hdr = (const struct ieee80211_hdr *)frame_80211;
  fc = hdr->frame_ctrl;
  if ((fc & IEEE80211_FC_TYPE_MASK) != IEEE80211_FC_TYPE_DATA) return -1;
  if ((fc & IEEE80211_FC_PROTECTED) != 0u) return -1;

  snap = frame_80211 + IEEE80211_HDR_LEN;
  for (size_t i = 0; i < 6u; ++i) {
    if (snap[i] != SNAP_HDR[i]) return -1;
  }

  /* FromDS: addr1 = DA (STA), addr2 = BSSID, addr3 = SA */
  if ((fc & IEEE80211_FC_FROMDS) != 0u && (fc & IEEE80211_FC_TODS) == 0u) {
    dst_mac = hdr->addr1;
    src_mac = hdr->addr3;
  } else {
    dst_mac = hdr->addr1;
    src_mac = hdr->addr2;
  }

  if (expected_sta && (dst_mac[0] & 0x01u) == 0u &&
      !wpa_ct_equal(dst_mac, expected_sta, 6u)) {
    return -1;
  }

  payload_len = frame_len - IEEE80211_HDR_LEN - IEEE80211_SNAP_LEN;
  if (cap < IEEE80211_ETH_HDR_LEN + payload_len) return -1;

  mac_copy(out_eth + 0u, dst_mac, 6u);
  mac_copy(out_eth + 6u, src_mac, 6u);
  out_eth[12] = snap[6];
  out_eth[13] = snap[7];
  if (payload_len > 0u) {
    mac_copy(out_eth + IEEE80211_ETH_HDR_LEN, snap + IEEE80211_SNAP_LEN,
             payload_len);
  }
  *out_len = IEEE80211_ETH_HDR_LEN + payload_len;
  if (out_ethertype) {
    *out_ethertype = (uint16_t)(((uint16_t)snap[6] << 8) | snap[7]);
  }
  return 0;
}

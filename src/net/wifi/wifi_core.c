#include "net/wifi.h"

#include "drivers/net/rtl8821ce.h"
#include "net/wifi_80211.h"
#include "net/wifi_wpa.h"

#ifndef UNIT_TEST
#include "kernel/log/klog.h"
#include "security/csprng.h"
#endif

#define WIFI_SCAN_CHANNELS 3u
#define WIFI_RX_POLL_ITERS 64u

struct wifi_ctrl_state {
  uint8_t initialized;
  const struct wifi_hw_ops *hw;
  wifi_rx_eth_fn rx_eth_cb;
  struct wifi_status st;
  struct wifi_bss_info scan[WIFI_MAX_SCAN_RESULTS];
  size_t scan_count;
  uint16_t seq_num;
  uint64_t tx_pn;
  uint64_t rx_pn;
  uint64_t gtk_rx_pn;
  struct wpa_supplicant_ctx supp;
  struct wpa_sae_ctx sae;
};

static struct wifi_ctrl_state g_wifi;

static void wifi_copy(void *dst, const void *src, size_t n) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  for (size_t i = 0u; i < n; ++i) d[i] = s[i];
}

static size_t wifi_strlen(const char *s) {
  size_t n = 0u;
  if (!s) return 0u;
  while (s[n] != '\0') ++n;
  return n;
}

static int wifi_streq(const char *a, const char *b) {
  size_t i = 0u;
  if (!a || !b) return 0;
  while (a[i] != '\0' && b[i] != '\0') {
    if (a[i] != b[i]) return 0;
    ++i;
  }
  return a[i] == b[i];
}

static void wifi_strlcpy(char *dst, size_t cap, const char *src) {
  size_t i = 0u;
  if (!dst || cap == 0u) return;
  if (!src) {
    dst[0] = '\0';
    return;
  }
  while (src[i] != '\0' && i + 1u < cap) {
    dst[i] = src[i];
    ++i;
  }
  dst[i] = '\0';
}

static uint16_t wifi_le16(const uint8_t *p) {
  return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static void wifi_put_le16(uint8_t *p, uint16_t v) {
  p[0] = (uint8_t)(v & 0xFFu);
  p[1] = (uint8_t)(v >> 8);
}

static void wifi_fill_random(uint8_t *buf, size_t len) {
#ifndef UNIT_TEST
  csprng_fill(buf, len);
#else
  static uint64_t seed = 0x9E3779B97F4A7C15ULL;
  for (size_t i = 0u; i < len; ++i) {
    seed ^= seed << 13;
    seed ^= seed >> 7;
    seed ^= seed << 17;
    buf[i] = (uint8_t)((seed >> 24) & 0xFFu);
  }
#endif
}

static uint16_t wifi_next_seq(void) {
  uint16_t seq = (uint16_t)((g_wifi.seq_num++ & 0x0FFFu) << 4);
  return seq;
}

static void wifi_record_bss(const struct wifi_bss_info *bss) {
  if (!bss || bss->ssid_len == 0u) return;
  for (size_t i = 0u; i < g_wifi.scan_count; ++i) {
    if (wpa_ct_equal(g_wifi.scan[i].bssid, bss->bssid, 6u)) {
      g_wifi.scan[i] = *bss;
      return;
    }
  }
  if (g_wifi.scan_count < WIFI_MAX_SCAN_RESULTS) {
    g_wifi.scan[g_wifi.scan_count++] = *bss;
  }
}

static int wifi_rx_one(uint8_t *buf, size_t cap, size_t *out_len,
                       int8_t *out_rssi) {
  if (!g_wifi.hw || !g_wifi.hw->rx_80211) return -1;
  int rc = g_wifi.hw->rx_80211(buf, cap, out_len, out_rssi);
  if (rc > 0) g_wifi.st.rx_frames++;
  return rc;
}

static int wifi_tx_raw(const uint8_t *frame, size_t len) {
  if (!g_wifi.hw || !g_wifi.hw->tx_80211) return -1;
  if (g_wifi.hw->tx_80211(frame, len) != 0) return -1;
  g_wifi.st.tx_frames++;
  return 0;
}

int wifi_register_hw(const struct wifi_hw_ops *ops, uint16_t vendor_id,
                     uint16_t device_id, uint8_t bus, uint8_t dev,
                     uint8_t func) {
  if (!ops || !ops->tx_80211 || !ops->rx_80211) return -1;
  wifi_rx_eth_fn prev_cb = g_wifi.rx_eth_cb;
  wpa_zeroize(&g_wifi, sizeof(g_wifi));
  g_wifi.initialized = 1u;
  g_wifi.hw = ops;
  g_wifi.rx_eth_cb = prev_cb;

  if (ops->init && ops->init() != 0) {
    g_wifi.st.state = WIFI_STATE_UNAVAILABLE;
    wifi_strlcpy(g_wifi.st.unavailable_reason,
                 sizeof(g_wifi.st.unavailable_reason), "hardware init failed");
    return -1;
  }

  g_wifi.st.available = 1u;
  g_wifi.st.state = WIFI_STATE_DISCONNECTED;
  wifi_strlcpy(g_wifi.st.driver_name, sizeof(g_wifi.st.driver_name),
               ops->name ? ops->name : "wifi");
  g_wifi.st.pci_vendor = vendor_id;
  g_wifi.st.pci_device = device_id;
  g_wifi.st.pci_bus = bus;
  g_wifi.st.pci_dev = dev;
  g_wifi.st.pci_func = func;
  if (ops->get_mac) (void)ops->get_mac(g_wifi.st.mac);
  return 0;
}

void wifi_unregister_hw(void) {
  (void)wifi_disconnect();
  wpa_supplicant_reset(&g_wifi.supp);
  wpa3_sae_reset(&g_wifi.sae);
  wpa_zeroize(&g_wifi, sizeof(g_wifi));
}

int wifi_init(void) {
  struct rtl8821ce_pci_info pci;
  wifi_rx_eth_fn prev_cb = g_wifi.rx_eth_cb;

  if (g_wifi.initialized && g_wifi.st.available && g_wifi.hw) {
    return 0;
  }

  wpa_zeroize(&g_wifi, sizeof(g_wifi));
  g_wifi.initialized = 1u;
  g_wifi.rx_eth_cb = prev_cb;

  if (rtl8821ce_probe(&pci) == 0 && pci.found) {
    if (wifi_register_hw(rtl8821ce_get_hw_ops(), pci.vendor_id, pci.device_id,
                         pci.bus, pci.device, pci.function) == 0) {
      return 0;
    }
    return -1;
  }

  g_wifi.st.available = 0u;
  g_wifi.st.state = WIFI_STATE_UNAVAILABLE;
  if (pci.unsupported_wifi_found) {
    g_wifi.st.pci_vendor = pci.unsupported_vendor;
    g_wifi.st.pci_device = pci.unsupported_device;
    wifi_strlcpy(g_wifi.st.unavailable_reason,
                 sizeof(g_wifi.st.unavailable_reason), pci.unsupported_name);
  } else {
    wifi_strlcpy(g_wifi.st.unavailable_reason,
                 sizeof(g_wifi.st.unavailable_reason),
                 "no supported WiFi adapter");
  }
#ifndef UNIT_TEST
  klog(KLOG_INFO, "[wifi] No RTL8821CE PCIe WiFi adapter detected.");
#endif
  return -1;
}

void wifi_set_rx_eth_callback(wifi_rx_eth_fn cb) { g_wifi.rx_eth_cb = cb; }

int wifi_scan(struct wifi_bss_info *out, size_t cap, size_t *out_count) {
  static const uint8_t channels[WIFI_SCAN_CHANNELS] = {1u, 6u, 11u};
  uint8_t frame[WIFI_FRAME_MAX];
  uint8_t prev_state = g_wifi.st.state;
  size_t flen = 0u;

  if (!g_wifi.initialized || !g_wifi.st.available || !g_wifi.hw) return -1;
  g_wifi.scan_count = 0u;
  g_wifi.st.state = WIFI_STATE_SCANNING;

  for (size_t c = 0u; c < WIFI_SCAN_CHANNELS; ++c) {
    if (g_wifi.hw->set_channel) (void)g_wifi.hw->set_channel(channels[c]);
    if (ieee80211_build_probe_req(g_wifi.st.mac, "", g_wifi.seq_num++, frame,
                                  sizeof(frame), &flen) == 0) {
      (void)wifi_tx_raw(frame, flen);
    }
    for (uint32_t iter = 0u; iter < 8u; ++iter) {
      size_t rx_len = 0u;
      int8_t rssi = -60;
      if (wifi_rx_one(frame, sizeof(frame), &rx_len, &rssi) <= 0) break;
      struct wifi_bss_info bss;
      if (ieee80211_parse_beacon(frame, rx_len, rssi, &bss) == 0) {
        if (bss.channel == 0u) bss.channel = channels[c];
        wifi_record_bss(&bss);
      }
    }
  }

  g_wifi.st.state =
      prev_state == WIFI_STATE_CONNECTED ? WIFI_STATE_CONNECTED : WIFI_STATE_DISCONNECTED;
  return wifi_get_scan_results(out, cap, out_count);
}

static int wifi_wait_mgmt(uint16_t expected_subtype, const uint8_t bssid[6],
                          uint8_t *out_frame, size_t cap, size_t *out_len) {
  for (uint32_t i = 0u; i < WIFI_RX_POLL_ITERS; ++i) {
    int8_t rssi = 0;
    size_t rx_len = 0u;
    int rc = wifi_rx_one(out_frame, cap, &rx_len, &rssi);
    if (rc < 0) return -1;
    if (rc == 0) continue;
    if (rx_len < IEEE80211_HDR_LEN) continue;
    const struct ieee80211_hdr *hdr = (const struct ieee80211_hdr *)out_frame;
    if ((hdr->frame_ctrl & IEEE80211_FC_TYPE_MASK) != IEEE80211_FC_TYPE_MGMT) {
      continue;
    }
    if ((hdr->frame_ctrl & IEEE80211_FC_SUBTYPE_MASK) != expected_subtype) {
      continue;
    }
    if (!wpa_ct_equal(hdr->addr3, bssid, 6u)) continue;
    *out_len = rx_len;
    g_wifi.st.rssi = rssi;
    return 0;
  }
  return -1;
}

static int wifi_perform_sae(const struct wifi_bss_info *bss,
                            const char *passphrase, uint8_t *frame, size_t cap) {
  uint8_t rand_seed[32], mask_seed[32];
  size_t payload_len = 0u, rx_len = 0u;
  struct ieee80211_hdr *hdr;

  wpa3_sae_init(&g_wifi.sae, g_wifi.st.mac, bss->bssid);
  if (wpa3_sae_derive_pwe(&g_wifi.sae, passphrase, wifi_strlen(passphrase)) != 0) {
    return -1;
  }

  wifi_fill_random(rand_seed, sizeof(rand_seed));
  wifi_fill_random(mask_seed, sizeof(mask_seed));

  hdr = (struct ieee80211_hdr *)frame;
  wpa_zeroize(hdr, sizeof(*hdr));
  hdr->frame_ctrl = IEEE80211_FC_TYPE_MGMT | IEEE80211_FC_SUBTYPE_AUTH;
  wifi_copy(hdr->addr1, bss->bssid, 6u);
  wifi_copy(hdr->addr2, g_wifi.st.mac, 6u);
  wifi_copy(hdr->addr3, bss->bssid, 6u);
  hdr->seq_ctrl = wifi_next_seq();
  wifi_put_le16(frame + IEEE80211_HDR_LEN + 0u, IEEE80211_AUTH_ALG_SAE);
  wifi_put_le16(frame + IEEE80211_HDR_LEN + 2u, 1u); /* Commit */
  wifi_put_le16(frame + IEEE80211_HDR_LEN + 4u, 0u);
  if (wpa3_sae_build_commit(&g_wifi.sae, rand_seed, mask_seed,
                            frame + IEEE80211_HDR_LEN + 6u,
                            cap - (IEEE80211_HDR_LEN + 6u), &payload_len) != 0) {
    wpa_zeroize(rand_seed, sizeof(rand_seed));
    wpa_zeroize(mask_seed, sizeof(mask_seed));
    return -1;
  }
  wpa_zeroize(rand_seed, sizeof(rand_seed));
  wpa_zeroize(mask_seed, sizeof(mask_seed));
  if (wifi_tx_raw(frame, IEEE80211_HDR_LEN + 6u + payload_len) != 0) return -1;

  if (wifi_wait_mgmt(IEEE80211_FC_SUBTYPE_AUTH, bss->bssid, frame, cap,
                     &rx_len) != 0 ||
      rx_len < IEEE80211_HDR_LEN + 6u + WPA_SAE_COMMIT_LEN) {
    return -1;
  }
  if (wifi_le16(frame + IEEE80211_HDR_LEN) != IEEE80211_AUTH_ALG_SAE ||
      wifi_le16(frame + IEEE80211_HDR_LEN + 2u) != 1u ||
      wifi_le16(frame + IEEE80211_HDR_LEN + 4u) != 0u) {
    return -1;
  }
  if (wpa3_sae_process_commit(&g_wifi.sae, frame + IEEE80211_HDR_LEN + 6u,
                              rx_len - IEEE80211_HDR_LEN - 6u) != 0) {
    return -1;
  }

  wpa_zeroize(hdr, sizeof(*hdr));
  hdr->frame_ctrl = IEEE80211_FC_TYPE_MGMT | IEEE80211_FC_SUBTYPE_AUTH;
  wifi_copy(hdr->addr1, bss->bssid, 6u);
  wifi_copy(hdr->addr2, g_wifi.st.mac, 6u);
  wifi_copy(hdr->addr3, bss->bssid, 6u);
  hdr->seq_ctrl = wifi_next_seq();
  wifi_put_le16(frame + IEEE80211_HDR_LEN + 0u, IEEE80211_AUTH_ALG_SAE);
  wifi_put_le16(frame + IEEE80211_HDR_LEN + 2u, 2u); /* Confirm */
  wifi_put_le16(frame + IEEE80211_HDR_LEN + 4u, 0u);
  if (wpa3_sae_build_confirm(&g_wifi.sae, frame + IEEE80211_HDR_LEN + 6u,
                             cap - (IEEE80211_HDR_LEN + 6u), &payload_len) != 0) {
    return -1;
  }
  if (wifi_tx_raw(frame, IEEE80211_HDR_LEN + 6u + payload_len) != 0) return -1;

  if (wifi_wait_mgmt(IEEE80211_FC_SUBTYPE_AUTH, bss->bssid, frame, cap,
                     &rx_len) != 0 ||
      rx_len < IEEE80211_HDR_LEN + 6u + WPA_SAE_CONFIRM_LEN) {
    return -1;
  }
  if (wifi_le16(frame + IEEE80211_HDR_LEN) != IEEE80211_AUTH_ALG_SAE ||
      wifi_le16(frame + IEEE80211_HDR_LEN + 2u) != 2u ||
      wifi_le16(frame + IEEE80211_HDR_LEN + 4u) != 0u) {
    return -1;
  }
  return wpa3_sae_process_confirm(&g_wifi.sae, frame + IEEE80211_HDR_LEN + 6u,
                                  rx_len - IEEE80211_HDR_LEN - 6u);
}

static int wifi_perform_4way_handshake(uint8_t *frame, size_t cap) {
  uint8_t eth_buf[WIFI_FRAME_MAX];
  uint8_t eapol_out[WPA_EAPOL_HDR_LEN + WPA_EAPOL_MAX_KEYDATA];
  uint8_t frame_out[WIFI_FRAME_MAX];
  int saw_msg1 = 0;

  for (uint32_t i = 0u; i < WIFI_RX_POLL_ITERS; ++i) {
    size_t rx_len = 0u, eth_len = 0u, out_len = 0u, tx_len = 0u;
    uint16_t etype = 0u;
    int8_t rssi = 0;
    int rc = wifi_rx_one(frame, cap, &rx_len, &rssi);
    if (rc < 0) return -1;
    if (rc == 0) continue;
    if (ieee80211_decap_data(frame, rx_len, g_wifi.st.mac, eth_buf,
                             sizeof(eth_buf), &eth_len, &etype) != 0 ||
        etype != IEEE80211_ETHERTYPE_EAPOL) {
      continue;
    }
    if (wpa_supplicant_process_eapol(&g_wifi.supp,
                                     eth_buf + IEEE80211_ETH_HDR_LEN,
                                     eth_len - IEEE80211_ETH_HDR_LEN, eapol_out,
                                     sizeof(eapol_out), &out_len) != 0) {
      return -1;
    }
    if (out_len == 0u) continue;
    /* Build Ethernet frame carrying EAPOL-Key reply */
    wifi_copy(eth_buf + 0u, g_wifi.st.bssid, 6u);
    wifi_copy(eth_buf + 6u, g_wifi.st.mac, 6u);
    eth_buf[12] = (uint8_t)(IEEE80211_ETHERTYPE_EAPOL >> 8);
    eth_buf[13] = (uint8_t)(IEEE80211_ETHERTYPE_EAPOL & 0xFFu);
    wifi_copy(eth_buf + IEEE80211_ETH_HDR_LEN, eapol_out, out_len);
    if (ieee80211_encap_data(g_wifi.st.mac, g_wifi.st.bssid, wifi_next_seq(),
                             eth_buf, IEEE80211_ETH_HDR_LEN + out_len,
                             frame_out, sizeof(frame_out), &tx_len) != 0 ||
        wifi_tx_raw(frame_out, tx_len) != 0) {
      return -1;
    }
    if (!saw_msg1 && g_wifi.supp.state == WPA_SUPP_WAIT_MSG3) saw_msg1 = 1;
    if (g_wifi.supp.state == WPA_SUPP_COMPLETED) return 0;
  }
  return -1;
}

int wifi_connect(const char *ssid, const char *passphrase) {
  struct wifi_bss_info target;
  uint8_t frame[WIFI_FRAME_MAX];
  uint8_t snonce[WPA_NONCE_LEN];
  size_t flen = 0u, rx_len = 0u;
  int found = 0;

  if (!g_wifi.initialized || !g_wifi.st.available || !g_wifi.hw || !ssid ||
      ssid[0] == '\0' || wifi_strlen(ssid) > WIFI_SSID_MAX) {
    return -1;
  }

  (void)wifi_disconnect();
  if (g_wifi.scan_count == 0u) (void)wifi_scan(NULL, 0u, NULL);
  for (size_t i = 0u; i < g_wifi.scan_count; ++i) {
    if (wifi_streq(g_wifi.scan[i].ssid, ssid)) {
      target = g_wifi.scan[i];
      found = 1;
      break;
    }
  }
  if (!found) return -1;
  if (target.security != WIFI_SEC_OPEN &&
      (!passphrase || passphrase[0] == '\0' ||
       wifi_strlen(passphrase) > WIFI_PASS_MAX)) {
    return -1;
  }

  if (g_wifi.hw->set_channel && target.channel > 0u) {
    (void)g_wifi.hw->set_channel(target.channel);
  }
  wifi_copy(g_wifi.st.bssid, target.bssid, 6u);
  wifi_strlcpy(g_wifi.st.ssid, sizeof(g_wifi.st.ssid), target.ssid);
  g_wifi.st.channel = target.channel;
  g_wifi.st.security = target.security;
  g_wifi.st.rssi = target.rssi;

  g_wifi.st.state = WIFI_STATE_AUTHENTICATING;
  if (target.security == WIFI_SEC_WPA3_SAE) {
    if (wifi_perform_sae(&target, passphrase, frame, sizeof(frame)) != 0) {
      goto fail;
    }
  } else {
    if (ieee80211_build_auth_open(g_wifi.st.mac, target.bssid, 1u,
                                  wifi_next_seq(), frame, sizeof(frame),
                                  &flen) != 0 ||
        wifi_tx_raw(frame, flen) != 0 ||
        wifi_wait_mgmt(IEEE80211_FC_SUBTYPE_AUTH, target.bssid, frame,
                       sizeof(frame), &rx_len) != 0 ||
        rx_len < IEEE80211_HDR_LEN + 6u ||
        wifi_le16(frame + IEEE80211_HDR_LEN + 4u) != 0u) {
      goto fail;
    }
  }

  g_wifi.st.state = WIFI_STATE_ASSOCIATING;
  if (ieee80211_build_assoc_req(g_wifi.st.mac, target.bssid, target.ssid,
                                target.security, wifi_next_seq(), frame,
                                sizeof(frame), &flen) != 0 ||
      wifi_tx_raw(frame, flen) != 0 ||
      wifi_wait_mgmt(IEEE80211_FC_SUBTYPE_ASSOC_RESP, target.bssid, frame,
                     sizeof(frame), &rx_len) != 0 ||
      rx_len < IEEE80211_HDR_LEN + 6u ||
      wifi_le16(frame + IEEE80211_HDR_LEN + 2u) != 0u) {
    goto fail;
  }

  if (target.security != WIFI_SEC_OPEN) {
    g_wifi.st.state = WIFI_STATE_HANDSHAKING;
    wifi_fill_random(snonce, sizeof(snonce));
    int rc = (target.security == WIFI_SEC_WPA3_SAE)
                 ? wpa_supplicant_set_wpa3_pmk(&g_wifi.supp, g_wifi.st.mac,
                                               target.bssid, g_wifi.sae.pmk,
                                               snonce)
                 : wpa_supplicant_set_wpa2_psk(&g_wifi.supp, g_wifi.st.mac,
                                               target.bssid, target.ssid,
                                               passphrase, snonce);
    wpa_zeroize(snonce, sizeof(snonce));
    if (rc != 0 || wifi_perform_4way_handshake(frame, sizeof(frame)) != 0) {
      goto fail;
    }
    if (g_wifi.hw->set_key) {
      (void)g_wifi.hw->set_key(0u, 1, target.bssid, g_wifi.supp.ptk.tk);
      if (g_wifi.supp.gtk.valid) {
        (void)g_wifi.hw->set_key(g_wifi.supp.gtk.key_id, 0, target.bssid,
                                 g_wifi.supp.gtk.key);
      }
    }
    g_wifi.st.handshake_completed = 1u;
  }

  g_wifi.tx_pn = 0u;
  g_wifi.rx_pn = 0u;
  g_wifi.gtk_rx_pn = 0u;
  g_wifi.st.state = WIFI_STATE_CONNECTED;
  return 0;

fail:
  (void)wifi_disconnect();
  return -1;
}

int wifi_disconnect(void) {
  uint8_t deauth[IEEE80211_HDR_LEN + 2u];
  size_t dlen = 0u;

  if (!g_wifi.initialized) return -1;
  if (g_wifi.hw && g_wifi.st.available &&
      g_wifi.st.state >= WIFI_STATE_AUTHENTICATING) {
    if (ieee80211_build_deauth(g_wifi.st.bssid, g_wifi.st.mac,
                               g_wifi.st.bssid, 3u, wifi_next_seq(), deauth,
                               sizeof(deauth), &dlen) == 0) {
      (void)wifi_tx_raw(deauth, dlen);
    }
  }
  wpa_supplicant_reset(&g_wifi.supp);
  wpa3_sae_reset(&g_wifi.sae);
  g_wifi.tx_pn = 0u;
  g_wifi.rx_pn = 0u;
  g_wifi.gtk_rx_pn = 0u;
  g_wifi.st.handshake_completed = 0u;
  g_wifi.st.security = WIFI_SEC_OPEN;
  g_wifi.st.channel = 0u;
  wpa_zeroize(g_wifi.st.ssid, sizeof(g_wifi.st.ssid));
  wpa_zeroize(g_wifi.st.bssid, sizeof(g_wifi.st.bssid));
  g_wifi.st.state =
      g_wifi.st.available ? WIFI_STATE_DISCONNECTED : WIFI_STATE_UNAVAILABLE;
  return 0;
}

int wifi_poll_eth(uint8_t *out_eth, size_t cap, uint16_t *out_len) {
  uint8_t raw[WIFI_FRAME_MAX];
  uint8_t plain[WIFI_FRAME_MAX];

  if (!g_wifi.initialized || !g_wifi.st.available || !g_wifi.hw || !out_eth ||
      !out_len) {
    return 0;
  }

  for (uint32_t iter = 0u; iter < 32u; ++iter) {
    size_t rx_len = 0u, dec_len = 0u, eth_len = 0u;
    int8_t rssi = 0;
    const uint8_t *data_ptr = raw;
    size_t data_len;
    uint16_t fc, etype = 0u;

    int rc = wifi_rx_one(raw, sizeof(raw), &rx_len, &rssi);
    if (rc <= 0) break;
    if (rx_len < IEEE80211_HDR_LEN) continue;
    fc = wifi_le16(raw);
    if ((fc & IEEE80211_FC_TYPE_MASK) != IEEE80211_FC_TYPE_DATA) continue;
    if (g_wifi.st.state != WIFI_STATE_CONNECTED) continue;

    data_len = rx_len;
    if (g_wifi.st.security != WIFI_SEC_OPEN) {
      const struct ieee80211_hdr *hdr = (const struct ieee80211_hdr *)raw;
      int is_mcast = (hdr->addr1[0] & 0x01u) != 0u;
      const uint8_t *key = is_mcast ? g_wifi.supp.gtk.key : g_wifi.supp.ptk.tk;
      uint64_t *pn_ref = is_mcast ? &g_wifi.gtk_rx_pn : &g_wifi.rx_pn;
      if ((fc & IEEE80211_FC_PROTECTED) == 0u ||
          (is_mcast && !g_wifi.supp.gtk.valid)) {
        continue;
      }
      int crc = wifi_ccmp_decrypt(key, raw, rx_len, pn_ref, plain,
                                  sizeof(plain), &dec_len, NULL);
      if (crc == -2) {
        g_wifi.st.rx_replay_drops++;
        continue;
      }
      if (crc != 0) {
        g_wifi.st.rx_mic_errors++;
        continue;
      }
      g_wifi.st.rx_decrypted++;
      data_ptr = plain;
      data_len = dec_len;
    }

    if (ieee80211_decap_data(data_ptr, data_len, g_wifi.st.mac, out_eth, cap,
                             &eth_len, &etype) == 0 &&
        etype != IEEE80211_ETHERTYPE_EAPOL && eth_len <= 0xFFFFu) {
      *out_len = (uint16_t)eth_len;
      return 1;
    }
  }
  return 0;
}

int wifi_poll(void) {
  uint8_t eth[WIFI_FRAME_MAX];
  uint16_t eth_len = 0u;
  int delivered = 0;

  while (delivered < 32 && wifi_poll_eth(eth, sizeof(eth), &eth_len) > 0) {
    if (g_wifi.rx_eth_cb) (void)g_wifi.rx_eth_cb(eth, eth_len);
    delivered++;
  }
  return delivered;
}

int wifi_send_eth(const uint8_t *eth_frame, size_t len) {
  uint8_t plain[WIFI_FRAME_MAX];
  uint8_t enc[WIFI_FRAME_MAX];
  size_t plen = 0u, elen = 0u;

  if (!g_wifi.initialized || !g_wifi.st.available || !g_wifi.hw ||
      g_wifi.st.state != WIFI_STATE_CONNECTED) {
    return -1;
  }
  if (ieee80211_encap_data(g_wifi.st.mac, g_wifi.st.bssid, wifi_next_seq(),
                           eth_frame, len, plain, sizeof(plain), &plen) != 0) {
    return -1;
  }
  if (g_wifi.st.security == WIFI_SEC_OPEN) {
    return wifi_tx_raw(plain, plen);
  }
  g_wifi.tx_pn++;
  if (wifi_ccmp_encrypt(g_wifi.supp.ptk.tk, 0u, g_wifi.tx_pn, plain, plen, enc,
                        sizeof(enc), &elen) != 0) {
    return -1;
  }
  if (wifi_tx_raw(enc, elen) != 0) return -1;
  g_wifi.st.tx_encrypted++;
  return 0;
}

int wifi_get_status(struct wifi_status *out) {
  if (!out) return -1;
  *out = g_wifi.st;
  return 0;
}

int wifi_get_scan_results(struct wifi_bss_info *out, size_t cap,
                          size_t *out_count) {
  size_t n = g_wifi.scan_count;
  if (out_count) *out_count = n;
  if (out && cap > 0u) {
    size_t copy_n = n < cap ? n : cap;
    for (size_t i = 0u; i < copy_n; ++i) out[i] = g_wifi.scan[i];
  }
  return 0;
}

int wifi_is_connected(void) {
  return g_wifi.initialized && g_wifi.st.state == WIFI_STATE_CONNECTED;
}

int wifi_driver_available(void) {
  return g_wifi.initialized && g_wifi.st.available;
}

const char *wifi_security_name(uint8_t security) {
  switch (security) {
  case WIFI_SEC_OPEN: return "OPEN";
  case WIFI_SEC_WPA2_PSK: return "WPA2-PSK";
  case WIFI_SEC_WPA2_PSK_SHA256: return "WPA2-PSK-SHA256";
  case WIFI_SEC_WPA3_SAE: return "WPA3-SAE";
  default: return "UNKNOWN";
  }
}

const char *wifi_state_name(uint8_t state) {
  switch (state) {
  case WIFI_STATE_UNAVAILABLE: return "unavailable";
  case WIFI_STATE_DISCONNECTED: return "disconnected";
  case WIFI_STATE_SCANNING: return "scanning";
  case WIFI_STATE_AUTHENTICATING: return "authenticating";
  case WIFI_STATE_ASSOCIATING: return "associating";
  case WIFI_STATE_HANDSHAKING: return "handshaking";
  case WIFI_STATE_CONNECTED: return "connected";
  default: return "unknown";
  }
}

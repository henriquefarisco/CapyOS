#include "drivers/net/rtl8821ce.h"
#include "net/internal/stack_services.h"
#include "net/wifi.h"
#include "net/wifi_80211.h"
#include "net/wifi_wpa.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int g_failures = 0;

static void check(int cond, const char *name) {
  if (!cond) {
    printf("[FAIL] %s\n", name);
    g_failures++;
  }
}

static uint16_t le16_get(const uint8_t *p) {
  return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static void le16_put(uint8_t *p, uint16_t v) {
  p[0] = (uint8_t)(v & 0xFFu);
  p[1] = (uint8_t)(v >> 8);
}

static uint16_t be16_get(const uint8_t *p) {
  return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static void be16_put(uint8_t *p, uint16_t v) {
  p[0] = (uint8_t)(v >> 8);
  p[1] = (uint8_t)(v & 0xFFu);
}

static uint16_t ip_checksum(const uint8_t *data, size_t len) {
  uint32_t sum = 0u;
  for (size_t i = 0u; i + 1u < len; i += 2u) {
    sum += (uint32_t)(((uint16_t)data[i] << 8) | data[i + 1u]);
  }
  if (len & 1u) sum += (uint32_t)((uint16_t)data[len - 1u] << 8);
  while (sum >> 16) sum = (sum & 0xFFFFu) + (sum >> 16);
  return (uint16_t)~sum;
}

#define SIM_QUEUE_CAP 16u

struct sim_ap_state {
  uint8_t ap_mac[6];
  uint8_t sta_mac[6];
  const char *ssid;
  const char *passphrase;
  uint8_t security;
  uint8_t channel;
  uint8_t cur_channel;
  uint8_t anonce[32];
  uint8_t snonce[32];
  uint8_t gtk[16];
  uint8_t pmk[32];
  struct wpa_ptk ptk;
  struct wpa_sae_ctx sae;
  uint64_t ap_tx_pn;
  uint64_t ap_rx_pn;
  uint64_t replay;
  int associated;
  int wpa_ready;
  int forge_msg3_mic;
  int stale_msg3_replay;
  int force_replay_ccmp_once;
  int corrupt_ccmp_once;
  uint8_t last_ap_ccmp[WIFI_FRAME_MAX];
  size_t last_ap_ccmp_len;
  uint8_t last_rx_eth[WIFI_FRAME_MAX];
  size_t last_rx_eth_len;
  uint8_t rxq[SIM_QUEUE_CAP][WIFI_FRAME_MAX];
  size_t rxq_len[SIM_QUEUE_CAP];
  size_t rxq_head;
  size_t rxq_tail;
  size_t rxq_count;
  uint32_t dhcp_leases;
};

static struct sim_ap_state g_ap;

static void sim_push_rx(const uint8_t *frame, size_t len) {
  if (g_ap.rxq_count >= SIM_QUEUE_CAP || len > WIFI_FRAME_MAX) return;
  memcpy(g_ap.rxq[g_ap.rxq_tail], frame, len);
  g_ap.rxq_len[g_ap.rxq_tail] = len;
  g_ap.rxq_tail = (g_ap.rxq_tail + 1u) % SIM_QUEUE_CAP;
  g_ap.rxq_count++;
}

static void sim_send_beacon(void) {
  uint8_t f[256];
  struct ieee80211_hdr *hdr = (struct ieee80211_hdr *)f;
  size_t pos = IEEE80211_HDR_LEN, rsn_len = 0u, slen = strlen(g_ap.ssid);
  memset(f, 0, sizeof(f));
  hdr->frame_ctrl = IEEE80211_FC_TYPE_MGMT | IEEE80211_FC_SUBTYPE_PROBE_RESP;
  memcpy(hdr->addr1, g_ap.sta_mac, 6u);
  memcpy(hdr->addr2, g_ap.ap_mac, 6u);
  memcpy(hdr->addr3, g_ap.ap_mac, 6u);
  le16_put(f + pos + 8u, 100u);
  le16_put(f + pos + 10u, g_ap.security == WIFI_SEC_OPEN ? 0x0001u : 0x0011u);
  pos += 12u;
  f[pos++] = IEEE80211_EID_SSID;
  f[pos++] = (uint8_t)slen;
  memcpy(f + pos, g_ap.ssid, slen);
  pos += slen;
  f[pos++] = IEEE80211_EID_DS_PARAM;
  f[pos++] = 1u;
  f[pos++] = g_ap.channel;
  if (g_ap.security != WIFI_SEC_OPEN) {
    ieee80211_build_rsn_ie(g_ap.security, f + pos, sizeof(f) - pos, &rsn_len);
    pos += rsn_len;
  }
  sim_push_rx(f, pos);
}

static void sim_send_eapol(const struct wpa_eapol_key_frame *kf, int sign_mic) {
  uint8_t eapol[WPA_EAPOL_HDR_LEN + WPA_EAPOL_MAX_KEYDATA];
  uint8_t eth[WIFI_FRAME_MAX];
  uint8_t dot11[WIFI_FRAME_MAX];
  size_t elen = 0u, dlen = 0u;
  wpa_eapol_build(kf, eapol, sizeof(eapol), &elen);
  if (sign_mic) {
    wpa_eapol_compute_mic(kf->key_info, g_ap.ptk.kck, eapol, elen,
                          eapol + 81u);
    if (g_ap.forge_msg3_mic) eapol[81] ^= 0xFFu;
  }
  memcpy(eth + 0u, g_ap.sta_mac, 6u);
  memcpy(eth + 6u, g_ap.ap_mac, 6u);
  be16_put(eth + 12u, IEEE80211_ETHERTYPE_EAPOL);
  memcpy(eth + 14u, eapol, elen);
  ieee80211_encap_data(g_ap.ap_mac, g_ap.ap_mac, 0u, eth, 14u + elen, dot11,
                       sizeof(dot11), &dlen);
  struct ieee80211_hdr *h = (struct ieee80211_hdr *)dot11;
  h->frame_ctrl = IEEE80211_FC_TYPE_DATA | IEEE80211_FC_FROMDS;
  memcpy(h->addr1, g_ap.sta_mac, 6u);
  memcpy(h->addr2, g_ap.ap_mac, 6u);
  memcpy(h->addr3, g_ap.ap_mac, 6u);
  sim_push_rx(dot11, dlen);
}

static void sim_send_ccmp_to_sta(const uint8_t *eth, size_t eth_len) {
  uint8_t plain[WIFI_FRAME_MAX], enc[WIFI_FRAME_MAX];
  size_t plen = 0u, elen = 0u;
  ieee80211_encap_data(g_ap.ap_mac, g_ap.ap_mac, 0u, eth, eth_len, plain,
                       sizeof(plain), &plen);
  struct ieee80211_hdr *h = (struct ieee80211_hdr *)plain;
  h->frame_ctrl = IEEE80211_FC_TYPE_DATA | IEEE80211_FC_FROMDS;
  memcpy(h->addr1, g_ap.sta_mac, 6u);
  memcpy(h->addr2, g_ap.ap_mac, 6u);
  memcpy(h->addr3, g_ap.ap_mac, 6u);
  g_ap.ap_tx_pn++;
  wifi_ccmp_encrypt(g_ap.ptk.tk, 0u, g_ap.ap_tx_pn, plain, plen, enc,
                    sizeof(enc), &elen);
  memcpy(g_ap.last_ap_ccmp, enc, elen);
  g_ap.last_ap_ccmp_len = elen;
  if (g_ap.corrupt_ccmp_once) {
    enc[elen - 1u] ^= 0x01u;
    g_ap.corrupt_ccmp_once = 0;
  }
  sim_push_rx(enc, elen);
  if (g_ap.force_replay_ccmp_once) {
    sim_push_rx(g_ap.last_ap_ccmp, g_ap.last_ap_ccmp_len);
    g_ap.force_replay_ccmp_once = 0;
  }
}

static void sim_handle_dhcp_or_data(const uint8_t *eth, size_t eth_len) {
  memcpy(g_ap.last_rx_eth, eth, eth_len);
  g_ap.last_rx_eth_len = eth_len;
  if (eth_len < 14u + 20u + 8u + 240u) return;
  if (be16_get(eth + 12u) != 0x0800u) return;
  const uint8_t *ip = eth + 14u;
  if (ip[9] != 17u) return;
  const uint8_t *udp = ip + 20u;
  if (be16_get(udp) != 68u || be16_get(udp + 2u) != 67u) return;

  const uint8_t *bootp = udp + 8u;
  const uint8_t *opts = bootp + 240u;
  uint8_t msg_type = 0u;
  size_t bootp_len = eth_len - 14u - 20u - 8u;
  for (size_t i = 240u; i < bootp_len;) {
    uint8_t code = bootp[i++];
    if (code == 255u) break;
    if (code == 0u) continue;
    if (i >= bootp_len) break;
    uint8_t olen = bootp[i++];
    if (code == 53u && olen >= 1u && i < bootp_len) msg_type = bootp[i];
    i += olen;
  }
  (void)opts;
  if (msg_type != NET_DHCP_MSG_DISCOVER && msg_type != NET_DHCP_MSG_REQUEST) {
    return;
  }

  uint8_t reply_eth[14u + 20u + 8u + 300u];
  memset(reply_eth, 0, sizeof(reply_eth));
  memcpy(reply_eth + 0u, g_ap.sta_mac, 6u);
  memcpy(reply_eth + 6u, g_ap.ap_mac, 6u);
  be16_put(reply_eth + 12u, 0x0800u);

  uint8_t *rip = reply_eth + 14u;
  uint8_t *rudp = rip + 20u;
  uint8_t *rbp = rudp + 8u;
  rip[0] = 0x45u;
  be16_put(rip + 2u, 20u + 8u + 300u);
  rip[8] = 64u;
  rip[9] = 17u;
  rip[12] = 192u; rip[13] = 168u; rip[14] = 42u; rip[15] = 1u;
  rip[16] = 255u; rip[17] = 255u; rip[18] = 255u; rip[19] = 255u;
  be16_put(rip + 10u, ip_checksum(rip, 20u));

  be16_put(rudp + 0u, 67u);
  be16_put(rudp + 2u, 68u);
  be16_put(rudp + 4u, 8u + 300u);

  rbp[0] = 2u; /* BOOTREPLY */
  rbp[1] = 1u;
  rbp[2] = 6u;
  memcpy(rbp + 4u, bootp + 4u, 4u); /* xid */
  rbp[16] = 192u; rbp[17] = 168u; rbp[18] = 42u; rbp[19] = 50u; /* yiaddr */
  memcpy(rbp + 28u, g_ap.sta_mac, 6u);
  rbp[236] = 99u; rbp[237] = 130u; rbp[238] = 83u; rbp[239] = 99u;

  size_t o = 240u;
  rbp[o++] = 53u; rbp[o++] = 1u;
  rbp[o++] = (msg_type == NET_DHCP_MSG_DISCOVER) ? NET_DHCP_MSG_OFFER
                                                 : NET_DHCP_MSG_ACK;
  rbp[o++] = 54u; rbp[o++] = 4u;
  rbp[o++] = 192u; rbp[o++] = 168u; rbp[o++] = 42u; rbp[o++] = 1u;
  rbp[o++] = 1u; rbp[o++] = 4u;
  rbp[o++] = 255u; rbp[o++] = 255u; rbp[o++] = 255u; rbp[o++] = 0u;
  rbp[o++] = 3u; rbp[o++] = 4u;
  rbp[o++] = 192u; rbp[o++] = 168u; rbp[o++] = 42u; rbp[o++] = 1u;
  rbp[o++] = 6u; rbp[o++] = 4u;
  rbp[o++] = 192u; rbp[o++] = 168u; rbp[o++] = 42u; rbp[o++] = 1u;
  rbp[o++] = 255u;

  if (msg_type == NET_DHCP_MSG_REQUEST) g_ap.dhcp_leases++;
  sim_send_ccmp_to_sta(reply_eth, sizeof(reply_eth));
}

static int sim_init(void) { return 0; }
static int sim_set_channel(uint8_t ch) { g_ap.cur_channel = ch; return 0; }
static int sim_get_mac(uint8_t out[6]) { memcpy(out, g_ap.sta_mac, 6u); return 0; }

static int sim_tx(const uint8_t *frame, size_t len) {
  if (!frame || len < IEEE80211_HDR_LEN) return -1;
  uint16_t fc = le16_get(frame);
  uint16_t type = (uint16_t)(fc & IEEE80211_FC_TYPE_MASK);
  uint16_t sub = (uint16_t)(fc & IEEE80211_FC_SUBTYPE_MASK);

  if (type == IEEE80211_FC_TYPE_MGMT && sub == IEEE80211_FC_SUBTYPE_PROBE_REQ) {
    if (g_ap.cur_channel == g_ap.channel) sim_send_beacon();
    return 0;
  }

  if (type == IEEE80211_FC_TYPE_MGMT && sub == IEEE80211_FC_SUBTYPE_AUTH) {
    uint16_t alg = le16_get(frame + IEEE80211_HDR_LEN);
    uint16_t seq = le16_get(frame + IEEE80211_HDR_LEN + 2u);
    uint8_t r[256];
    struct ieee80211_hdr *h = (struct ieee80211_hdr *)r;
    memset(r, 0, sizeof(r));
    h->frame_ctrl = IEEE80211_FC_TYPE_MGMT | IEEE80211_FC_SUBTYPE_AUTH;
    memcpy(h->addr1, g_ap.sta_mac, 6u);
    memcpy(h->addr2, g_ap.ap_mac, 6u);
    memcpy(h->addr3, g_ap.ap_mac, 6u);

    if (alg == IEEE80211_AUTH_ALG_OPEN) {
      le16_put(r + IEEE80211_HDR_LEN + 0u, IEEE80211_AUTH_ALG_OPEN);
      le16_put(r + IEEE80211_HDR_LEN + 2u, 2u);
      le16_put(r + IEEE80211_HDR_LEN + 4u, 0u);
      sim_push_rx(r, IEEE80211_HDR_LEN + 6u);
      return 0;
    }
    if (alg == IEEE80211_AUTH_ALG_SAE && seq == 1u) {
      uint8_t ar[32] = {0x91u}, am[32] = {0x92u};
      size_t out_len = 0u;
      wpa3_sae_init(&g_ap.sae, g_ap.sta_mac, g_ap.ap_mac);
      wpa3_sae_derive_pwe(&g_ap.sae, g_ap.passphrase, strlen(g_ap.passphrase));
      wpa3_sae_build_commit(&g_ap.sae, ar, am, r + IEEE80211_HDR_LEN + 6u,
                            sizeof(r) - IEEE80211_HDR_LEN - 6u, &out_len);
      wpa3_sae_process_commit(&g_ap.sae, frame + IEEE80211_HDR_LEN + 6u,
                              len - IEEE80211_HDR_LEN - 6u);
      le16_put(r + IEEE80211_HDR_LEN + 0u, IEEE80211_AUTH_ALG_SAE);
      le16_put(r + IEEE80211_HDR_LEN + 2u, 1u);
      le16_put(r + IEEE80211_HDR_LEN + 4u, 0u);
      sim_push_rx(r, IEEE80211_HDR_LEN + 6u + out_len);
      return 0;
    }
    if (alg == IEEE80211_AUTH_ALG_SAE && seq == 2u) {
      size_t out_len = 0u;
      wpa3_sae_process_confirm(&g_ap.sae, frame + IEEE80211_HDR_LEN + 6u,
                               len - IEEE80211_HDR_LEN - 6u);
      wpa3_sae_build_confirm(&g_ap.sae, r + IEEE80211_HDR_LEN + 6u,
                             sizeof(r) - IEEE80211_HDR_LEN - 6u, &out_len);
      le16_put(r + IEEE80211_HDR_LEN + 0u, IEEE80211_AUTH_ALG_SAE);
      le16_put(r + IEEE80211_HDR_LEN + 2u, 2u);
      le16_put(r + IEEE80211_HDR_LEN + 4u, 0u);
      memcpy(g_ap.pmk, g_ap.sae.pmk, 32u);
      sim_push_rx(r, IEEE80211_HDR_LEN + 6u + out_len);
      return 0;
    }
  }

  if (type == IEEE80211_FC_TYPE_MGMT && sub == IEEE80211_FC_SUBTYPE_ASSOC_REQ) {
    uint8_t r[64];
    struct ieee80211_hdr *h = (struct ieee80211_hdr *)r;
    memset(r, 0, sizeof(r));
    h->frame_ctrl = IEEE80211_FC_TYPE_MGMT | IEEE80211_FC_SUBTYPE_ASSOC_RESP;
    memcpy(h->addr1, g_ap.sta_mac, 6u);
    memcpy(h->addr2, g_ap.ap_mac, 6u);
    memcpy(h->addr3, g_ap.ap_mac, 6u);
    le16_put(r + IEEE80211_HDR_LEN + 2u, 0u);
    le16_put(r + IEEE80211_HDR_LEN + 4u, 1u);
    sim_push_rx(r, IEEE80211_HDR_LEN + 6u);
    g_ap.associated = 1;

    if (g_ap.security != WIFI_SEC_OPEN) {
      if (g_ap.security == WIFI_SEC_WPA2_PSK) {
        wpa_pbkdf2_sha1(g_ap.passphrase, strlen(g_ap.passphrase),
                        (const uint8_t *)g_ap.ssid, strlen(g_ap.ssid), 4096u,
                        g_ap.pmk);
      }
      struct wpa_eapol_key_frame m1;
      uint16_t dver = g_ap.security == WIFI_SEC_WPA2_PSK ? 2u : 3u;
      wpa_zeroize(&m1, sizeof(m1));
      m1.version = WPA_EAPOL_VERSION;
      m1.packet_type = WPA_EAPOL_TYPE_KEY;
      m1.descriptor_type = WPA_EAPOL_DESC_RSN;
      m1.key_info = (uint16_t)(dver | WPA_KEY_INFO_PAIRWISE | WPA_KEY_INFO_ACK);
      m1.key_len = 16u;
      m1.replay_counter = ++g_ap.replay;
      memcpy(m1.nonce, g_ap.anonce, 32u);
      sim_send_eapol(&m1, 0);
    }
    return 0;
  }

  if (type == IEEE80211_FC_TYPE_DATA) {
    uint8_t dec[WIFI_FRAME_MAX], eth[WIFI_FRAME_MAX];
    const uint8_t *plain_ptr = frame;
    size_t plain_len = len, eth_len = 0u;
    uint16_t etype = 0u;

    if (fc & IEEE80211_FC_PROTECTED) {
      if (wifi_ccmp_decrypt(g_ap.ptk.tk, frame, len, &g_ap.ap_rx_pn, dec,
                            sizeof(dec), &plain_len, NULL) != 0) {
        return -1;
      }
      plain_ptr = dec;
    }
    if (ieee80211_decap_data(plain_ptr, plain_len, NULL, eth, sizeof(eth),
                             &eth_len, &etype) != 0) {
      return -1;
    }
    if (etype == IEEE80211_ETHERTYPE_EAPOL) {
      struct wpa_eapol_key_frame rx;
      if (wpa_eapol_parse(eth + 14u, eth_len - 14u, &rx) != 0) return -1;
      if ((rx.key_info & WPA_KEY_INFO_SECURE) == 0u) {
        memcpy(g_ap.snonce, rx.nonce, 32u);
        wpa_derive_ptk(g_ap.security, g_ap.pmk, g_ap.ap_mac, g_ap.sta_mac,
                       g_ap.anonce, g_ap.snonce, &g_ap.ptk);
        if (wpa_eapol_verify_mic(g_ap.ptk.kck, eth + 14u, eth_len - 14u) != 0) {
          return -1;
        }
        uint8_t gtk_kde[24];
        memset(gtk_kde, 0, sizeof(gtk_kde));
        gtk_kde[0] = 0xDDu; gtk_kde[1] = 22u;
        gtk_kde[2] = 0x00u; gtk_kde[3] = 0x0Fu; gtk_kde[4] = 0xACu;
        gtk_kde[5] = 0x01u; gtk_kde[6] = 0x01u;
        memcpy(gtk_kde + 8u, g_ap.gtk, 16u);
        struct wpa_eapol_key_frame m3;
        size_t wlen = 0u;
        uint16_t dver = g_ap.security == WIFI_SEC_WPA2_PSK ? 2u : 3u;
        wpa_zeroize(&m3, sizeof(m3));
        m3.version = WPA_EAPOL_VERSION;
        m3.packet_type = WPA_EAPOL_TYPE_KEY;
        m3.descriptor_type = WPA_EAPOL_DESC_RSN;
        m3.key_info = (uint16_t)(dver | WPA_KEY_INFO_PAIRWISE |
                                 WPA_KEY_INFO_INSTALL | WPA_KEY_INFO_ACK |
                                 WPA_KEY_INFO_MIC | WPA_KEY_INFO_SECURE |
                                 WPA_KEY_INFO_ENC_KEY_DATA);
        m3.key_len = 16u;
        m3.replay_counter = g_ap.stale_msg3_replay ? g_ap.replay : ++g_ap.replay;
        memcpy(m3.nonce, g_ap.anonce, 32u);
        wpa_aes_key_wrap(g_ap.ptk.kek, gtk_kde, sizeof(gtk_kde), m3.key_data,
                         sizeof(m3.key_data), &wlen);
        m3.key_data_len = (uint16_t)wlen;
        sim_send_eapol(&m3, 1);
      } else {
        if (wpa_eapol_verify_mic(g_ap.ptk.kck, eth + 14u, eth_len - 14u) == 0) {
          g_ap.wpa_ready = 1;
        }
      }
      return 0;
    }
    sim_handle_dhcp_or_data(eth, eth_len);
  }
  return 0;
}

static int sim_rx(uint8_t *out, size_t cap, size_t *out_len, int8_t *rssi) {
  if (g_ap.rxq_count == 0u) return 0;
  size_t l = g_ap.rxq_len[g_ap.rxq_head];
  if (l > cap) return -1;
  memcpy(out, g_ap.rxq[g_ap.rxq_head], l);
  *out_len = l;
  if (rssi) *rssi = -42;
  g_ap.rxq_head = (g_ap.rxq_head + 1u) % SIM_QUEUE_CAP;
  g_ap.rxq_count--;
  return 1;
}

static const struct wifi_hw_ops g_sim_ops = {
    .name = "sim-80211",
    .init = sim_init,
    .set_channel = sim_set_channel,
    .tx_80211 = sim_tx,
    .rx_80211 = sim_rx,
    .set_key = NULL,
    .get_mac = sim_get_mac,
};

static struct net_dhcp_state g_dhcp;
static struct net_stack_stats g_stats;
static struct net_ipv4_config g_ipv4;

static int test_rx_eth_cb(const uint8_t *eth, size_t len) {
  if (len < 14u + 20u + 8u) return -1;
  if (be16_get(eth + 12u) != 0x0800u || eth[14u + 9u] != 17u) return 0;
  const uint8_t *udp = eth + 14u + 20u;
  return net_dhcp_handle(&g_dhcp, &g_stats, &g_ipv4, udp + 8u,
                         len - 14u - 20u - 8u);
}

static int test_send_dhcp_ipv4(uint8_t proto, uint32_t src_ip, uint32_t dst_ip,
                               const uint8_t *payload, size_t payload_len) {
  uint8_t eth[WIFI_FRAME_MAX];
  uint8_t *ip = eth + 14u;
  (void)src_ip;
  (void)dst_ip;
  if (14u + 20u + payload_len > sizeof(eth)) return -1;
  memset(eth + 0u, 0xFFu, 6u);
  memcpy(eth + 6u, g_ap.sta_mac, 6u);
  be16_put(eth + 12u, 0x0800u);
  memset(ip, 0, 20u);
  ip[0] = 0x45u;
  be16_put(ip + 2u, (uint16_t)(20u + payload_len));
  ip[8] = 64u;
  ip[9] = proto;
  ip[16] = 255u; ip[17] = 255u; ip[18] = 255u; ip[19] = 255u;
  be16_put(ip + 10u, ip_checksum(ip, 20u));
  memcpy(ip + 20u, payload, payload_len);
  return wifi_send_eth(eth, 14u + 20u + payload_len);
}

static void reset_ap(const char *ssid, const char *pass, uint8_t sec) {
  memset(&g_ap, 0, sizeof(g_ap));
  uint8_t apm[6] = {0x02u, 0xCAu, 0x01u, 0x02u, 0x03u, 0x04u};
  uint8_t stm[6] = {0x02u, 0xCAu, 0xAAu, 0xBBu, 0xCCu, 0xDDu};
  memcpy(g_ap.ap_mac, apm, 6u);
  memcpy(g_ap.sta_mac, stm, 6u);
  g_ap.ssid = ssid;
  g_ap.passphrase = pass;
  g_ap.security = sec;
  g_ap.channel = 6u;
  for (size_t i = 0u; i < 32u; ++i) g_ap.anonce[i] = (uint8_t)(0x50u + i);
  for (size_t i = 0u; i < 16u; ++i) g_ap.gtk[i] = (uint8_t)(0xA0u + i);
}

static void test_wpa2_dhcp_and_security(void) {
  struct wifi_bss_info bss[4];
  struct wifi_status wst;
  size_t count = 0u;

  reset_ap("CapyLab-WPA2", "correct-horse-battery-staple", WIFI_SEC_WPA2_PSK);
  wifi_set_rx_eth_callback(test_rx_eth_cb);
  check(wifi_register_hw(&g_sim_ops, 0x10ECu, 0xC821u, 0u, 4u, 0u) == 0,
        "register sim hw wpa2");
  check(wifi_scan(bss, 4u, &count) == 0 && count == 1u &&
            bss[0].security == WIFI_SEC_WPA2_PSK,
        "scan discovers wpa2 bss");
  check(wifi_connect("CapyLab-WPA2", "correct-horse-battery-staple") == 0 &&
            wifi_is_connected() && g_ap.wpa_ready,
        "wpa2 connect + 4-way handshake");

  memset(&g_dhcp, 0, sizeof(g_dhcp));
  memset(&g_stats, 0, sizeof(g_stats));
  memset(&g_ipv4, 0, sizeof(g_ipv4));
  memcpy(g_ipv4.mac, g_ap.sta_mac, 6u);
  net_dhcp_reset(&g_dhcp);
  g_dhcp.xid = 0xCA770001u;
  g_dhcp.waiting_offer = 1u;
  check(net_dhcp_send_message(&g_dhcp, &g_ipv4, NET_DHCP_MSG_DISCOVER, 0u, 0u,
                              test_send_dhcp_ipv4) == 0,
        "dhcp discover over ccmp");
  (void)wifi_poll();
  check(g_dhcp.offer_ready && g_dhcp.offered_ip == NET_IPV4_ADDR(192, 168, 42, 50),
        "dhcp offer decrypted via ccmp");
  g_dhcp.waiting_offer = 0u;
  g_dhcp.waiting_ack = 1u;
  /* Trigger 1 CCMP replay + 1 CCMP tamper while fetching ACK */
  g_ap.force_replay_ccmp_once = 1;
  check(net_dhcp_send_message(&g_dhcp, &g_ipv4, NET_DHCP_MSG_REQUEST,
                              g_dhcp.offered_ip, g_dhcp.server_id,
                              test_send_dhcp_ipv4) == 0,
        "dhcp request over ccmp");
  (void)wifi_poll();
  check(g_dhcp.ack_ready && g_ap.dhcp_leases == 1u, "dhcp ack completed");

  uint8_t dummy_eth[32] = {0};
  memcpy(dummy_eth, g_ap.sta_mac, 6u);
  memcpy(dummy_eth + 6u, g_ap.ap_mac, 6u);
  be16_put(dummy_eth + 12u, 0x0800u);
  g_ap.corrupt_ccmp_once = 1;
  sim_send_ccmp_to_sta(dummy_eth, sizeof(dummy_eth));
  (void)wifi_poll();

  check(wifi_get_status(&wst) == 0 && wst.tx_encrypted >= 2u &&
            wst.rx_decrypted >= 2u && wst.rx_replay_drops >= 1u &&
            wst.rx_mic_errors >= 1u,
        "ccmp telemetry & replay/mic defense");
  check(wifi_disconnect() == 0 && !wifi_is_connected(), "disconnect wpa2");
}

static void test_wpa3_sae_and_negatives(void) {
  struct wifi_status wst;
  uint8_t dummy_eth[40] = {0};

  reset_ap("CapyLab-WPA3", "wpa3-dragonfly-passphrase", WIFI_SEC_WPA3_SAE);
  wifi_set_rx_eth_callback(NULL);
  check(wifi_register_hw(&g_sim_ops, 0x10ECu, 0xC821u, 0u, 4u, 0u) == 0,
        "register sim hw wpa3");
  check(wifi_connect("CapyLab-WPA3", "wpa3-dragonfly-passphrase") == 0 &&
            wifi_is_connected() && g_ap.wpa_ready &&
            wifi_get_status(&wst) == 0 && wst.security == WIFI_SEC_WPA3_SAE,
        "wpa3-sae p256 dragonfly + 4-way handshake");

  memcpy(dummy_eth, g_ap.ap_mac, 6u);
  memcpy(dummy_eth + 6u, g_ap.sta_mac, 6u);
  be16_put(dummy_eth + 12u, 0x0806u);
  dummy_eth[20] = 0x5Au;
  check(wifi_send_eth(dummy_eth, sizeof(dummy_eth)) == 0 &&
            g_ap.last_rx_eth_len == sizeof(dummy_eth) &&
            g_ap.last_rx_eth[20] == 0x5Au,
        "wpa3 ccmp-128 tx data verified at ap");
  wifi_unregister_hw();

  /* Negative 1: wrong WPA2 passphrase */
  reset_ap("CapyLab-WPA2", "real-secret-key", WIFI_SEC_WPA2_PSK);
  wifi_register_hw(&g_sim_ops, 0x10ECu, 0xC821u, 0u, 4u, 0u);
  check(wifi_connect("CapyLab-WPA2", "wrong-secret-key") != 0 &&
            !wifi_is_connected(),
        "wrong wpa2 passphrase rejected");

  /* Negative 2: forged Msg3 MIC */
  g_ap.forge_msg3_mic = 1;
  check(wifi_connect("CapyLab-WPA2", "real-secret-key") != 0 &&
            !wifi_is_connected(),
        "forged eapol msg3 mic rejected");

  /* Negative 3: stale Msg3 replay counter */
  reset_ap("CapyLab-WPA2", "real-secret-key", WIFI_SEC_WPA2_PSK);
  g_ap.stale_msg3_replay = 1;
  wifi_register_hw(&g_sim_ops, 0x10ECu, 0xC821u, 0u, 4u, 0u);
  check(wifi_connect("CapyLab-WPA2", "real-secret-key") != 0 &&
            !wifi_is_connected(),
        "replayed eapol msg3 rejected");

  /* Negative 4: wrong WPA3 passphrase */
  reset_ap("CapyLab-WPA3", "real-sae-secret", WIFI_SEC_WPA3_SAE);
  wifi_register_hw(&g_sim_ops, 0x10ECu, 0xC821u, 0u, 4u, 0u);
  check(wifi_connect("CapyLab-WPA3", "wrong-sae-secret") != 0 &&
            !wifi_is_connected(),
        "wrong wpa3-sae passphrase rejected");
  wifi_unregister_hw();

  /* Negative 5: fail-closed RTL8821CE probe under unit test */
  struct rtl8821ce_pci_info pci;
  check(rtl8821ce_probe(&pci) != 0 && wifi_init() != 0 &&
            !wifi_driver_available(),
        "rtl8821ce fails closed when hardware absent");
}

int main(void) {
  test_wpa2_dhcp_and_security();
  test_wpa3_sae_and_negatives();
  if (g_failures != 0) {
    printf("[err] wifi wpa stack tests failed: %d\n", g_failures);
    return 1;
  }
  printf("[ok] wifi wpa2-psk/wpa3-sae stack + ccmp + dhcp tests passed.\n");
  return 0;
}

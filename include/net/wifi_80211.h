#ifndef NET_WIFI_80211_H
#define NET_WIFI_80211_H

#include "net/wifi.h"

#include <stddef.h>
#include <stdint.h>

#define IEEE80211_HDR_LEN 24u
#define IEEE80211_CCMP_HDR_LEN 8u
#define IEEE80211_CCMP_MIC_LEN 8u
#define IEEE80211_SNAP_LEN 8u
#define IEEE80211_ETH_HDR_LEN 14u
#define IEEE80211_ETHERTYPE_EAPOL 0x888Eu

#define IEEE80211_FC_TYPE_MGMT 0x0000u
#define IEEE80211_FC_TYPE_CTRL 0x0004u
#define IEEE80211_FC_TYPE_DATA 0x0008u
#define IEEE80211_FC_TYPE_MASK 0x000Cu

#define IEEE80211_FC_SUBTYPE_ASSOC_REQ 0x0000u
#define IEEE80211_FC_SUBTYPE_ASSOC_RESP 0x0010u
#define IEEE80211_FC_SUBTYPE_PROBE_REQ 0x0040u
#define IEEE80211_FC_SUBTYPE_PROBE_RESP 0x0050u
#define IEEE80211_FC_SUBTYPE_BEACON 0x0080u
#define IEEE80211_FC_SUBTYPE_DISASSOC 0x00A0u
#define IEEE80211_FC_SUBTYPE_AUTH 0x00B0u
#define IEEE80211_FC_SUBTYPE_DEAUTH 0x00C0u
#define IEEE80211_FC_SUBTYPE_DATA 0x0000u
#define IEEE80211_FC_SUBTYPE_MASK 0x00F0u

#define IEEE80211_FC_TODS 0x0100u
#define IEEE80211_FC_FROMDS 0x0200u
#define IEEE80211_FC_PROTECTED 0x4000u

#define IEEE80211_AUTH_ALG_OPEN 0x0000u
#define IEEE80211_AUTH_ALG_SAE 0x0003u

#define IEEE80211_EID_SSID 0u
#define IEEE80211_EID_RATES 1u
#define IEEE80211_EID_DS_PARAM 3u
#define IEEE80211_EID_RSN 48u

struct ieee80211_hdr {
  uint16_t frame_ctrl;
  uint16_t duration_id;
  uint8_t addr1[6];
  uint8_t addr2[6];
  uint8_t addr3[6];
  uint16_t seq_ctrl;
} __attribute__((packed));

struct ieee80211_rsn_info {
  uint16_t version;
  uint8_t group_cipher;
  uint8_t pairwise_ccmp;
  uint8_t akm_psk;
  uint8_t akm_psk_sha256;
  uint8_t akm_sae;
  uint16_t rsn_caps;
};

int ieee80211_parse_rsn_ie(const uint8_t *ie_body, size_t len,
                           struct ieee80211_rsn_info *out);
int ieee80211_build_rsn_ie(uint8_t akm_mode, uint8_t *out, size_t cap,
                           size_t *out_len);
int ieee80211_parse_beacon(const uint8_t *frame, size_t len, int8_t rssi,
                           struct wifi_bss_info *out);
int ieee80211_build_probe_req(const uint8_t sta_mac[6], const char *ssid,
                              uint16_t seq, uint8_t *out, size_t cap,
                              size_t *out_len);
int ieee80211_build_auth_open(const uint8_t sta_mac[6], const uint8_t bssid[6],
                              uint16_t seq_num, uint16_t seq_ctrl, uint8_t *out,
                              size_t cap, size_t *out_len);
int ieee80211_build_assoc_req(const uint8_t sta_mac[6], const uint8_t bssid[6],
                              const char *ssid, uint8_t akm_mode,
                              uint16_t seq_ctrl, uint8_t *out, size_t cap,
                              size_t *out_len);
int ieee80211_build_deauth(const uint8_t dst[6], const uint8_t src[6],
                           const uint8_t bssid[6], uint16_t reason,
                           uint16_t seq_ctrl, uint8_t *out, size_t cap,
                           size_t *out_len);

int ieee80211_encap_data(const uint8_t sta_mac[6], const uint8_t bssid[6],
                         uint16_t seq_ctrl, const uint8_t *eth_frame,
                         size_t eth_len, uint8_t *out_80211, size_t cap,
                         size_t *out_len);
int ieee80211_decap_data(const uint8_t *frame_80211, size_t frame_len,
                         const uint8_t expected_sta[6], uint8_t *out_eth,
                         size_t cap, size_t *out_len, uint16_t *out_ethertype);

int wifi_ccmp_encrypt(const uint8_t tk[16], uint8_t key_id, uint64_t pn,
                      const uint8_t *plain_frame, size_t plain_len,
                      uint8_t *out_frame, size_t out_cap, size_t *out_len);
int wifi_ccmp_decrypt(const uint8_t tk[16], const uint8_t *enc_frame,
                      size_t enc_len, uint64_t *last_rx_pn, uint8_t *out_frame,
                      size_t out_cap, size_t *out_len, uint8_t *out_key_id);

#endif /* NET_WIFI_80211_H */

#ifndef NET_WIFI_H
#define NET_WIFI_H

#include <stddef.h>
#include <stdint.h>

#define WIFI_SSID_MAX 32u
#define WIFI_PASS_MAX 63u
#define WIFI_MAX_SCAN_RESULTS 32u
#define WIFI_FRAME_MAX 2346u

enum wifi_security_mode {
  WIFI_SEC_OPEN = 0,
  WIFI_SEC_WPA2_PSK = 1,
  WIFI_SEC_WPA2_PSK_SHA256 = 2,
  WIFI_SEC_WPA3_SAE = 3,
};

enum wifi_state {
  WIFI_STATE_UNAVAILABLE = 0,
  WIFI_STATE_DISCONNECTED = 1,
  WIFI_STATE_SCANNING = 2,
  WIFI_STATE_AUTHENTICATING = 3,
  WIFI_STATE_ASSOCIATING = 4,
  WIFI_STATE_HANDSHAKING = 5,
  WIFI_STATE_CONNECTED = 6,
};

struct wifi_bss_info {
  uint8_t bssid[6];
  char ssid[WIFI_SSID_MAX + 1u];
  uint8_t ssid_len;
  uint8_t channel;
  int8_t rssi;
  uint8_t security;
  uint16_t rsn_caps;
  uint16_t beacon_interval;
};

struct wifi_hw_ops {
  const char *name;
  int (*init)(void);
  int (*set_channel)(uint8_t channel);
  int (*tx_80211)(const uint8_t *frame, size_t len);
  int (*rx_80211)(uint8_t *out, size_t cap, size_t *out_len,
                   int8_t *out_rssi);
  int (*set_key)(uint8_t key_idx, int pairwise, const uint8_t peer_mac[6],
                 const uint8_t key[16]);
  int (*get_mac)(uint8_t mac_out[6]);
};

struct wifi_status {
  uint8_t available;
  char driver_name[32];
  uint16_t pci_vendor;
  uint16_t pci_device;
  uint8_t pci_bus;
  uint8_t pci_dev;
  uint8_t pci_func;
  uint8_t mac[6];
  uint8_t state;
  uint8_t security;
  uint8_t channel;
  int8_t rssi;
  char ssid[WIFI_SSID_MAX + 1u];
  uint8_t bssid[6];
  uint64_t tx_frames;
  uint64_t rx_frames;
  uint64_t tx_encrypted;
  uint64_t rx_decrypted;
  uint64_t rx_replay_drops;
  uint64_t rx_mic_errors;
  uint8_t handshake_completed;
  char unavailable_reason[64];
};

typedef int (*wifi_rx_eth_fn)(const uint8_t *frame, size_t len);

int wifi_init(void);
int wifi_register_hw(const struct wifi_hw_ops *ops, uint16_t vendor_id,
                     uint16_t device_id, uint8_t bus, uint8_t dev,
                     uint8_t func);
void wifi_unregister_hw(void);
void wifi_set_rx_eth_callback(wifi_rx_eth_fn cb);
int wifi_scan(struct wifi_bss_info *out, size_t cap, size_t *out_count);
int wifi_connect(const char *ssid, const char *passphrase);
int wifi_disconnect(void);
int wifi_poll(void);
int wifi_poll_eth(uint8_t *out_eth, size_t cap, uint16_t *out_len);
int wifi_send_eth(const uint8_t *eth_frame, size_t len);
int wifi_get_status(struct wifi_status *out);
int wifi_get_scan_results(struct wifi_bss_info *out, size_t cap,
                          size_t *out_count);
int wifi_is_connected(void);
int wifi_driver_available(void);
const char *wifi_security_name(uint8_t security);
const char *wifi_state_name(uint8_t state);

#endif /* NET_WIFI_H */

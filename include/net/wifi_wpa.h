#ifndef NET_WIFI_WPA_H
#define NET_WIFI_WPA_H

#include "net/wifi.h"

#include <stddef.h>
#include <stdint.h>

#define WPA_PMK_LEN 32u
#define WPA_NONCE_LEN 32u
#define WPA_MIC_LEN 16u
#define WPA_KEY_LEN 16u
#define WPA_EAPOL_MAX_KEYDATA 256u
#define WPA_EAPOL_HDR_LEN 99u

#define WPA_KEY_INFO_DESC_MASK 0x0007u
#define WPA_KEY_INFO_DESC_HMAC_SHA1 2u
#define WPA_KEY_INFO_DESC_AES_CMAC 3u
#define WPA_KEY_INFO_PAIRWISE 0x0008u
#define WPA_KEY_INFO_INSTALL 0x0040u
#define WPA_KEY_INFO_ACK 0x0080u
#define WPA_KEY_INFO_MIC 0x0100u
#define WPA_KEY_INFO_SECURE 0x0200u
#define WPA_KEY_INFO_ENC_KEY_DATA 0x1000u

#define WPA_EAPOL_VERSION 2u
#define WPA_EAPOL_TYPE_KEY 3u
#define WPA_EAPOL_DESC_RSN 2u

#define WPA_SAE_GROUP_P256 19u
#define WPA_SAE_COMMIT_LEN 98u
#define WPA_SAE_CONFIRM_LEN 34u

struct wpa_ptk {
  uint8_t kck[WPA_KEY_LEN];
  uint8_t kek[WPA_KEY_LEN];
  uint8_t tk[WPA_KEY_LEN];
};

struct wpa_gtk {
  uint8_t key[WPA_KEY_LEN];
  uint8_t key_id;
  uint8_t valid;
};

struct wpa_eapol_key_frame {
  uint8_t version;
  uint8_t packet_type;
  uint16_t body_len;
  uint8_t descriptor_type;
  uint16_t key_info;
  uint16_t key_len;
  uint64_t replay_counter;
  uint8_t nonce[WPA_NONCE_LEN];
  uint8_t key_iv[16];
  uint8_t rsc[8];
  uint8_t mic[WPA_MIC_LEN];
  uint16_t key_data_len;
  uint8_t key_data[WPA_EAPOL_MAX_KEYDATA];
};

enum wpa_sae_state {
  WPA_SAE_INIT = 0,
  WPA_SAE_PWE_READY = 1,
  WPA_SAE_COMMITTED = 2,
  WPA_SAE_CONFIRMED = 3,
  WPA_SAE_ACCEPTED = 4,
};

struct wpa_sae_ctx {
  uint8_t sta_mac[6];
  uint8_t ap_mac[6];
  uint8_t pwe[65];
  uint8_t rand[32];
  uint8_t mask[32];
  uint8_t scalar[32];
  uint8_t element[65];
  uint8_t peer_scalar[32];
  uint8_t peer_element[65];
  uint8_t kck[32];
  uint8_t pmk[WPA_PMK_LEN];
  uint8_t pmkid[16];
  uint16_t send_confirm;
  uint8_t peer_confirm_ok;
  uint8_t state;
};

enum wpa_supplicant_state {
  WPA_SUPP_IDLE = 0,
  WPA_SUPP_WAIT_MSG1 = 1,
  WPA_SUPP_WAIT_MSG3 = 2,
  WPA_SUPP_COMPLETED = 3,
};

struct wpa_supplicant_ctx {
  uint8_t state;
  uint8_t akm_mode;
  uint8_t sta_mac[6];
  uint8_t ap_mac[6];
  uint8_t pmk[WPA_PMK_LEN];
  uint8_t snonce[WPA_NONCE_LEN];
  uint8_t anonce[WPA_NONCE_LEN];
  struct wpa_ptk ptk;
  struct wpa_gtk gtk;
  uint64_t replay_counter;
  uint8_t rsn_ie[64];
  size_t rsn_ie_len;
  uint8_t has_msg1;
  uint8_t ptk_installed;
};

void wpa_zeroize(void *buf, size_t len);
int wpa_ct_equal(const uint8_t *a, const uint8_t *b, size_t len);

int wpa_pbkdf2_sha1(const char *passphrase, size_t pass_len,
                    const uint8_t *ssid, size_t ssid_len, uint32_t iterations,
                    uint8_t out_pmk[WPA_PMK_LEN]);
int wpa_hmac_sha1_128(const uint8_t *key, size_t key_len, const uint8_t *data,
                      size_t data_len, uint8_t out[WPA_MIC_LEN]);
int wpa_prf_384(const uint8_t *key, size_t key_len, const char *label,
                const uint8_t *data, size_t data_len, uint8_t out[48]);
int wpa_kdf_sha256_384(const uint8_t *key, size_t key_len, const char *label,
                       const uint8_t *data, size_t data_len, uint8_t out[48]);
int wpa_aes_cmac_128(const uint8_t key[16], const uint8_t *data,
                     size_t data_len, uint8_t out_mac[16]);
int wpa_aes_key_wrap(const uint8_t kek[16], const uint8_t *plain,
                     size_t plain_len, uint8_t *out_wrapped, size_t out_cap,
                     size_t *out_len);
int wpa_aes_key_unwrap(const uint8_t kek[16], const uint8_t *wrapped,
                       size_t wrapped_len, uint8_t *out_plain, size_t out_cap,
                       size_t *out_len);
int wpa_derive_ptk(uint8_t akm_mode, const uint8_t pmk[WPA_PMK_LEN],
                   const uint8_t aa[6], const uint8_t spa[6],
                   const uint8_t anonce[WPA_NONCE_LEN],
                   const uint8_t snonce[WPA_NONCE_LEN],
                   struct wpa_ptk *out_ptk);

int wpa_eapol_parse(const uint8_t *buf, size_t len,
                    struct wpa_eapol_key_frame *out);
int wpa_eapol_build(const struct wpa_eapol_key_frame *kf, uint8_t *out,
                    size_t cap, size_t *out_len);
int wpa_eapol_compute_mic(uint16_t key_info, const uint8_t kck[WPA_KEY_LEN],
                          const uint8_t *eapol_frame, size_t frame_len,
                          uint8_t out_mic[WPA_MIC_LEN]);
int wpa_eapol_verify_mic(const uint8_t kck[WPA_KEY_LEN],
                         const uint8_t *eapol_frame, size_t frame_len);

void wpa_supplicant_init(struct wpa_supplicant_ctx *ctx);
void wpa_supplicant_reset(struct wpa_supplicant_ctx *ctx);
int wpa_supplicant_set_wpa2_psk(struct wpa_supplicant_ctx *ctx,
                                const uint8_t sta_mac[6],
                                const uint8_t ap_mac[6], const char *ssid,
                                const char *passphrase,
                                const uint8_t snonce[WPA_NONCE_LEN]);
int wpa_supplicant_set_wpa3_pmk(struct wpa_supplicant_ctx *ctx,
                                const uint8_t sta_mac[6],
                                const uint8_t ap_mac[6],
                                const uint8_t pmk[WPA_PMK_LEN],
                                const uint8_t snonce[WPA_NONCE_LEN]);
int wpa_supplicant_process_eapol(struct wpa_supplicant_ctx *ctx,
                                 const uint8_t *eapol_in, size_t in_len,
                                 uint8_t *eapol_out, size_t out_cap,
                                 size_t *out_len);

void wpa3_sae_init(struct wpa_sae_ctx *ctx, const uint8_t sta_mac[6],
                   const uint8_t ap_mac[6]);
void wpa3_sae_reset(struct wpa_sae_ctx *ctx);
int wpa3_sae_derive_pwe(struct wpa_sae_ctx *ctx, const char *passphrase,
                        size_t pass_len);
int wpa3_sae_build_commit(struct wpa_sae_ctx *ctx, const uint8_t rand_seed[32],
                          const uint8_t mask_seed[32], uint8_t *out, size_t cap,
                          size_t *out_len);
int wpa3_sae_process_commit(struct wpa_sae_ctx *ctx, const uint8_t *msg,
                            size_t msg_len);
int wpa3_sae_build_confirm(struct wpa_sae_ctx *ctx, uint8_t *out, size_t cap,
                           size_t *out_len);
int wpa3_sae_process_confirm(struct wpa_sae_ctx *ctx, const uint8_t *msg,
                             size_t msg_len);

#endif /* NET_WIFI_WPA_H */

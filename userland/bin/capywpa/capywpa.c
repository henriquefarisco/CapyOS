#include <capylibc/capylibc.h>
#include <stddef.h>
#include <stdint.h>

#include "net/wifi_80211.h"
#include "net/wifi_wpa.h"

static void write_str(const char *s) {
  size_t n = 0u;
  if (!s) return;
  while (s[n] != '\0') ++n;
  if (n > 0u) (void)capy_write(1, s, n);
}

static int verify_wpa2_psk_primitives(void) {
  static const uint8_t psk_expected[32] = {
      0xf4, 0x2c, 0x6f, 0xc5, 0x2d, 0xf0, 0xeb, 0xef, 0x9e, 0xbb, 0x4b,
      0x90, 0xb3, 0x8a, 0x5f, 0x90, 0x2e, 0x83, 0xfe, 0x1b, 0x13, 0x5a,
      0x70, 0xe2, 0x3a, 0xed, 0x76, 0x2e, 0x97, 0x10, 0xa1, 0x2e};
  uint8_t pmk[WPA_PMK_LEN];
  struct wpa_ptk ptk_a, ptk_b;
  uint8_t aa[6] = {0x02u, 0x00u, 0x11u, 0x22u, 0x33u, 0x44u};
  uint8_t spa[6] = {0x02u, 0xAAu, 0xBBu, 0xCCu, 0xDDu, 0xEEu};
  uint8_t anonce[32] = {0x11u};
  uint8_t snonce[32] = {0x22u};

  if (wpa_pbkdf2_sha1("password", 8u, (const uint8_t *)"IEEE", 4u, 4096u,
                      pmk) != 0) {
    return -1;
  }
  if (!wpa_ct_equal(pmk, psk_expected, 32u)) return -1;
  if (wpa_derive_ptk(WIFI_SEC_WPA2_PSK, pmk, aa, spa, anonce, snonce,
                     &ptk_a) != 0 ||
      wpa_derive_ptk(WIFI_SEC_WPA2_PSK, pmk, aa, spa, anonce, snonce,
                     &ptk_b) != 0 ||
      !wpa_ct_equal(ptk_a.tk, ptk_b.tk, 16u)) {
    return -1;
  }
  wpa_zeroize(pmk, sizeof(pmk));
  wpa_zeroize(&ptk_a, sizeof(ptk_a));
  wpa_zeroize(&ptk_b, sizeof(ptk_b));
  return 0;
}

static int verify_wpa3_sae_and_ccmp(void) {
  struct wpa_sae_ctx sta, ap;
  uint8_t ap_mac[6] = {0x02u, 0x10u, 0x20u, 0x30u, 0x40u, 0x50u};
  uint8_t sta_mac[6] = {0x02u, 0x60u, 0x70u, 0x80u, 0x90u, 0xA0u};
  uint8_t s_rand[32] = {0x31u}, s_mask[32] = {0x42u};
  uint8_t a_rand[32] = {0x53u}, a_mask[32] = {0x64u};
  uint8_t c_sta[WPA_SAE_COMMIT_LEN], c_ap[WPA_SAE_COMMIT_LEN];
  uint8_t f_sta[WPA_SAE_CONFIRM_LEN], f_ap[WPA_SAE_CONFIRM_LEN];
  size_t len1 = 0u, len2 = 0u;
  uint8_t tk[16] = {0x77u};
  uint8_t plain[40];
  uint8_t enc[64];
  uint8_t dec[64];
  uint64_t rx_pn = 0u;
  size_t elen = 0u, dlen = 0u;

  wpa3_sae_init(&sta, sta_mac, ap_mac);
  wpa3_sae_init(&ap, ap_mac, sta_mac);
  if (wpa3_sae_derive_pwe(&sta, "capyos-wpa3-secret", 18u) != 0 ||
      wpa3_sae_derive_pwe(&ap, "capyos-wpa3-secret", 18u) != 0) {
    return -1;
  }
  if (wpa3_sae_build_commit(&sta, s_rand, s_mask, c_sta, sizeof(c_sta), &len1) != 0 ||
      wpa3_sae_build_commit(&ap, a_rand, a_mask, c_ap, sizeof(c_ap), &len2) != 0) {
    return -1;
  }
  if (wpa3_sae_process_commit(&sta, c_ap, len2) != 0 ||
      wpa3_sae_process_commit(&ap, c_sta, len1) != 0 ||
      !wpa_ct_equal(sta.pmk, ap.pmk, WPA_PMK_LEN)) {
    return -1;
  }
  if (wpa3_sae_build_confirm(&sta, f_sta, sizeof(f_sta), &len1) != 0 ||
      wpa3_sae_build_confirm(&ap, f_ap, sizeof(f_ap), &len2) != 0 ||
      wpa3_sae_process_confirm(&sta, f_ap, len2) != 0 ||
      wpa3_sae_process_confirm(&ap, f_sta, len1) != 0) {
    return -1;
  }

  for (size_t i = 0u; i < sizeof(plain); ++i) plain[i] = (uint8_t)(i + 1u);
  plain[0] = (uint8_t)(IEEE80211_FC_TYPE_DATA & 0xFFu);
  plain[1] = 0x01u;
  if (wifi_ccmp_encrypt(tk, 0u, 1u, plain, sizeof(plain), enc, sizeof(enc),
                        &elen) != 0 ||
      wifi_ccmp_decrypt(tk, enc, elen, &rx_pn, dec, sizeof(dec), &dlen, NULL) !=
          0 ||
      dlen != sizeof(plain) || !wpa_ct_equal(plain + 24u, dec + 24u, 16u)) {
    return -1;
  }
  wpa3_sae_reset(&sta);
  wpa3_sae_reset(&ap);
  return 0;
}

int main(void) {
  if (verify_wpa2_psk_primitives() != 0) {
    write_str("[err] capywpa: WPA2-PSK self-verify failed\n");
    capy_exit(1);
  }
  if (verify_wpa3_sae_and_ccmp() != 0) {
    write_str("[err] capywpa: WPA3-SAE/CCMP self-verify failed\n");
    capy_exit(2);
  }
  write_str("[ok] capywpa: WPA2-PSK + WPA3-SAE + CCMP-128 supplicant verified\n");
  capy_exit(0);
}

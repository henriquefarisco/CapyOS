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

static void test_pbkdf2_sha1_rfc6070(void) {
  static const uint8_t expected[32] = {
      0xf4, 0x2c, 0x6f, 0xc5, 0x2d, 0xf0, 0xeb, 0xef, 0x9e, 0xbb, 0x4b,
      0x90, 0xb3, 0x8a, 0x5f, 0x90, 0x2e, 0x83, 0xfe, 0x1b, 0x13, 0x5a,
      0x70, 0xe2, 0x3a, 0xed, 0x76, 0x2e, 0x97, 0x10, 0xa1, 0x2e};
  uint8_t out[32] = {0};
  check(wpa_pbkdf2_sha1("password", 8u, (const uint8_t *)"IEEE", 4u, 4096u,
                        out) == 0,
        "pbkdf2 IEEE vector rc");
  check(memcmp(out, expected, 32u) == 0, "pbkdf2 IEEE vector bytes");
}

static void test_aes_cmac_rfc4493(void) {
  static const uint8_t key[16] = {0x2b, 0x7e, 0x15, 0x16, 0x28, 0xae, 0xd2,
                                  0xa6, 0xab, 0xf7, 0x15, 0x88, 0x09, 0xcf,
                                  0x4f, 0x3c};
  static const uint8_t msg[64] = {
      0x6b, 0xc1, 0xbe, 0xe2, 0x2e, 0x40, 0x9f, 0x96, 0xe9, 0x3d, 0x7e, 0x11,
      0x73, 0x93, 0x17, 0x2a, 0xae, 0x2d, 0x8a, 0x57, 0x1e, 0x03, 0xac, 0x9c,
      0x9e, 0xb7, 0x6f, 0xac, 0x45, 0xaf, 0x8e, 0x51, 0x30, 0xc8, 0x1c, 0x46,
      0xa3, 0x5c, 0xe4, 0x11, 0xe5, 0xfb, 0xc1, 0x19, 0x1a, 0x0a, 0x52, 0xef,
      0xf6, 0x9f, 0x24, 0x45, 0xdf, 0x4f, 0x9b, 0x17, 0xad, 0x2b, 0x41, 0x7b,
      0xe6, 0x6c, 0x37, 0x10};
  static const uint8_t mac0[16] = {0xbb, 0x1d, 0x69, 0x29, 0xe9, 0x59, 0x37,
                                   0x28, 0x7f, 0xa3, 0x7d, 0x12, 0x9b, 0x75,
                                   0x67, 0x46};
  static const uint8_t mac16[16] = {0x07, 0x0a, 0x16, 0xb4, 0x6b, 0x4d, 0x41,
                                    0x44, 0xf7, 0x9b, 0xdd, 0x9d, 0xd0, 0x4a,
                                    0x28, 0x7c};
  static const uint8_t mac40[16] = {0xdf, 0xa6, 0x67, 0x47, 0xde, 0x9a, 0xe6,
                                    0x30, 0x30, 0xca, 0x32, 0x61, 0x14, 0x97,
                                    0xc8, 0x27};
  static const uint8_t mac64[16] = {0x51, 0xf0, 0xbe, 0xbf, 0x7e, 0x3b, 0x9d,
                                    0x92, 0xfc, 0x49, 0x74, 0x17, 0x79, 0x36,
                                    0x3c, 0xfe};
  uint8_t out[16] = {0};

  check(wpa_aes_cmac_128(key, msg, 0u, out) == 0 && memcmp(out, mac0, 16u) == 0,
        "rfc4493 cmac len=0");
  check(wpa_aes_cmac_128(key, msg, 16u, out) == 0 &&
            memcmp(out, mac16, 16u) == 0,
        "rfc4493 cmac len=16");
  check(wpa_aes_cmac_128(key, msg, 40u, out) == 0 &&
            memcmp(out, mac40, 16u) == 0,
        "rfc4493 cmac len=40");
  check(wpa_aes_cmac_128(key, msg, 64u, out) == 0 &&
            memcmp(out, mac64, 16u) == 0,
        "rfc4493 cmac len=64");
}

static void test_aes_key_wrap_rfc3394(void) {
  static const uint8_t kek[16] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06,
                                  0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D,
                                  0x0E, 0x0F};
  static const uint8_t pt[16] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66,
                                 0x77, 0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD,
                                 0xEE, 0xFF};
  static const uint8_t ct_expected[24] = {
      0x1F, 0xA6, 0x8B, 0x0A, 0x81, 0x12, 0xB4, 0x47, 0xAE, 0xF3, 0x4B, 0xD8,
      0xFB, 0x5A, 0x7B, 0x82, 0x9D, 0x3E, 0x86, 0x23, 0x71, 0xD2, 0xCF, 0xE5};
  uint8_t ct[24] = {0}, out[16] = {0};
  size_t wlen = 0u, plen = 0u;

  check(wpa_aes_key_wrap(kek, pt, sizeof(pt), ct, sizeof(ct), &wlen) == 0 &&
            wlen == 24u && memcmp(ct, ct_expected, 24u) == 0,
        "rfc3394 key wrap");
  check(wpa_aes_key_unwrap(kek, ct, wlen, out, sizeof(out), &plen) == 0 &&
            plen == 16u && memcmp(out, pt, 16u) == 0,
        "rfc3394 key unwrap");
  ct[10] ^= 0x01u;
  check(wpa_aes_key_unwrap(kek, ct, wlen, out, sizeof(out), &plen) != 0,
        "rfc3394 tamper rejected");
}

static void test_kdf_and_ptk_symmetry(void) {
  uint8_t pmk[32];
  uint8_t aa[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
  uint8_t spa[6] = {0x02, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE};
  uint8_t anonce[32], snonce[32];
  struct wpa_ptk p1, p2, p3;
  uint8_t out1[48], out2[48];

  for (size_t i = 0u; i < 32u; ++i) {
    pmk[i] = (uint8_t)(0x10u + i);
    anonce[i] = (uint8_t)(0x40u + i);
    snonce[i] = (uint8_t)(0x80u + i);
  }
  check(wpa_prf_384(pmk, 32u, "Pairwise key expansion", anonce, 32u, out1) == 0 &&
            wpa_kdf_sha256_384(pmk, 32u, "Pairwise key expansion", anonce, 32u,
                               out2) == 0 &&
            memcmp(out1, out2, 48u) != 0,
        "prf vs kdf separation");
  check(wpa_derive_ptk(WIFI_SEC_WPA2_PSK, pmk, aa, spa, anonce, snonce, &p1) == 0 &&
            wpa_derive_ptk(WIFI_SEC_WPA2_PSK, pmk, aa, spa, snonce, anonce, &p2) == 0 &&
            memcmp(&p1, &p2, sizeof(p1)) == 0,
        "ptk nonce ordering symmetry");
  check(wpa_derive_ptk(WIFI_SEC_WPA3_SAE, pmk, aa, spa, anonce, snonce, &p3) == 0 &&
            memcmp(p1.tk, p3.tk, 16u) != 0,
        "wpa2 vs wpa3 ptk derivation separation");
}

static void test_ccmp_aead_and_replay(void) {
  static const uint8_t tk[16] = {0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF,
                                 0xFE, 0xDC, 0xBA, 0x98, 0x76, 0x54, 0x32, 0x10};
  uint8_t plain[80];
  uint8_t enc[128];
  uint8_t dec[128];
  size_t elen = 0u, dlen = 0u;
  uint64_t last_pn = 0u;
  uint8_t kid = 99u;

  memset(plain, 0, sizeof(plain));
  plain[0] = (uint8_t)(IEEE80211_FC_TYPE_DATA & 0xFFu);
  plain[1] = 0x02u; /* FromDS */
  for (size_t i = 4u; i < sizeof(plain); ++i) plain[i] = (uint8_t)(i * 3u);

  check(wifi_ccmp_encrypt(tk, 0u, 1u, plain, sizeof(plain), enc, sizeof(enc),
                          &elen) == 0 &&
            elen == sizeof(plain) + 16u,
        "ccmp encrypt pn=1");
  check(wifi_ccmp_decrypt(tk, enc, elen, &last_pn, dec, sizeof(dec), &dlen,
                          &kid) == 0 &&
            dlen == sizeof(plain) && last_pn == 1u && kid == 0u &&
            memcmp(plain, dec, sizeof(plain)) == 0,
        "ccmp decrypt roundtrip");

  /* Replay must fail with -2 */
  check(wifi_ccmp_decrypt(tk, enc, elen, &last_pn, dec, sizeof(dec), &dlen,
                          NULL) == -2,
        "ccmp replay pn=1 dropped");

  /* Encrypt pn=2 and tamper payload -> MIC failure -1 and zeroized output */
  check(wifi_ccmp_encrypt(tk, 1u, 2u, plain, sizeof(plain), enc, sizeof(enc),
                          &elen) == 0,
        "ccmp encrypt pn=2");
  enc[IEEE80211_HDR_LEN + IEEE80211_CCMP_HDR_LEN + 5u] ^= 0x80u;
  check(wifi_ccmp_decrypt(tk, enc, elen, &last_pn, dec, sizeof(dec), &dlen,
                          NULL) == -1 &&
            last_pn == 1u,
        "ccmp payload tamper rejected");

  /* Fresh pn=3 with tampered AAD (A3 bit flip) -> rejected */
  check(wifi_ccmp_encrypt(tk, 1u, 3u, plain, sizeof(plain), enc, sizeof(enc),
                          &elen) == 0,
        "ccmp encrypt pn=3");
  enc[18] ^= 0x04u; /* Flip byte inside Addr3 */
  check(wifi_ccmp_decrypt(tk, enc, elen, &last_pn, dec, sizeof(dec), &dlen,
                          NULL) == -1 &&
            last_pn == 1u,
        "ccmp aad tamper rejected");
}

int main(void) {
  test_pbkdf2_sha1_rfc6070();
  test_aes_cmac_rfc4493();
  test_aes_key_wrap_rfc3394();
  test_kdf_and_ptk_symmetry();
  test_ccmp_aead_and_replay();
  if (g_failures != 0) {
    printf("[err] wifi crypto tests failed: %d\n", g_failures);
    return 1;
  }
  printf("[ok] wifi crypto (PBKDF2-SHA1, PRF-384, KDF-256, AES-CMAC, RFC3394, CCMP-128) passed.\n");
  return 0;
}

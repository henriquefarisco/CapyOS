#include "net/wifi_80211.h"

#include "net/wifi_wpa.h"

void wpa_aes128_ecb_enc_internal(const uint8_t key[16], const uint8_t in[16],
                                 uint8_t out[16]);

static void ccmp_copy(uint8_t *dst, const uint8_t *src, size_t n) {
  for (size_t i = 0; i < n; ++i) dst[i] = src[i];
}

static uint16_t ccmp_le16(const uint8_t *p) {
  return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static void ccmp_put_le16(uint8_t *p, uint16_t v) {
  p[0] = (uint8_t)(v & 0xFFu);
  p[1] = (uint8_t)(v >> 8);
}

static void ccmp_build_nonce(const uint8_t a2[6], uint64_t pn,
                             uint8_t nonce[13]) {
  nonce[0] = 0u; /* Priority octet = 0 for non-QoS 802.11 data frames */
  ccmp_copy(nonce + 1u, a2, 6u);
  nonce[7] = (uint8_t)((pn >> 40) & 0xFFu);
  nonce[8] = (uint8_t)((pn >> 32) & 0xFFu);
  nonce[9] = (uint8_t)((pn >> 24) & 0xFFu);
  nonce[10] = (uint8_t)((pn >> 16) & 0xFFu);
  nonce[11] = (uint8_t)((pn >> 8) & 0xFFu);
  nonce[12] = (uint8_t)(pn & 0xFFu);
}

static void ccmp_build_aad(const uint8_t hdr[24], uint8_t aad[22]) {
  uint16_t fc = ccmp_le16(hdr);
  uint16_t sc = ccmp_le16(hdr + 22u);
  fc = (uint16_t)((fc & 0xC78Fu) | IEEE80211_FC_PROTECTED);
  sc = (uint16_t)(sc & 0x000Fu);
  ccmp_put_le16(aad + 0u, fc);
  ccmp_copy(aad + 2u, hdr + 4u, 18u); /* A1, A2, A3 */
  ccmp_put_le16(aad + 20u, sc);
}

static void ccmp_cbc_mac(const uint8_t tk[16], const uint8_t nonce[13],
                         const uint8_t aad[22], const uint8_t *plain,
                         size_t plain_len, uint8_t out_tag[8]) {
  uint8_t b0[16];
  uint8_t aad_blocks[32];
  uint8_t x[16];
  uint8_t blk[16];
  size_t off = 0u;

  /* Flags = Adata(0x40) | ((M-2)/2 << 3 = 0x18) | (L-1 = 0x01) = 0x59 */
  b0[0] = 0x59u;
  ccmp_copy(b0 + 1u, nonce, 13u);
  b0[14] = (uint8_t)((plain_len >> 8) & 0xFFu);
  b0[15] = (uint8_t)(plain_len & 0xFFu);
  wpa_aes128_ecb_enc_internal(tk, b0, x);

  wpa_zeroize(aad_blocks, sizeof(aad_blocks));
  aad_blocks[0] = 0x00u;
  aad_blocks[1] = 22u;
  ccmp_copy(aad_blocks + 2u, aad, 22u);

  for (size_t ab = 0u; ab < 2u; ++ab) {
    for (size_t i = 0u; i < 16u; ++i) {
      blk[i] = (uint8_t)(x[i] ^ aad_blocks[ab * 16u + i]);
    }
    wpa_aes128_ecb_enc_internal(tk, blk, x);
  }

  while (off < plain_len) {
    size_t chunk = plain_len - off;
    if (chunk > 16u) chunk = 16u;
    wpa_zeroize(blk, sizeof(blk));
    for (size_t i = 0u; i < chunk; ++i) blk[i] = plain[off + i];
    for (size_t i = 0u; i < 16u; ++i) blk[i] ^= x[i];
    wpa_aes128_ecb_enc_internal(tk, blk, x);
    off += chunk;
  }

  ccmp_copy(out_tag, x, 8u);
  wpa_zeroize(b0, sizeof(b0));
  wpa_zeroize(aad_blocks, sizeof(aad_blocks));
  wpa_zeroize(x, sizeof(x));
  wpa_zeroize(blk, sizeof(blk));
}

static void ccmp_ctr_crypt(const uint8_t tk[16], const uint8_t nonce[13],
                           uint16_t start_ctr, const uint8_t *in, uint8_t *out,
                           size_t len) {
  uint8_t ctr[16];
  uint8_t stream[16];
  size_t off = 0u;
  uint16_t counter = start_ctr;

  ctr[0] = 0x01u; /* Flags = L-1 = 1 (2-byte length field) */
  ccmp_copy(ctr + 1u, nonce, 13u);

  while (off < len) {
    size_t chunk = len - off;
    if (chunk > 16u) chunk = 16u;
    ctr[14] = (uint8_t)(counter >> 8);
    ctr[15] = (uint8_t)(counter & 0xFFu);
    wpa_aes128_ecb_enc_internal(tk, ctr, stream);
    for (size_t i = 0u; i < chunk; ++i) {
      out[off + i] = (uint8_t)(in[off + i] ^ stream[i]);
    }
    off += chunk;
    counter++;
  }

  wpa_zeroize(ctr, sizeof(ctr));
  wpa_zeroize(stream, sizeof(stream));
}

int wifi_ccmp_encrypt(const uint8_t tk[16], uint8_t key_id, uint64_t pn,
                      const uint8_t *plain_frame, size_t plain_len,
                      uint8_t *out_frame, size_t out_cap, size_t *out_len) {
  uint8_t nonce[13];
  uint8_t aad[22];
  uint8_t tag[8];
  size_t payload_len;
  uint16_t fc;

  if (!tk || !plain_frame || !out_frame || !out_len ||
      plain_len < IEEE80211_HDR_LEN ||
      out_cap < plain_len + IEEE80211_CCMP_HDR_LEN + IEEE80211_CCMP_MIC_LEN ||
      key_id > 3u || pn == 0u || pn > 0xFFFFFFFFFFFFULL) {
    return -1;
  }

  payload_len = plain_len - IEEE80211_HDR_LEN;
  if (payload_len > 0xFFFFu) return -1;

  ccmp_copy(out_frame, plain_frame, IEEE80211_HDR_LEN);
  fc = ccmp_le16(out_frame);
  fc |= IEEE80211_FC_PROTECTED;
  ccmp_put_le16(out_frame, fc);

  out_frame[IEEE80211_HDR_LEN + 0u] = (uint8_t)(pn & 0xFFu);
  out_frame[IEEE80211_HDR_LEN + 1u] = (uint8_t)((pn >> 8) & 0xFFu);
  out_frame[IEEE80211_HDR_LEN + 2u] = 0u;
  out_frame[IEEE80211_HDR_LEN + 3u] = (uint8_t)(((key_id & 3u) << 6) | 0x20u);
  out_frame[IEEE80211_HDR_LEN + 4u] = (uint8_t)((pn >> 16) & 0xFFu);
  out_frame[IEEE80211_HDR_LEN + 5u] = (uint8_t)((pn >> 24) & 0xFFu);
  out_frame[IEEE80211_HDR_LEN + 6u] = (uint8_t)((pn >> 32) & 0xFFu);
  out_frame[IEEE80211_HDR_LEN + 7u] = (uint8_t)((pn >> 40) & 0xFFu);

  ccmp_build_nonce(out_frame + 10u, pn, nonce);
  ccmp_build_aad(out_frame, aad);
  ccmp_cbc_mac(tk, nonce, aad, plain_frame + IEEE80211_HDR_LEN, payload_len,
               tag);
  ccmp_ctr_crypt(tk, nonce, 1u, plain_frame + IEEE80211_HDR_LEN,
                 out_frame + IEEE80211_HDR_LEN + IEEE80211_CCMP_HDR_LEN,
                 payload_len);
  ccmp_ctr_crypt(tk, nonce, 0u, tag,
                 out_frame + IEEE80211_HDR_LEN + IEEE80211_CCMP_HDR_LEN +
                     payload_len,
                 IEEE80211_CCMP_MIC_LEN);

  *out_len = plain_len + IEEE80211_CCMP_HDR_LEN + IEEE80211_CCMP_MIC_LEN;
  wpa_zeroize(nonce, sizeof(nonce));
  wpa_zeroize(aad, sizeof(aad));
  wpa_zeroize(tag, sizeof(tag));
  return 0;
}

int wifi_ccmp_decrypt(const uint8_t tk[16], const uint8_t *enc_frame,
                      size_t enc_len, uint64_t *last_rx_pn, uint8_t *out_frame,
                      size_t out_cap, size_t *out_len, uint8_t *out_key_id) {
  uint8_t nonce[13];
  uint8_t aad[22];
  uint8_t expected_tag[8];
  uint8_t dec_mic[8];
  const uint8_t *ccmp_hdr;
  size_t payload_len;
  uint16_t fc;
  uint64_t pn;

  if (!tk || !enc_frame || !last_rx_pn || !out_frame || !out_len ||
      enc_len < IEEE80211_HDR_LEN + IEEE80211_CCMP_HDR_LEN +
                    IEEE80211_CCMP_MIC_LEN) {
    return -1;
  }

  fc = ccmp_le16(enc_frame);
  if ((fc & IEEE80211_FC_PROTECTED) == 0u) return -1;

  ccmp_hdr = enc_frame + IEEE80211_HDR_LEN;
  if ((ccmp_hdr[3] & 0x20u) == 0u) return -1; /* ExtIV required for CCMP */

  pn = (uint64_t)ccmp_hdr[0] | ((uint64_t)ccmp_hdr[1] << 8) |
       ((uint64_t)ccmp_hdr[4] << 16) | ((uint64_t)ccmp_hdr[5] << 24) |
       ((uint64_t)ccmp_hdr[6] << 32) | ((uint64_t)ccmp_hdr[7] << 40);
  if (pn == 0u || pn <= *last_rx_pn) return -2; /* Replay protection */

  payload_len = enc_len - IEEE80211_HDR_LEN - IEEE80211_CCMP_HDR_LEN -
                IEEE80211_CCMP_MIC_LEN;
  if (out_cap < IEEE80211_HDR_LEN + payload_len) return -1;

  ccmp_copy(out_frame, enc_frame, IEEE80211_HDR_LEN);
  ccmp_put_le16(out_frame, (uint16_t)(fc & (uint16_t)~IEEE80211_FC_PROTECTED));

  ccmp_build_nonce(enc_frame + 10u, pn, nonce);
  ccmp_build_aad(enc_frame, aad);

  ccmp_ctr_crypt(tk, nonce, 1u,
                 enc_frame + IEEE80211_HDR_LEN + IEEE80211_CCMP_HDR_LEN,
                 out_frame + IEEE80211_HDR_LEN, payload_len);
  ccmp_ctr_crypt(tk, nonce, 0u,
                 enc_frame + IEEE80211_HDR_LEN + IEEE80211_CCMP_HDR_LEN +
                     payload_len,
                 dec_mic, IEEE80211_CCMP_MIC_LEN);
  ccmp_cbc_mac(tk, nonce, aad, out_frame + IEEE80211_HDR_LEN, payload_len,
               expected_tag);

  if (!wpa_ct_equal(dec_mic, expected_tag, IEEE80211_CCMP_MIC_LEN)) {
    wpa_zeroize(out_frame, IEEE80211_HDR_LEN + payload_len);
    wpa_zeroize(nonce, sizeof(nonce));
    wpa_zeroize(aad, sizeof(aad));
    wpa_zeroize(expected_tag, sizeof(expected_tag));
    wpa_zeroize(dec_mic, sizeof(dec_mic));
    return -1;
  }

  *last_rx_pn = pn;
  *out_len = IEEE80211_HDR_LEN + payload_len;
  if (out_key_id) *out_key_id = (uint8_t)((ccmp_hdr[3] >> 6) & 0x03u);

  wpa_zeroize(nonce, sizeof(nonce));
  wpa_zeroize(aad, sizeof(aad));
  wpa_zeroize(expected_tag, sizeof(expected_tag));
  wpa_zeroize(dec_mic, sizeof(dec_mic));
  return 0;
}

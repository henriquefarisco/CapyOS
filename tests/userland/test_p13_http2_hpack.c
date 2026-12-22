/*
 * tests/userland/test_p13_http2_hpack.c — P13b-2a host ASan/UBSan test for
 * HTTP/2 framing (RFC 9113) and HPACK integer/header codec (RFC 7541).
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "capy_net_http2.h"
#include "capy_net_http2_huffman.h"

int main(void) {
  int f = 0;
  struct capy_h2_conn_state st;
  struct capy_h2_frame_hdr h_in, h_out;
  uint8_t raw[CAPY_H2_FRAME_HDR_LEN + 8u];
  uint8_t int_buf[8];
  size_t len = 0u, consumed = 0u, hcount = 0u;
  uint32_t val = 0u;
  struct capy_h2_header hdrs[8];

  capy_h2_conn_init(&st);
  if (capy_h2_next_stream(&st) != 1u || capy_h2_next_stream(&st) != 3u) f++;

  /* 1. Frame header roundtrip + oversized frame rejection. */
  h_in.length = 1234u; h_in.type = CAPY_H2_FRAME_HEADERS;
  h_in.flags = CAPY_H2_FLAG_END_HEADERS; h_in.stream_id = 3u;
  if (capy_h2_encode_frame_hdr(&h_in, raw) != 0) f++;
  if (capy_h2_decode_frame_hdr(raw, CAPY_H2_DEFAULT_MAX_FRAME, &h_out) != 0 ||
      h_out.length != 1234u || h_out.type != CAPY_H2_FRAME_HEADERS ||
      h_out.stream_id != 3u) f++;
  h_in.length = CAPY_H2_DEFAULT_MAX_FRAME + 1u;
  (void)capy_h2_encode_frame_hdr(&h_in, raw);
  if (capy_h2_decode_frame_hdr(raw, CAPY_H2_DEFAULT_MAX_FRAME, &h_out) == 0) f++;

  /* 2. SETTINGS validation + WINDOW_UPDATE overflow/zero rejection + GOAWAY. */
  {
    const uint8_t ok_set[6] = {0, CAPY_H2_SET_MAX_FRAME, 0, 0, 0x80, 0}; /* 32768 */
    const uint8_t bad_set[6] = {0, CAPY_H2_SET_MAX_FRAME, 0, 0, 0x10, 0}; /* <16384 */
    const uint8_t wu_zero[4] = {0, 0, 0, 0};
    const uint8_t wu_big[4] = {0x7F, 0xFF, 0xFF, 0xFF};
    const uint8_t goaway[8] = {0, 0, 0, 3, 0, 0, 0, 0};
    if (capy_h2_apply_settings(&st, ok_set, 6u) != 0 || st.max_frame_size != 32768u) f++;
    if (capy_h2_apply_settings(&st, bad_set, 6u) == 0) f++;
    if (capy_h2_apply_window_update(&st, wu_zero, 1) == 0) f++;
    if (capy_h2_apply_window_update(&st, wu_big, 1) == 0) f++; /* would overflow */
    if (capy_h2_apply_goaway(&st, 1u, goaway, 8u) == 0) f++; /* wrong stream */
    if (capy_h2_apply_goaway(&st, 0u, goaway, 8u) != 0 ||
        !st.goaway_received || st.goaway_last_stream != 3u ||
        capy_h2_next_stream(&st) != 0u) f++;
  }

  /* 3. PING ACK frame builder. */
  {
    const uint8_t op[8] = {1,2,3,4,5,6,7,8};
    if (capy_h2_build_ping_ack(op, raw) != 17 || raw[3] != CAPY_H2_FRAME_PING ||
        raw[4] != CAPY_H2_FLAG_ACK || memcmp(raw + 9, op, 8u) != 0) f++;
  }

  /* 4. RFC 7541 §5.1 / C.1.2 integer codec: 1337 with 5-bit prefix -> 0x1F, 0x9A, 0x0A. */
  if (capy_hpack_encode_int(1337u, 5u, 0x00u, int_buf, sizeof(int_buf), &len) != 0 ||
      len != 3u || int_buf[0] != 0x1Fu || int_buf[1] != 0x9Au || int_buf[2] != 0x0Au) f++;
  if (capy_hpack_decode_int(int_buf, len, 5u, &val, &consumed) != 0 ||
      val != 1337u || consumed != 3u) f++;

  /* 5. HPACK block: indexed :status 200 (0x88) + literal without indexing x-ok: yes. */
  {
    static const uint8_t blk[] = {
        0x88u,                         /* :status: 200 */
        0x00u, 0x04u, 'x', '-', 'o', 'k',
        0x03u, 'y', 'e', 's'
    };
    static const uint8_t bad_blk[] = {0x80u}; /* index 0 invalid */
    if (capy_hpack_decode_block(blk, sizeof(blk), hdrs, 8u, &hcount) != 0 ||
        hcount != 2u || strcmp(hdrs[0].name, ":status") != 0 ||
        strcmp(hdrs[0].value, "200") != 0 ||
        strcmp(hdrs[1].name, "x-ok") != 0 ||
        strcmp(hdrs[1].value, "yes") != 0) f++;
    if (capy_hpack_decode_block(bad_blk, sizeof(bad_blk), hdrs, 8u, &hcount) == 0) f++;
  }

  /* 6. P13b-2b: preface+SETTINGS, HPACK encoder roundtrip, dynamic table + eviction. */
  {
    uint8_t pfx[64], enc[256];
    size_t plen = 0u, elen = 0u;
    struct capy_h2_header req[4] = {
      {":method", "GET"},
      {":scheme", "https"},
      {":authority", "example.test"},
      {":path", "/hello"}
    };
    struct capy_h2_header bad_req[1] = {{"x-bad", "a\r\nb"}};
    struct capy_hpack_dyn dt;
    static const uint8_t inc1[] = {0x40u, 0x03u, 'k', '-', '1', 0x03u, 'v', 'a', 'l'};
    static const uint8_t ref1[] = {0xBEu}; /* index 62 = newest dynamic entry */
    if (capy_h2_build_preface_and_settings(pfx, sizeof(pfx), &plen) != 0 ||
        plen != 51u || memcmp(pfx, CAPY_H2_PREFACE, 24u) != 0) f++;
    if (capy_hpack_encode_headers(req, 4u, enc, sizeof(enc), &elen) != 0 ||
        capy_hpack_decode_block(enc, elen, hdrs, 8u, &hcount) != 0 ||
        hcount != 4u || strcmp(hdrs[0].value, "GET") != 0 ||
        strcmp(hdrs[1].value, "https") != 0 ||
        strcmp(hdrs[2].value, "example.test") != 0 ||
        strcmp(hdrs[3].value, "/hello") != 0) f++;
    if (capy_hpack_encode_headers(bad_req, 1u, enc, sizeof(enc), &elen) == 0) f++;
    capy_hpack_dyn_init(&dt, 64u);
    if (capy_hpack_decode_block_dyn(&dt, inc1, sizeof(inc1), hdrs, 8u, &hcount) != 0 ||
        dt.count != 1u || strcmp(hdrs[0].name, "k-1") != 0) f++;
    if (capy_hpack_decode_block_dyn(&dt, ref1, sizeof(ref1), hdrs, 8u, &hcount) != 0 ||
        strcmp(hdrs[0].name, "k-1") != 0 || strcmp(hdrs[0].value, "val") != 0) f++;
    /* Second incremental entry evicts the first under 64-byte cap (38 + 38 > 64). */
    if (capy_hpack_decode_block_dyn(&dt, inc1, sizeof(inc1), hdrs, 8u, &hcount) != 0 ||
        dt.count != 1u || dt.bytes > 64u) f++;
  }

  /* 7. P13b-2c: RFC 7541 Appendix C.4 official HPACK Huffman vectors. */
  {
    static const uint8_t h_www[] = {0xf1,0xe3,0xc2,0xe5,0xf2,0x3a,0x6b,0xa0,0xab,0x90,0xf4,0xff};
    static const uint8_t h_nocache[] = {0xa8,0xeb,0x10,0x64,0x9c,0xbf};
    static const uint8_t h_ckey[] = {0x25,0xa8,0x49,0xe9,0x5b,0xa9,0x7d,0x7f};
    static const uint8_t h_cval[] = {0x25,0xa8,0x49,0xe9,0x5b,0xb8,0xe8,0xb4,0xbf};
    static const uint8_t h_date[] = {
      0xd0,0x7a,0xbe,0x94,0x10,0x54,0xd4,0x44,0xa8,0x20,0x05,0x95,
      0x04,0x0b,0x81,0x66,0xe0,0x82,0xa6,0x2d,0x1b,0xff
    };
    static const uint8_t h_hdr_blk[] = {
      0x41u, 0x8cu, 0xf1,0xe3,0xc2,0xe5,0xf2,0x3a,0x6b,0xa0,0xab,0x90,0xf4,0xff
    };
    static const uint8_t bad_pad[] = {0xa8,0xeb,0x10,0x64,0x9c,0xbe}; /* non-1 pad */
    static const uint8_t bad_overlong[] = {0xff}; /* 8 bits of 1s padding */
    static const uint8_t bad_eos[] = {0xff,0xff,0xff,0xfc}; /* explicit EOS */
    char out[128];
    size_t olen = 0u;
    struct capy_hpack_dyn dt;

    if (capy_hpack_huffman_decode(h_www, sizeof(h_www), out, sizeof(out), &olen) != 0 ||
        strcmp(out, "www.example.com") != 0) f++;
    if (capy_hpack_huffman_decode(h_nocache, sizeof(h_nocache), out, sizeof(out), &olen) != 0 ||
        strcmp(out, "no-cache") != 0) f++;
    if (capy_hpack_huffman_decode(h_ckey, sizeof(h_ckey), out, sizeof(out), &olen) != 0 ||
        strcmp(out, "custom-key") != 0) f++;
    if (capy_hpack_huffman_decode(h_cval, sizeof(h_cval), out, sizeof(out), &olen) != 0 ||
        strcmp(out, "custom-value") != 0) f++;
    if (capy_hpack_huffman_decode(h_date, sizeof(h_date), out, sizeof(out), &olen) != 0 ||
        strcmp(out, "Mon, 21 Oct 2013 20:13:21 GMT") != 0) f++;
    if (capy_hpack_huffman_decode(bad_pad, sizeof(bad_pad), out, sizeof(out), &olen) == 0) f++;
    if (capy_hpack_huffman_decode(bad_overlong, sizeof(bad_overlong), out, sizeof(out), &olen) == 0) f++;
    if (capy_hpack_huffman_decode(bad_eos, sizeof(bad_eos), out, sizeof(out), &olen) == 0) f++;

    capy_hpack_dyn_init(&dt, 4096u);
    if (capy_hpack_decode_block_dyn(&dt, h_hdr_blk, sizeof(h_hdr_blk), hdrs, 8u, &hcount) != 0 ||
        hcount != 1u || strcmp(hdrs[0].name, ":authority") != 0 ||
        strcmp(hdrs[0].value, "www.example.com") != 0) f++;
  }

  printf("[test_p13_http2_hpack] failures=%d\n", f);
  return f ? 1 : 0;
}

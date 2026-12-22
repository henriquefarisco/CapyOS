/*
 * tests/userland/test_p13_http2_client.c — P13b-2d host ASan/UBSan test for
 * transport-agnostic HTTP/2 client session loop (RFC 9113): preface, SETTINGS
 * ACK, PING ACK, interleaved multi-stream multiplexing, HPACK dynamic/Huffman
 * headers, CONTINUATION, PADDED DATA, WINDOW_UPDATE, RST_STREAM, GOAWAY, and
 * fail-closed framing rejections.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "capy_net_http2_client.h"

struct mock_pipe {
  uint8_t rx[8192];
  size_t rx_len;
  size_t rx_pos;
  uint8_t tx[8192];
  size_t tx_len;
};

static int mp_read(void *ctx, uint8_t *buf, size_t len) {
  struct mock_pipe *p = (struct mock_pipe *)ctx;
  size_t rem = p->rx_len - p->rx_pos;
  size_t take = (rem < len) ? rem : len;
  if (take == 0u) return 0;
  /* Feed partial slices (<=7 B) to stress exact-read loop. */
  if (take > 7u) take = 7u;
  memcpy(buf, p->rx + p->rx_pos, take);
  p->rx_pos += take;
  return (int)take;
}

static int mp_write(void *ctx, const uint8_t *buf, size_t len) {
  struct mock_pipe *p = (struct mock_pipe *)ctx;
  if (len > sizeof(p->tx) - p->tx_len) return -1;
  memcpy(p->tx + p->tx_len, buf, len);
  p->tx_len += len;
  return (int)len;
}

static void push_frame(struct mock_pipe *p, uint8_t type, uint8_t flags,
                       uint32_t sid, const uint8_t *pl, uint32_t len) {
  struct capy_h2_frame_hdr h = {len, type, flags, sid};
  capy_h2_encode_frame_hdr(&h, p->rx + p->rx_len);
  p->rx_len += CAPY_H2_FRAME_HDR_LEN;
  if (len > 0u) {
    memcpy(p->rx + p->rx_len, pl, len);
    p->rx_len += len;
  }
}

int main(void) {
  int f = 0;
  struct mock_pipe pipe;
  struct capy_h2_client *cli = (struct capy_h2_client *)calloc(1u, sizeof(*cli));
  struct capy_h2_io io = {mp_read, mp_write, &pipe};
  struct capy_h2_stream_resp streams[3];
  uint8_t body1[128], body2[128], body3[64];
  uint32_t s1 = 0u, s2 = 0u, s3 = 0u;
  const struct capy_h2_header extra[1] = {{"X-Req", "1"}};
  int rc;

  memset(&pipe, 0, sizeof(pipe));
  memset(streams, 0, sizeof(streams));
  capy_h2_client_init(cli, io);

  if (capy_h2_client_open_stream(cli, "GET", "https", "example.test", "/a",
                                 extra, 1u, NULL, 0u, &s1) != CAPY_H2C_OK ||
      s1 != 1u) f++;
  if (capy_h2_client_open_stream(cli, "POST", "https", "example.test", "/b",
                                 NULL, 0u, (const uint8_t *)"hi", 2u,
                                 &s2) != CAPY_H2C_OK ||
      s2 != 3u) f++;
  if (capy_h2_client_open_stream(cli, "GET", "https", "example.test", "/c",
                                 NULL, 0u, NULL, 0u, &s3) != CAPY_H2C_OK ||
      s3 != 5u) f++;

  /* Check client preface starts tx buffer. */
  if (pipe.tx_len < CAPY_H2_PREFACE_LEN ||
      memcmp(pipe.tx, CAPY_H2_PREFACE, CAPY_H2_PREFACE_LEN) != 0) f++;

  streams[0].stream_id = s1; streams[0].body = body1; streams[0].body_cap = sizeof(body1);
  streams[1].stream_id = s2; streams[1].body = body2; streams[1].body_cap = sizeof(body2);
  streams[2].stream_id = s3; streams[2].body = body3; streams[2].body_cap = sizeof(body3);

  /* Peer sends: SETTINGS, PING, HEADERS(s2 with Huffman "www.example.com" RFC7541 C.4.1),
   * DATA(s2 padded END_STREAM), HEADERS(s1 split via CONTINUATION),
   * DATA(s1 part1 + part2 END_STREAM), RST_STREAM(s3), GOAWAY(last=3, err=0). */
  {
    uint8_t set_pl[6] = {0x00, 0x05, 0x00, 0x00, 0x40, 0x00}; /* MAX_FRAME=16384 */
    uint8_t ping_pl[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    /* :status 200 (0x88) + :authority (0x41) + Huffman "www.example.com" (12B) */
    uint8_t h_s2[15] = {
        0x88u, 0x41u, 0x8Cu,
        0xF1u, 0xE3u, 0xC2u, 0xE5u, 0xF2u, 0x3Au,
        0x6Bu, 0xA0u, 0xABu, 0x90u, 0xF4u, 0xFFu};
    uint8_t d_s2[8] = {3u, 'B', 'o', 'd', 'y', 0u, 0u, 0u}; /* pad=3 */
    uint8_t h_s1_a[1] = {0x88u}; /* :status 200 */
    uint8_t h_s1_b[9] = {0x40u, 0x02u, 'x', 'k', 0x02u, 'o', 'k', 0x80u, 0x00u};
    uint8_t rst_pl[4] = {0x00, 0x00, 0x00, 0x08}; /* CANCEL */
    uint8_t go_pl[8] = {0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00};

    push_frame(&pipe, CAPY_H2_FRAME_SETTINGS, 0u, 0u, set_pl, sizeof(set_pl));
    push_frame(&pipe, CAPY_H2_FRAME_PING, 0u, 0u, ping_pl, sizeof(ping_pl));
    push_frame(&pipe, CAPY_H2_FRAME_HEADERS, CAPY_H2_FLAG_END_HEADERS, s2,
               h_s2, sizeof(h_s2));
    push_frame(&pipe, CAPY_H2_FRAME_DATA,
               CAPY_H2_FLAG_PADDED | CAPY_H2_FLAG_END_STREAM, s2,
               d_s2, sizeof(d_s2));
    push_frame(&pipe, CAPY_H2_FRAME_HEADERS, 0u, s1, h_s1_a, sizeof(h_s1_a));
    push_frame(&pipe, CAPY_H2_FRAME_CONTINUATION, CAPY_H2_FLAG_END_HEADERS, s1,
               h_s1_b, 7u);
    push_frame(&pipe, CAPY_H2_FRAME_DATA, 0u, s1, (const uint8_t *)"Hel", 3u);
    push_frame(&pipe, CAPY_H2_FRAME_DATA, CAPY_H2_FLAG_END_STREAM, s1,
               (const uint8_t *)"lo!", 3u);
    push_frame(&pipe, CAPY_H2_FRAME_RST_STREAM, 0u, s3, rst_pl, sizeof(rst_pl));
    push_frame(&pipe, CAPY_H2_FRAME_GOAWAY, 0u, 0u, go_pl, sizeof(go_pl));
  }

  do {
    rc = capy_h2_client_poll_frame(cli, streams, 3u);
    if (rc < 0) { f++; break; }
  } while (rc == CAPY_H2C_OK);

  if (streams[0].status_code != 200 || !streams[0].done ||
      streams[0].body_len != 6u || memcmp(streams[0].body, "Hello!", 6u) != 0 ||
      streams[0].header_count != 1u ||
      strcmp(streams[0].headers[0].name, "xk") != 0 ||
      strcmp(streams[0].headers[0].value, "ok") != 0) f++;
  if (streams[1].status_code != 200 || !streams[1].done ||
      streams[1].body_len != 4u || memcmp(streams[1].body, "Body", 4u) != 0 ||
      streams[1].header_count != 1u ||
      strcmp(streams[1].headers[0].value, "www.example.com") != 0) f++;
  if (!streams[2].reset || !streams[2].done || streams[2].reset_error != 8u) f++;
  if (!cli->conn.goaway_received || cli->conn.goaway_last_stream != 3u) f++;

  /* After GOAWAY, opening a new stream must fail closed. */
  if (capy_h2_client_open_stream(cli, "GET", "https", "example.test", "/d",
                                 NULL, 0u, NULL, 0u, &s1) != CAPY_H2C_ERR_GOAWAY)
    f++;

  /* Verify SETTINGS ACK and PING ACK frames were written onto tx. */
  {
    int saw_set_ack = 0, saw_ping_ack = 0, saw_win_upd = 0;
    size_t pos = CAPY_H2_PREFACE_LEN;
    while (pos + CAPY_H2_FRAME_HDR_LEN <= pipe.tx_len) {
      struct capy_h2_frame_hdr h;
      if (capy_h2_decode_frame_hdr(pipe.tx + pos, CAPY_H2_DEFAULT_MAX_FRAME,
                                   &h) != 0) { f++; break; }
      if (h.type == CAPY_H2_FRAME_SETTINGS && (h.flags & CAPY_H2_FLAG_ACK) != 0u)
        saw_set_ack = 1;
      if (h.type == CAPY_H2_FRAME_PING && (h.flags & CAPY_H2_FLAG_ACK) != 0u &&
          h.length == 8u && pipe.tx[pos + CAPY_H2_FRAME_HDR_LEN] == 1u)
        saw_ping_ack = 1;
      if (h.type == CAPY_H2_FRAME_WINDOW_UPDATE) saw_win_upd = 1;
      pos += CAPY_H2_FRAME_HDR_LEN + h.length;
    }
    if (!saw_set_ack || !saw_ping_ack || !saw_win_upd) f++;
  }

  /* Negative checks: bad PADDED length and invalid PING stream_id != 0. */
  memset(&pipe, 0, sizeof(pipe));
  capy_h2_client_init(cli, io);
  {
    uint8_t bad_pad[3] = {5u, 'a', 'b'};
    push_frame(&pipe, CAPY_H2_FRAME_DATA, CAPY_H2_FLAG_PADDED, 1u,
               bad_pad, sizeof(bad_pad));
    if (capy_h2_client_poll_frame(cli, streams, 3u) != CAPY_H2C_ERR_PROTO) f++;
  }
  memset(&pipe, 0, sizeof(pipe));
  capy_h2_client_init(cli, io);
  {
    uint8_t ping_pl[8] = {0};
    push_frame(&pipe, CAPY_H2_FRAME_PING, 0u, 1u, ping_pl, sizeof(ping_pl));
    if (capy_h2_client_poll_frame(cli, streams, 3u) != CAPY_H2C_ERR_PROTO) f++;
  }

  free(cli);
  printf("[test_p13_http2_client] failures=%d\n", f);
  return f ? 1 : 0;
}

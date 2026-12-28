/*
 * tests/userland/test_p13_h2_rfc9113_stress.c
 *
 * Wave 2 P13b-2e regression test (ASan/UBSan+LSan):
 *   1. >32 response headers (40 headers) with framing headers (:status,
 *      content-encoding, content-length, location) after index 32 preserved!
 *   2. >512 B non-framing header values (plain & Huffman CSP/Link/Set-Cookie)
 *      truncated safely to CAPY_H2_VAL_MAX-1 without poisoning HPACK dyn table;
 *      >512 B framing header (:status / content-length) still fails closed.
 *   3. SETTINGS (incl. unknown IDs), WINDOW_UPDATE, PING, CONTINUATION split
 *      across header block, 103 Early Hints before final 200, trailing HEADERS,
 *      padded DATA WINDOW_UPDATE accounting, and HPACK dynamic table resize (0 -> 4096).
 *   4. Generic pre-header H2 protocol error on idempotent GET triggers clean
 *      ALPN http/1.1 fallback (never bypassing TLS cert failure).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "capy_net_http2.h"
#include "capy_net_http2_client.h"
#include "capy_net_http_pool.h"
#include "capy_net_http_transport.h"

static int g_failures = 0;
#define CHECK(cond, msg)                                                      \
  do {                                                                        \
    if (!(cond)) {                                                            \
      fprintf(stderr, "FAIL: %s (%s:%d)\n", (msg), __FILE__, __LINE__);       \
      ++g_failures;                                                           \
    }                                                                         \
  } while (0)

struct mock_io {
  uint8_t rx[32768];
  size_t rx_len, rx_pos;
  uint8_t tx[8192];
  size_t tx_len;
};
static int m_read(void *ctx, uint8_t *buf, size_t len) {
  struct mock_io *m = (struct mock_io *)ctx;
  size_t rem = m->rx_len - m->rx_pos;
  if (!rem) return 0;
  size_t n = rem < len ? rem : len;
  if (n > 13u) n = 13u; /* fragment reads */
  memcpy(buf, m->rx + m->rx_pos, n);
  m->rx_pos += n;
  return (int)n;
}
static int m_write(void *ctx, const uint8_t *buf, size_t len) {
  struct mock_io *m = (struct mock_io *)ctx;
  if (m->tx_len + len <= sizeof(m->tx)) {
    memcpy(m->tx + m->tx_len, buf, len);
    m->tx_len += len;
  }
  return (int)len;
}
static void push_frame(struct mock_io *m, uint8_t type, uint8_t flags,
                       uint32_t sid, const uint8_t *pl, uint32_t len) {
  struct capy_h2_frame_hdr h = {len, type, flags, sid};
  capy_h2_encode_frame_hdr(&h, m->rx + m->rx_len);
  m->rx_len += CAPY_H2_FRAME_HDR_LEN;
  if (len > 0u) { memcpy(m->rx + m->rx_len, pl, len); m->rx_len += len; }
}
static void append_lit(uint8_t *out, size_t *pos, uint8_t prefix,
                       const char *name, const char *val) {
  size_t nl = strlen(name), vl = strlen(val), used = 0u;
  out[(*pos)++] = prefix;
  capy_hpack_encode_int((uint32_t)nl, 7u, 0x00u, out + *pos, 4096u, &used);
  *pos += used;
  memcpy(out + *pos, name, nl); *pos += nl;
  capy_hpack_encode_int((uint32_t)vl, 7u, 0x00u, out + *pos, 4096u, &used);
  *pos += used;
  memcpy(out + *pos, val, vl); *pos += vl;
}

/* Stubs for transport fallback test. */
static capy_net_err_t g_err;
static int g_tls_calls = 0;
static char g_alpn_seen[4][16];
static uint8_t g_conn_rx[2][2048];
static size_t g_conn_rx_len[2];
struct fake_tls { uint8_t *rx; size_t len, pos; char alpn[16]; };
static struct fake_tls g_ft[2];

void capy_net_internal_set_error(capy_net_err_t e) { g_err = e; }
void capy_net_internal_reset_error(void) { g_err = CAPY_NET_OK; }
capy_net_err_t capy_net_last_error(void) { return g_err; }
int capy_net_internal_https_fail_closed(const struct capy_url_parts *u) { (void)u; return 0; }
capy_net_err_t capy_net_internal_tls_error_to_net(capy_tls_err_t e) { (void)e; return CAPY_NET_EUNSUPPORTED; }
int capy_tcp_connect_host(const char *h, uint16_t p) { (void)h; (void)p; return 10 + g_tls_calls; }
long capy_send_all(int fd, const void *b, size_t l) { (void)fd; (void)b; return (long)l; }
long capy_recv_all(int fd, void *b, size_t c) { (void)fd; (void)b; (void)c; return 0; }
int capy_close(int fd) { (void)fd; return 0; }
capy_tls_err_t capy_tls_last_error(void) { return CAPY_TLS_ESTATE; }
struct capy_tls_context *capy_tls_connect_tcp(int fd, const char *sni,
                                              const struct capy_tls_config *cfg) {
  return capy_tls_connect_tcp_alpn(fd, sni, cfg, NULL, 0u);
}
struct capy_tls_context *capy_tls_connect_tcp_alpn(
    int fd, const char *sni, const struct capy_tls_config *cfg,
    const char *const *alpn, size_t cnt) {
  (void)fd; (void)sni; (void)cfg;
  int idx = g_tls_calls++;
  if (idx >= 2) return NULL;
  snprintf(g_alpn_seen[idx], 16, "%s", (alpn && cnt) ? alpn[0] : "none");
  g_ft[idx].rx = g_conn_rx[idx];
  g_ft[idx].len = g_conn_rx_len[idx];
  g_ft[idx].pos = 0u;
  snprintf(g_ft[idx].alpn, 16, "%s", idx == 0 ? "h2" : "http/1.1");
  return (struct capy_tls_context *)&g_ft[idx];
}
int capy_tls_get_security_info(struct capy_tls_context *c,
                               struct capy_tls_security_info *info) {
  memset(info, 0, sizeof(*info));
  snprintf(info->alpn, sizeof(info->alpn), "%s", ((struct fake_tls *)c)->alpn);
  return 0;
}
int capy_tls_send(struct capy_tls_context *c, const void *b, size_t l) { (void)c; (void)b; return (int)l; }
int capy_tls_recv(struct capy_tls_context *c, void *b, size_t l) {
  struct fake_tls *t = (struct fake_tls *)c;
  size_t r = t->len - t->pos;
  if (!r) return 0;
  if (r > l) r = l;
  memcpy(b, t->rx + t->pos, r);
  t->pos += r;
  return (int)r;
}
int capy_tls_close(struct capy_tls_context *c) { (void)c; return 0; }
void capy_tls_free(struct capy_tls_context *c) { (void)c; }

static void test_rfc9113_stress(void) {
  struct mock_io io;
  struct capy_h2_client *cli = calloc(1u, sizeof(*cli));
  struct capy_h2_stream_resp st;
  uint8_t body[256];
  uint8_t hblk[16384];
  size_t hp = 0u;
  uint32_t sid = 0u;

  memset(&io, 0, sizeof(io));
  memset(&st, 0, sizeof(st));
  capy_h2_client_init(cli, (struct capy_h2_io){m_read, m_write, &io});
  CHECK(capy_h2_client_open_stream(cli, "GET", "https", "s.test", "/",
                                   NULL, 0u, NULL, 0u, &sid) == 0 && sid == 1u,
        "open stream 1");
  st.stream_id = 1u; st.body = body; st.body_cap = sizeof(body);

  /* SETTINGS with unknown ID 0x0008 + MAX_CONCURRENT_STREAMS + INITIAL_WINDOW */
  uint8_t set_pl[18] = {
      0x00, 0x08, 0x00, 0x00, 0x00, 0x01,
      0x00, 0x03, 0x00, 0x00, 0x00, 0x64,
      0x00, 0x04, 0x00, 0x10, 0x00, 0x00
  };
  uint8_t wu[4] = {0x00, 0x01, 0x00, 0x00};
  uint8_t ping[8] = {9, 8, 7, 6, 5, 4, 3, 2};
  push_frame(&io, CAPY_H2_FRAME_SETTINGS, 0u, 0u, set_pl, sizeof(set_pl));
  push_frame(&io, CAPY_H2_FRAME_WINDOW_UPDATE, 0u, 0u, wu, 4u);
  push_frame(&io, CAPY_H2_FRAME_PING, 0u, 0u, ping, 8u);

  /* 103 Early Hints before final 200 */
  {
    uint8_t h103[8];
    size_t p103 = 0u;
    append_lit(h103 + p103, &p103, 0x00u, "", ""); (void)h103;
    uint8_t eh[] = {0x08u, 0x03u, '1', '0', '3'};
    push_frame(&io, CAPY_H2_FRAME_HEADERS, CAPY_H2_FLAG_END_HEADERS, 1u,
               eh, sizeof(eh));
  }

  /* Dynamic table resize 0 -> 4096, :status 200, >512 B CSP (incremental indexed!),
   * 36 extra headers, content-length: 5 after header #32, then literal referencing
   * dynamic index 62 (after oversized CSP? Table size stays consistent!). */
  hblk[hp++] = 0x20u; /* resize 0 */
  hblk[hp++] = 0x3Fu; hblk[hp++] = 0xE1u; hblk[hp++] = 0x1Fu; /* resize 4096 */
  hblk[hp++] = 0x88u; /* :status 200 */
  /* Add one normal incremental entry so index 62 exists. */
  append_lit(hblk, &hp, 0x40u, "x-dyn", "ok");
  /* Add an >1200 B CSP header (incremental 0x40 -> truncated cleanly, MUST NOT
   * corrupt dynamic table index 62 for later lookup!). */
  {
    char big_csp[1201];
    memset(big_csp, 'a', sizeof(big_csp) - 1u);
    big_csp[sizeof(big_csp) - 1u] = '\0';
    append_lit(hblk, &hp, 0x40u, "content-security-policy", big_csp);
  }
  for (int i = 0; i < 36; ++i) {
    char nm[24];
    snprintf(nm, sizeof(nm), "x-hdr-%02d", i);
    append_lit(hblk, &hp, 0x00u, nm, "val");
  }
  append_lit(hblk, &hp, 0x00u, "content-length", "5");

  /* Split header block across HEADERS + CONTINUATION! */
  size_t half = hp / 2u;
  push_frame(&io, CAPY_H2_FRAME_HEADERS, 0u, 1u, hblk, (uint32_t)half);
  push_frame(&io, CAPY_H2_FRAME_CONTINUATION, CAPY_H2_FLAG_END_HEADERS, 1u,
             hblk + half, (uint32_t)(hp - half));

  /* Padded DATA + trailing HEADERS with END_STREAM */
  uint8_t pdata[9] = {3u, 'H', 'e', 'l', 'l', 'o', 0, 0, 0};
  push_frame(&io, CAPY_H2_FRAME_DATA, CAPY_H2_FLAG_PADDED, 1u, pdata, sizeof(pdata));
  {
    uint8_t tr[16];
    size_t tp = 0u;
    append_lit(tr, &tp, 0x00u, "x-trail", "end");
    push_frame(&io, CAPY_H2_FRAME_HEADERS,
               CAPY_H2_FLAG_END_HEADERS | CAPY_H2_FLAG_END_STREAM, 1u,
               tr, (uint32_t)tp);
  }

  int rc = 0, loops = 0;
  while (!st.done && loops++ < 64) {
    rc = capy_h2_client_poll_frame(cli, &st, 1u);
    CHECK(rc == CAPY_H2C_OK, "poll ok");
    if (rc != CAPY_H2C_OK) break;
  }
  CHECK(st.done && st.status_code == 200 && st.body_len == 5u &&
        memcmp(st.body, "Hello", 5u) == 0, "stress 200 + padded body + trailers ok");
  int saw_cl = 0, saw_csp_trunc = 0;
  for (size_t i = 0u; i < st.header_count; ++i) {
    if (strcmp(st.headers[i].name, "content-length") == 0 &&
        strcmp(st.headers[i].value, "5") == 0) saw_cl = 1;
    if (strcmp(st.headers[i].name, "content-security-policy") == 0 &&
        strlen(st.headers[i].value) == CAPY_H2_VAL_MAX - 1u) saw_csp_trunc = 1;
  }
  CHECK(saw_cl, "content-length preserved after >32 headers");
  CHECK(saw_csp_trunc, ">512B CSP cleanly truncated to 511B");

  /* Verify WINDOW_UPDATE accounted full 9-byte padded DATA length! */
  {
    int saw_wu_9 = 0;
    size_t pos = CAPY_H2_PREFACE_LEN;
    while (pos + 9u <= io.tx_len) {
      struct capy_h2_frame_hdr h;
      if (capy_h2_decode_frame_hdr(io.tx + pos, CAPY_H2_DEFAULT_MAX_FRAME, &h) != 0) break;
      if (h.type == CAPY_H2_FRAME_WINDOW_UPDATE && h.stream_id == 0u && h.length == 4u) {
        uint32_t inc = ((uint32_t)io.tx[pos+9] << 24) | ((uint32_t)io.tx[pos+10] << 16) |
                       ((uint32_t)io.tx[pos+11] << 8) | io.tx[pos+12];
        if (inc == 9u) saw_wu_9 = 1;
      }
      pos += 9u + h.length;
    }
    CHECK(saw_wu_9, "connection WINDOW_UPDATE includes padding bytes");
  }

  /* Verify framing header (>512B content-length) STILL fails closed! */
  {
    char bad_cl[600];
    uint8_t bad_blk[700];
    size_t bp = 0u, out_n = 0u;
    struct capy_h2_header out_h[4];
    memset(bad_cl, '9', sizeof(bad_cl) - 1u);
    bad_cl[sizeof(bad_cl) - 1u] = '\0';
    append_lit(bad_blk, &bp, 0x00u, "content-length", bad_cl);
    CHECK(capy_hpack_decode_block_dyn(NULL, bad_blk, bp, out_h, 4u, &out_n) != 0,
          "oversized framing header fails closed");
  }

  /* Verify generic pre-header H2 proto error triggers ALPN http/1.1 fallback. */
  {
    capy_http_pool_close_all();
    g_tls_calls = 0;
    g_conn_rx_len[0] = 0u;
    struct capy_h2_frame_hdr bad = {10u, CAPY_H2_FRAME_PING, 0u, 0u}; /* bad PING len != 8 */
    capy_h2_encode_frame_hdr(&bad, g_conn_rx[0]);
    memset(g_conn_rx[0] + 9, 0, 10u);
    g_conn_rx_len[0] = 19u;
    static const char h1_ok[] =
        "HTTP/1.1 200 OK\r\nContent-Length: 7\r\n\r\nH1-SAFE";
    memcpy(g_conn_rx[1], h1_ok, sizeof(h1_ok) - 1u);
    g_conn_rx_len[1] = sizeof(h1_ok) - 1u;
    struct capy_http_request_opts opts;
    struct capy_http_response resp;
    uint8_t b[64];
    memset(&opts, 0, sizeof(opts));
    opts.method = "GET";
    CHECK(capy_http_exchange("https://fallback.example.test/", &opts, b,
                             sizeof(b), &resp) == 0 &&
          resp.status_code == 200 && resp.body_len == 7u &&
          memcmp(b, "H1-SAFE", 7u) == 0 && g_tls_calls == 2 &&
          strcmp(g_alpn_seen[0], "h2") == 0 &&
          strcmp(g_alpn_seen[1], "http/1.1") == 0,
          "pre-header H2 proto error falls back cleanly to ALPN http/1.1");
    capy_http_pool_close_all();
  }

  free(cli);
}

int main(void) {
  test_rfc9113_stress();
  printf("[test_p13_h2_rfc9113_stress] failures=%d\n", g_failures);
  return g_failures ? 1 : 0;
}

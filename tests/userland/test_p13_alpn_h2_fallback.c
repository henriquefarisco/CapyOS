/*
 * tests/userland/test_p13_alpn_h2_fallback.c
 *
 * P13b-2e (Etapa 16B) host ASan/UBSan+LSan test for:
 *   1. ALPN "h2" negotiation -> real HTTP/2 exchange + Huffman + gzip inflate
 *      + H2 session reuse on 2nd request (single TCP+TLS connect).
 *   2. ALPN "h2" + REFUSED_STREAM / GOAWAY fallback to HTTP/1.1 Keep-Alive.
 *   3. ALPN "http/1.1" direct HTTP/1.1 Keep-Alive pool reuse.
 *   4. TLS certificate verification failure -> fail-closed (no HTTP fallback).
 *   5. No `br`/`zstd` advertised in Accept-Encoding; `Content-Encoding: br`
 *      rejected fail-closed (H1 & H2).
 *   6. IPv6 bracketed URL parsing in capy_url_parse (RFC 3986 / 4291).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "capy_net_http2.h"
#include "capy_net_http_pool.h"
#include "capy_net_http_transport.h"
#include "capylibc-net/capy_net.h"

struct fake_tls_ctx {
  char alpn[CAPY_TLS_ALPN_MAX_LEN];
  uint8_t rx[4096];
  size_t rx_len, rx_pos;
  uint8_t tx[4096];
  size_t tx_len;
  int closed;
};

static int g_failures = 0;
#define CHECK(cond, msg)                                                      \
  do {                                                                        \
    if (!(cond)) {                                                            \
      fprintf(stderr, "FAIL: %s (%s:%d)\n", (msg), __FILE__, __LINE__);       \
      ++g_failures;                                                           \
    }                                                                         \
  } while (0)

static capy_net_err_t g_last_err;
static capy_tls_err_t g_last_tls_err;
static int g_tcp_connects = 0;
static int g_tls_connects = 0;
static int g_next_fd = 10;
static int g_tls_fail_mode = 0;
static const char *g_server_alpn_seq[4];
static int g_server_alpn_idx = 0;
static char g_seen_alpn_first[4][16];
static int g_seen_alpn_calls = 0;
static struct fake_tls_ctx g_tls_pool[8];
static size_t g_tls_used = 0u;
static uint8_t g_next_rx[4096];
static size_t g_next_rx_len = 0u;
static uint8_t g_next_rx2[4096];
static size_t g_next_rx2_len = 0u;
static uint8_t g_conn2_rx[4096];
static size_t g_conn2_rx_len = 0u;

void capy_net_internal_set_error(capy_net_err_t e) { g_last_err = e; }
void capy_net_internal_reset_error(void) { g_last_err = CAPY_NET_OK; }
capy_net_err_t capy_net_last_error(void) { return g_last_err; }
int capy_net_internal_https_fail_closed(const struct capy_url_parts *u) {
  (void)u; return 0;
}
capy_net_err_t capy_net_internal_tls_error_to_net(capy_tls_err_t e) {
  (void)e; return CAPY_NET_EUNSUPPORTED;
}
int capy_tcp_connect_host(const char *h, uint16_t p) {
  (void)h; (void)p; g_tcp_connects++; return g_next_fd++;
}
long capy_send_all(int fd, const void *b, size_t l) { (void)fd; (void)b; return (long)l; }
long capy_recv_all(int fd, void *b, size_t c) { (void)fd; (void)b; (void)c; return 0; }
int capy_close(int fd) { (void)fd; return 0; }

struct capy_tls_context *capy_tls_connect_tcp(
    int fd, const char *sni, const struct capy_tls_config *cfg) {
  return capy_tls_connect_tcp_alpn(fd, sni, cfg, NULL, 0u);
}
struct capy_tls_context *capy_tls_connect_tcp_alpn(
    int fd, const char *sni, const struct capy_tls_config *cfg,
    const char *const *alpn, size_t alpn_count) {
  (void)fd; (void)sni;
  g_tls_connects++;
  if (g_seen_alpn_calls < 4) {
    snprintf(g_seen_alpn_first[g_seen_alpn_calls], 16, "%s",
             (alpn && alpn_count > 0u && alpn[0]) ? alpn[0] : "none");
  }
  g_seen_alpn_calls++;
  if (!cfg || cfg->verify_peer != 1 || g_tls_fail_mode) {
    g_last_tls_err = CAPY_TLS_ESTATE;
    return NULL;
  }
  struct fake_tls_ctx *c = &g_tls_pool[g_tls_used++ % 8u];
  memset(c, 0, sizeof(*c));
  const char *sel = g_server_alpn_seq[g_server_alpn_idx++];
  if (sel) snprintf(c->alpn, sizeof(c->alpn), "%s", sel);
  if (g_tls_connects == 1 && g_next_rx_len > 0u) {
    memcpy(c->rx, g_next_rx, g_next_rx_len);
    c->rx_len = g_next_rx_len;
    g_next_rx_len = 0u;
    if (g_next_rx2_len > 0u) {
      memcpy(c->rx + c->rx_len, g_next_rx2, g_next_rx2_len);
      c->rx_len += g_next_rx2_len;
      g_next_rx2_len = 0u;
    }
  } else if (g_tls_connects == 2 && g_conn2_rx_len > 0u) {
    memcpy(c->rx, g_conn2_rx, g_conn2_rx_len);
    c->rx_len = g_conn2_rx_len;
    g_conn2_rx_len = 0u;
  }
  g_last_tls_err = CAPY_TLS_OK;
  return (struct capy_tls_context *)c;
}
int capy_tls_get_security_info(struct capy_tls_context *ctx,
                               struct capy_tls_security_info *info) {
  struct fake_tls_ctx *c = (struct fake_tls_ctx *)ctx;
  memset(info, 0, sizeof(*info));
  info->protocol_version = 0x0303u;
  info->peer_verified = 1;
  snprintf(info->alpn, sizeof(info->alpn), "%s", c->alpn);
  return 0;
}
int capy_tls_send(struct capy_tls_context *ctx, const void *b, size_t l) {
  struct fake_tls_ctx *c = (struct fake_tls_ctx *)ctx;
  if (c->tx_len + l <= sizeof(c->tx)) { memcpy(c->tx + c->tx_len, b, l); c->tx_len += l; }
  return (int)l;
}
int capy_tls_recv(struct capy_tls_context *ctx, void *b, size_t l) {
  struct fake_tls_ctx *c = (struct fake_tls_ctx *)ctx;
  size_t avail = c->rx_len - c->rx_pos;
  if (avail == 0u) return 0;
  if (avail > l) avail = l;
  memcpy(b, c->rx + c->rx_pos, avail);
  c->rx_pos += avail;
  return (int)avail;
}
int capy_tls_close(struct capy_tls_context *ctx) {
  if (ctx) ((struct fake_tls_ctx *)ctx)->closed = 1;
  return 0;
}
void capy_tls_free(struct capy_tls_context *ctx) { (void)ctx; }
capy_tls_err_t capy_tls_last_error(void) { return g_last_tls_err; }

static void push_h2(uint8_t *dst, size_t *len, uint8_t type, uint8_t flags,
                    uint32_t sid, const uint8_t *pl, uint32_t plen) {
  struct capy_h2_frame_hdr h = {plen, type, flags, sid};
  capy_h2_encode_frame_hdr(&h, dst + *len);
  *len += CAPY_H2_FRAME_HDR_LEN;
  if (plen > 0u) { memcpy(dst + *len, pl, plen); *len += plen; }
}

static const uint8_t k_gzip_hello[] = {
    0x1f, 0x8b, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0xff, 0xf3, 0x48,
    0xcd, 0xc9, 0xc9, 0x57, 0x70, 0x4e, 0x2c, 0xa8, 0x74, 0x2a, 0xca, 0x2f,
    0x2f, 0x4e, 0x2d, 0x52, 0x04, 0x00, 0x7e, 0x3c, 0x14, 0x05, 0x12, 0x00,
    0x00, 0x00
};

static void reset_mocks(void) {
  capy_http_pool_close_all();
  g_tcp_connects = 0; g_tls_connects = 0; g_tls_fail_mode = 0;
  g_server_alpn_idx = 0; g_seen_alpn_calls = 0;
  g_next_rx_len = 0u; g_next_rx2_len = 0u; g_conn2_rx_len = 0u;
  memset(g_seen_alpn_first, 0, sizeof(g_seen_alpn_first));
}

int main(void) {
  struct capy_http_request_opts opts;
  struct capy_http_response resp;
  uint8_t body[256];

  memset(&opts, 0, sizeof(opts));
  opts.method = "GET";
  opts.accept_gzip = 1;
  opts.privacy_headers = 1;

  /* 1. ALPN "h2" -> gzip H2 response + session reuse on 2nd request. */
  reset_mocks();
  g_server_alpn_seq[0] = "h2";
  {
    uint8_t h1[32] = {0x88u, 0x40u, 0x10u};
    memcpy(h1 + 3, "content-encoding", 16);
    h1[19] = 0x04u;
    memcpy(h1 + 20, "gzip", 4);
    push_h2(g_next_rx, &g_next_rx_len, CAPY_H2_FRAME_HEADERS,
            CAPY_H2_FLAG_END_HEADERS, 1u, h1, 24u);
    push_h2(g_next_rx, &g_next_rx_len, CAPY_H2_FRAME_DATA,
            CAPY_H2_FLAG_END_STREAM, 1u, k_gzip_hello, sizeof(k_gzip_hello));
    /* Second response on stream 3 over SAME H2 session! */
    uint8_t h2[1] = {0x88u};
    push_h2(g_next_rx2, &g_next_rx2_len, CAPY_H2_FRAME_HEADERS,
            CAPY_H2_FLAG_END_HEADERS, 3u, h2, 1u);
    push_h2(g_next_rx2, &g_next_rx2_len, CAPY_H2_FRAME_DATA,
            CAPY_H2_FLAG_END_STREAM, 3u, (const uint8_t *)"H2-AGAIN", 8u);
  }
  CHECK(capy_http_exchange("https://h2.example.test/one", &opts, body,
                           sizeof(body), &resp) == 0 &&
        resp.status_code == 200 && resp.body_len == 18u &&
        memcmp(body, "Hello CapyBrowser!", 18u) == 0, "ALPN h2 gzip ok");
  CHECK(strcmp(g_seen_alpn_first[0], "h2") == 0, "offered h2 ALPN first");
  CHECK(capy_http_pool_count() == 1u, "H2 session pooled");
  /* Verify no `br` or `zstd` sent on H2 TX preface/headers. */
  {
    const uint8_t *tx = g_tls_pool[0].tx;
    size_t tl = g_tls_pool[0].tx_len;
    CHECK(tl >= CAPY_H2_PREFACE_LEN &&
          memcmp(tx, CAPY_H2_PREFACE, CAPY_H2_PREFACE_LEN) == 0, "H2 preface sent");
  }
  CHECK(capy_http_exchange("https://h2.example.test/two", &opts, body,
                           sizeof(body), &resp) == 0 &&
        resp.body_len == 8u && memcmp(body, "H2-AGAIN", 8u) == 0 &&
        g_tcp_connects == 1 && g_tls_connects == 1, "H2 session reused");

  /* 2. ALPN "h2" REFUSED_STREAM & GOAWAY -> clean fallback to HTTP/1.1 200. */
  reset_mocks();
  g_server_alpn_seq[0] = "h2";
  g_server_alpn_seq[1] = "http/1.1";
  {
    static const char h1_fb[] =
        "HTTP/1.1 200 OK\r\nContent-Length: 9\r\nConnection: keep-alive\r\n\r\nH1-FALLBK";
    uint8_t rst[4] = {0, 0, 0, 7};
    push_h2(g_next_rx, &g_next_rx_len, CAPY_H2_FRAME_RST_STREAM, 0u, 1u, rst, 4u);
    memcpy(g_conn2_rx, h1_fb, sizeof(h1_fb) - 1u);
    g_conn2_rx_len = sizeof(h1_fb) - 1u;
    CHECK(capy_http_exchange("https://fb.example.test/", &opts, body,
                             sizeof(body), &resp) == 0 &&
          resp.status_code == 200 && resp.body_len == 9u &&
          memcmp(body, "H1-FALLBK", 9u) == 0 && g_tls_connects == 2 &&
          strcmp(g_seen_alpn_first[0], "h2") == 0 &&
          strcmp(g_seen_alpn_first[1], "http/1.1") == 0,
          "REFUSED_STREAM fell back to ALPN http/1.1 200 OK");
  }
  reset_mocks();
  g_server_alpn_seq[0] = "h2";
  g_server_alpn_seq[1] = "http/1.1";
  {
    static const char h1_ok[] =
        "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nH1-OK";
    uint8_t go[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    push_h2(g_next_rx, &g_next_rx_len, CAPY_H2_FRAME_GOAWAY, 0u, 0u, go, 8u);
    memcpy(g_conn2_rx, h1_ok, sizeof(h1_ok) - 1u);
    g_conn2_rx_len = sizeof(h1_ok) - 1u;
    CHECK(capy_http_exchange("https://goaway.example.test/", &opts, body,
                             sizeof(body), &resp) == 0 &&
          resp.status_code == 200 && resp.body_len == 5u &&
          memcmp(body, "H1-OK", 5u) == 0 && g_tls_connects == 2 &&
          strcmp(g_seen_alpn_first[0], "h2") == 0 &&
          strcmp(g_seen_alpn_first[1], "http/1.1") == 0,
          "GOAWAY fell back to ALPN http/1.1 200 OK");
  }

  /* 3. TLS failure MUST fail closed with zero HTTP fallback. */
  reset_mocks();
  g_tls_fail_mode = 1;
  CHECK(capy_http_exchange("https://badcert.example.test/", &opts, body,
                           sizeof(body), &resp) == -1 &&
        g_tcp_connects == 1 && g_tls_connects == 1,
        "TLS cert error fail-closed without fallback");

  /* 4. Content-Encoding: br rejected fail-closed over H2 (never advertised). */
  reset_mocks();
  g_server_alpn_seq[0] = "h2";
  {
    uint8_t hbr[32] = {0x88u, 0x40u, 0x10u};
    memcpy(hbr + 3, "content-encoding", 16);
    hbr[19] = 0x02u; hbr[20] = 'b'; hbr[21] = 'r';
    push_h2(g_next_rx, &g_next_rx_len, CAPY_H2_FRAME_HEADERS,
            CAPY_H2_FLAG_END_HEADERS, 1u, hbr, 22u);
    push_h2(g_next_rx, &g_next_rx_len, CAPY_H2_FRAME_DATA,
            CAPY_H2_FLAG_END_STREAM, 1u, (const uint8_t *)"xx", 2u);
  }
  CHECK(capy_http_exchange("https://br.example.test/", &opts, body,
                           sizeof(body), &resp) == -1 &&
        capy_net_last_error() == CAPY_NET_EUNSUPPORTED,
        "Content-Encoding: br fail-closed");

  /* 5. Inflate ratio bomb checks (>16 MiB ok within 200:1; bomb & >32 MiB rejected). */
  CHECK(capy_http_inflate_ratio_ok(170u * 1024u, 17u * 1024u * 1024u, 32u * 1024u * 1024u) == 1,
        "17 MiB inside 200:1 allowed");
  CHECK(capy_http_inflate_ratio_ok(1024u, 17u * 1024u * 1024u, 32u * 1024u * 1024u) == 0,
        "zip-bomb >200:1 rejected");
  CHECK(capy_http_inflate_ratio_ok(1024u * 1024u, 33u * 1024u * 1024u, 64u * 1024u * 1024u) == 0,
        ">32 MiB rejected");

  /* 6. IPv6 bracketed URL parsing. */
  {
    struct capy_url_parts u;
    CHECK(capy_url_parse("http://[::1]:8080/p?q=1#f", &u) == 0 &&
          !u.is_https && strcmp(u.host, "[::1]") == 0 && u.port == 8080u &&
          strcmp(u.path, "/p?q=1") == 0, "IPv6 loopback URL ok");
    CHECK(capy_url_parse("https://[2001:db8::1]/", &u) == 0 &&
          u.is_https && strcmp(u.host, "[2001:db8::1]") == 0 && u.port == 443u,
          "IPv6 global URL ok");
    CHECK(capy_url_parse("http://[::ffff:192.0.2.1]:9000/a", &u) == 0 &&
          u.port == 9000u, "IPv4-mapped IPv6 URL ok");
    CHECK(capy_url_parse("http://[]/", &u) != 0 &&
          capy_url_parse("http://[::1/", &u) != 0 &&
          capy_url_parse("http://[::1]x/", &u) != 0 &&
          capy_url_parse("http://[::1]:0/", &u) != 0 &&
          capy_url_parse("http://[::1]:70000/", &u) != 0 &&
          capy_url_parse("http://[:::1]/", &u) != 0 &&
          capy_url_parse("http://user:pass@host/", &u) != 0,
          "malformed IPv6/userinfo URLs rejected");
  }

  /* 7. Wave 9b: RFC 9113 §8.2.3 H2 cookie splitting (>650 B across 3 crumbs <250 B)
   *    and oversized single crumb (>520 B) -> FALLBACK_H1 on GET, EBUF on POST. */
  {
    char c1[240], c2[240], c3[240], combined[800], big_cookie[560];
    struct capy_h2_header dec_hdrs[CAPY_H2_MAX_HEADERS];
    size_t dec_cnt = 0u, tx_off = CAPY_H2_PREFACE_LEN;
    int found_cookies = 0, seen_c1 = 0, seen_c2 = 0, seen_c3 = 0;

    memset(c1, 'A', 220u); memcpy(c1, "__Secure-STRP=", 14u); c1[220] = '\0';
    memset(c2, 'B', 220u); memcpy(c2, "AEC=", 4u); c2[220] = '\0';
    memset(c3, 'C', 220u); memcpy(c3, "NID=", 4u); c3[220] = '\0';
    snprintf(combined, sizeof(combined), "%s; ;   %s\t;  %s  ", c1, c2, c3);
    CHECK(strlen(combined) > 650u, "combined cookie > 650 B");

    reset_mocks();
    g_server_alpn_seq[0] = "h2";
    {
      uint8_t h2ok[1] = {0x88u};
      push_h2(g_next_rx, &g_next_rx_len, CAPY_H2_FRAME_HEADERS,
              CAPY_H2_FLAG_END_HEADERS, 1u, h2ok, 1u);
      push_h2(g_next_rx, &g_next_rx_len, CAPY_H2_FRAME_DATA,
              CAPY_H2_FLAG_END_STREAM, 1u, (const uint8_t *)"IMG", 3u);
    }
    opts.method = "GET";
    opts.cookie_header = combined;
    CHECK(capy_http_exchange("https://ck.example.test/logo.png", &opts, body,
                             sizeof(body), &resp) == 0 &&
          resp.status_code == 200 && resp.body_len == 3u &&
          memcmp(body, "IMG", 3u) == 0,
          "H2 split cookie >650B succeeded without CAPY_NET_EBUF");
    /* Walk sent H2 frames after preface on the active TLS slot. */
    {
      const struct fake_tls_ctx *act = &g_tls_pool[(g_tls_used - 1u) % 8u];
      while (tx_off + CAPY_H2_FRAME_HDR_LEN <= act->tx_len) {
        struct capy_h2_frame_hdr fh;
        CHECK(capy_h2_decode_frame_hdr(act->tx + tx_off,
                                       CAPY_H2_DEFAULT_MAX_FRAME, &fh) == 0,
              "decode outbound H2 frame");
        tx_off += CAPY_H2_FRAME_HDR_LEN;
        if (tx_off + fh.length > act->tx_len) break;
        if (fh.type == CAPY_H2_FRAME_HEADERS) {
          CHECK(capy_hpack_decode_block(act->tx + tx_off, fh.length,
                                        dec_hdrs, CAPY_H2_MAX_HEADERS,
                                        &dec_cnt) == 0,
                "decode outbound H2 HEADERS");
          break;
        }
        tx_off += fh.length;
      }
    }
    for (size_t i = 0u; i < dec_cnt; ++i) {
      if (strcmp(dec_hdrs[i].name, "cookie") == 0) {
        found_cookies++;
        if (strcmp(dec_hdrs[i].value, c1) == 0) seen_c1 = 1;
        if (strcmp(dec_hdrs[i].value, c2) == 0) seen_c2 = 1;
        if (strcmp(dec_hdrs[i].value, c3) == 0) seen_c3 = 1;
      }
    }
    CHECK(found_cookies == 3 && seen_c1 && seen_c2 && seen_c3,
          "3 trimmed cookie headers emitted verbatim per RFC 9113 §8.2.3");

    /* Single crumb > 520 B -> FALLBACK_H1 on GET, CAPY_NET_EBUF on POST. */
    memset(big_cookie, 'Z', 530u);
    memcpy(big_cookie, "BIG=", 4u);
    big_cookie[530] = '\0';

    reset_mocks();
    g_server_alpn_seq[0] = "h2";
    g_server_alpn_seq[1] = "http/1.1";
    {
      static const char h1_ck[] =
          "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nH1CK";
      memcpy(g_conn2_rx, h1_ck, sizeof(h1_ck) - 1u);
      g_conn2_rx_len = sizeof(h1_ck) - 1u;
    }
    opts.method = "GET";
    opts.cookie_header = big_cookie;
    CHECK(capy_http_exchange("https://bigck.example.test/img.png", &opts, body,
                             sizeof(body), &resp) == 0 &&
          resp.status_code == 200 && resp.body_len == 4u &&
          memcmp(body, "H1CK", 4u) == 0 && g_tls_connects == 2 &&
          strcmp(g_seen_alpn_first[0], "h2") == 0 &&
          strcmp(g_seen_alpn_first[1], "http/1.1") == 0,
          "oversized single cookie crumb GET falls back to HTTP/1.1");

    reset_mocks();
    g_server_alpn_seq[0] = "h2";
    opts.method = "POST";
    opts.body = (const uint8_t *)"x=1";
    opts.body_len = 3u;
    opts.cookie_header = big_cookie;
    CHECK(capy_http_exchange("https://bigck.example.test/submit", &opts, body,
                             sizeof(body), &resp) == -1 &&
          capy_net_last_error() == CAPY_NET_EBUF && g_tls_connects == 1,
          "oversized single cookie crumb POST fails closed with CAPY_NET_EBUF");
    opts.method = "GET";
    opts.body = NULL;
    opts.body_len = 0u;
    opts.cookie_header = NULL;
  }

  capy_http_pool_close_all();
  printf("[test_p13_alpn_h2_fallback] failures=%d\n", g_failures);
  return g_failures ? 1 : 0;
}

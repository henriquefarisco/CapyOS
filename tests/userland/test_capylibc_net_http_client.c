/*
 * tests/userland/test_capylibc_net_http_client.c — Host tests for the browser
 * HTTP/1.1 client (gzip/deflate decompression via third_party/tinf, POST body,
 * privacy headers DNT/Sec-GPC, Content-Disposition preservation, and streaming
 * download callback).
 */
#include <stdio.h>
#include <string.h>

#include "capylibc-net/capy_net.h"

/* Minimal recording transport fakes for standalone execution. */
static const uint8_t *g_rx_buf;
static size_t g_rx_len;
static size_t g_rx_pos;
static char g_tx_buf[8192];
static size_t g_tx_len;
static capy_net_err_t g_last_err;

void capy_net_internal_set_error(capy_net_err_t err) { g_last_err = err; }
void capy_net_internal_reset_error(void) { g_last_err = CAPY_NET_OK; }
capy_net_err_t capy_net_last_error(void) { return g_last_err; }
int capy_net_internal_https_fail_closed(const struct capy_url_parts *url) {
  (void)url;
  return -1;
}
capy_net_err_t capy_net_internal_tls_error_to_net(capy_tls_err_t err) {
  (void)err;
  return CAPY_NET_EUNSUPPORTED;
}
int capy_tcp_connect_host(const char *host, uint16_t port) {
  (void)host; (void)port;
  return 7;
}
long capy_send_all(int fd, const void *buf, size_t len) {
  (void)fd;
  if (g_tx_len + len < sizeof(g_tx_buf)) {
    memcpy(g_tx_buf + g_tx_len, buf, len);
    g_tx_len += len;
    g_tx_buf[g_tx_len] = '\0';
  }
  return (long)len;
}
long capy_recv_all(int fd, void *buf, size_t cap) {
  size_t avail;
  (void)fd;
  if (g_rx_pos >= g_rx_len) return 0;
  avail = g_rx_len - g_rx_pos;
  if (avail > cap) avail = cap;
  memcpy(buf, g_rx_buf + g_rx_pos, avail);
  g_rx_pos += avail;
  return (long)avail;
}
int capy_close(int fd) { (void)fd; return 0; }
struct capy_tls_context *capy_tls_connect_tcp(
    int fd, const char *sni, const struct capy_tls_config *cfg) {
  (void)fd; (void)sni; (void)cfg;
  return NULL;
}
int capy_tls_send(struct capy_tls_context *c, const void *b, size_t l) {
  (void)c; (void)b; (void)l; return -1;
}
int capy_tls_recv(struct capy_tls_context *c, void *b, size_t l) {
  (void)c; (void)b; (void)l; return -1;
}
int capy_tls_close(struct capy_tls_context *c) { (void)c; return 0; }
void capy_tls_free(struct capy_tls_context *c) { (void)c; }
capy_tls_err_t capy_tls_last_error(void) { return CAPY_TLS_OK; }

static int g_runs = 0;
static int g_failures = 0;

#define CHECK(cond, msg)                                                       \
  do {                                                                         \
    g_runs++;                                                                  \
    if (!(cond)) {                                                             \
      g_failures++;                                                            \
      printf("[FAIL] http-client: %s (line %d)\n", msg, __LINE__);             \
    }                                                                          \
  } while (0)

static void reset_wire(const uint8_t *rx, size_t len) {
  g_rx_buf = rx;
  g_rx_len = len;
  g_rx_pos = 0u;
  g_tx_len = 0u;
  g_tx_buf[0] = '\0';
}

/* Valid gzip of "Hello CapyBrowser!" (18 bytes) generated with RFC 1952. */
static const uint8_t k_gzip_hello[] = {
    0x1f, 0x8b, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0xff, 0xf3, 0x48,
    0xcd, 0xc9, 0xc9, 0x57, 0x70, 0x4e, 0x2c, 0xa8, 0x74, 0x2a, 0xca, 0x2f,
    0x2f, 0x4e, 0x2d, 0x52, 0x04, 0x00, 0x7e, 0x3c, 0x14, 0x05, 0x12, 0x00,
    0x00, 0x00
};

static void test_gzip_and_privacy_headers(void) {
  static uint8_t wire[512];
  static const char hdr[] =
      "HTTP/1.1 200 OK\r\n"
      "Content-Type: text/html\r\n"
      "Content-Encoding: gzip\r\n"
      "Content-Length: 38\r\n\r\n";
  size_t hlen = strlen(hdr);
  uint8_t body[128];
  struct capy_http_request_opts opts;
  struct capy_http_response resp;
  int rc;

  memcpy(wire, hdr, hlen);
  memcpy(wire + hlen, k_gzip_hello, sizeof(k_gzip_hello));
  reset_wire(wire, hlen + sizeof(k_gzip_hello));

  memset(&opts, 0, sizeof(opts));
  opts.method = "GET";
  opts.accept_gzip = 1;
  opts.privacy_headers = 1;

  rc = capy_http_exchange("http://example.com/", &opts, body, sizeof(body),
                          &resp);
  CHECK(rc == 0 && resp.status_code == 200 && resp.body_len == 18u &&
            memcmp(body, "Hello CapyBrowser!", 18u) == 0,
        "gzip response decompressed cleanly via tinf");
  CHECK(strstr(g_tx_buf, "Accept-Encoding: gzip, deflate\r\n") != NULL &&
            strstr(g_tx_buf, "DNT: 1\r\n") != NULL &&
            strstr(g_tx_buf, "Sec-GPC: 1\r\n") != NULL,
        "sends gzip + DNT + Sec-GPC headers");
}

static void test_post_json(void) {
  static const char wire[] =
      "HTTP/1.1 200 OK\r\n"
      "Content-Type: application/json\r\n"
      "Content-Length: 11\r\n\r\n"
      "{\"ok\":true}";
  static const char req_body[] = "{\"videoId\":\"abc12345678\"}";
  uint8_t body[64];
  struct capy_http_request_opts opts;
  struct capy_http_response resp;
  int rc;

  reset_wire((const uint8_t *)wire, strlen(wire));
  memset(&opts, 0, sizeof(opts));
  opts.method = "POST";
  opts.content_type = "application/json";
  opts.body = (const uint8_t *)req_body;
  opts.body_len = strlen(req_body);
  opts.accept_gzip = 1;
  opts.privacy_headers = 1;

  rc = capy_http_exchange("http://example.com/api", &opts, body, sizeof(body),
                          &resp);
  CHECK(rc == 0 && resp.body_len == 11u &&
            memcmp(body, "{\"ok\":true}", 11u) == 0,
        "POST exchange receives response body");
  CHECK(strstr(g_tx_buf, "POST /api HTTP/1.1\r\n") != NULL &&
            strstr(g_tx_buf, "Content-Type: application/json\r\n") != NULL &&
            strstr(g_tx_buf, req_body) != NULL,
        "POST wire format includes method, Content-Type, and JSON body");
}

struct stream_sink {
  uint8_t data[256];
  size_t len;
  int calls;
};

static int sink_cb(const uint8_t *chunk, size_t len, size_t total,
                   size_t content_length, void *vctx) {
  struct stream_sink *s = (struct stream_sink *)vctx;
  (void)total; (void)content_length;
  s->calls++;
  if (s->len + len <= sizeof(s->data)) {
    memcpy(s->data + s->len, chunk, len);
    s->len += len;
  }
  return 0;
}

static void test_streaming_download_chunked(void) {
  static const char wire[] =
      "HTTP/1.1 200 OK\r\n"
      "Content-Disposition: attachment; filename=\"demo.zip\"\r\n"
      "Transfer-Encoding: chunked\r\n\r\n"
      "5\r\nHello\r\n"
      "7\r\n Stream\r\n"
      "0\r\n\r\n";
  struct stream_sink sink;
  struct capy_http_response resp;
  int rc;

  memset(&sink, 0, sizeof(sink));
  reset_wire((const uint8_t *)wire, strlen(wire));
  rc = capy_http_download_stream("http://example.com/dl", NULL, sink_cb, &sink,
                                 &resp);
  CHECK(rc == 0 && resp.status_code == 200 && sink.len == 12u &&
            memcmp(sink.data, "Hello Stream", 12u) == 0 &&
            strstr(resp.content_disposition, "demo.zip") != NULL,
        "chunked streaming download delivers all bytes + Content-Disposition");
}

static void test_cookie_header_and_overflow_preserve(void) {
  static const char wire[] =
      "HTTP/1.1 200 OK\r\n"
      "X-Pad-01: a\r\nX-Pad-02: a\r\nX-Pad-03: a\r\nX-Pad-04: a\r\n"
      "X-Pad-05: a\r\nX-Pad-06: a\r\nX-Pad-07: a\r\nX-Pad-08: a\r\n"
      "X-Pad-09: a\r\nX-Pad-10: a\r\nX-Pad-11: a\r\nX-Pad-12: a\r\n"
      "X-Pad-13: a\r\nX-Pad-14: a\r\nX-Pad-15: a\r\nX-Pad-16: a\r\n"
      "Set-Cookie: sid=xyz; HttpOnly; SameSite=Lax\r\n"
      "Content-Length: 2\r\n\r\nOK";
  static char big_cookie[1200];
  uint8_t body[16];
  struct capy_http_request_opts opts;
  struct capy_http_response resp;
  size_t i;
  int rc;

  memcpy(big_cookie, "k=", 2u);
  for (i = 2u; i < 1100u; ++i) big_cookie[i] = 'v';
  big_cookie[1100u] = '\0';

  reset_wire((const uint8_t *)wire, strlen(wire));
  memset(&opts, 0, sizeof(opts));
  opts.method = "GET";
  opts.cookie_header = big_cookie;

  rc = capy_http_exchange("http://example.com/dash", &opts, body, sizeof(body),
                          &resp);
  CHECK(rc == 0 && resp.status_code == 200 &&
            strstr(g_tx_buf, "Cookie: k=vvvv") != NULL &&
            strlen(strstr(g_tx_buf, "Cookie: k=")) > 1100u,
        "cookie_header bypasses CAPY_HTTP_MAX_HEADER_VALUE");
  CHECK(capy_http_response_find_header(&resp, "Set-Cookie") != NULL,
        "Set-Cookie preserved past 16-header cap");
}

int main(void) {
  test_gzip_and_privacy_headers();
  test_post_json();
  test_streaming_download_chunked();
  test_cookie_header_and_overflow_preserve();
  printf("[test_capylibc_net_http_client] runs=%d failures=%d\n",
         g_runs, g_failures);
  return g_failures == 0 ? 0 : 1;
}

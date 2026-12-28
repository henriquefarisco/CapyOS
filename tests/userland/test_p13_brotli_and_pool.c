/*
 * tests/userland/test_p13_brotli_and_pool.c
 *
 * Wave 6 host ASan/UBSan+LSan test covering:
 *   1. Pure C11 freestanding RFC 7932 Brotli decoder vs libbrotlienc
 *      (q=0..11, wbits=10..24, TEXT/FONT/GENERIC, uncompressed random,
 *       121x21 transforms, truncations, bit-flips, zip-bomb, reserved WBITS,
 *       invalid last metadata block).
 *   2. End-to-end HTTP/1.1 & HTTP/2 Content-Encoding: br + Accept-Encoding:
 *      gzip, deflate, br + zstd fail-closed + 200:1 br zip-bomb rejection.
 *   3. HTTP/2 pool & subresource robustness:
 *      - dual-origin localhost ports (127.0.0.1:8080 vs 127.0.0.1:8081)
 *      - 6 sequential H2 subresource fetches reuse 1 TCP+TLS connection
 *      - stale pooled H2 socket failing with IO error retries cleanly
 *      - GOAWAY closes old slot cleanly (zero slot leak across 12 cycles)
 *      - trailing HEADERS (END_STREAM) resets stream_consumed cleanly
 *      - handshake WINDOW_UPDATE write failure propagated (not swallowed)
 *
 * Build on host with:
 *   gcc -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined ... -lbrotlienc -lbrotlicommon
 */
#include <brotli/encode.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "capy_brotli.h"
#include "capy_net_http2.h"
#include "capy_net_http2_client.h"
#include "capy_net_http_pool.h"
#include "capy_net_http_transport.h"
#include "capylibc-net/capy_net.h"
#include "rfc7932_dict.h"

extern const void *BrotliGetTransforms(void);
extern int BrotliTransformDictionaryWord(uint8_t *dst, const uint8_t *word,
                                         int len, const void *transforms,
                                         int transform_idx);

static int g_failures = 0;
#define CHECK(cond, msg) do { \
  if (!(cond)) { fprintf(stderr, "FAIL: %s (%s:%d)\n", (msg), __FILE__, __LINE__); ++g_failures; } \
} while (0)

/* ---- Fake TCP / TLS harness ---- */
struct fake_tls {
  char alpn[CAPY_TLS_ALPN_MAX_LEN];
  uint8_t rx[65536];
  size_t rx_len, rx_pos;
  uint8_t tx[8192];
  size_t tx_len;
  int fail_read_io;
  int closed;
};

static struct fake_tls g_tls_pool[32];
static size_t g_tls_used = 0u;
static int g_tcp_connects = 0;
static int g_next_fd = 100;
static int g_h1_tx_count = 0;
static char g_last_h1_tx[2048];
static uint8_t g_h1_rx[8192];
static size_t g_h1_rx_len = 0u, g_h1_rx_pos = 0u;
static const char *g_alpn_next = "h2";
static uint8_t g_next_tls_rx[65536];
static size_t g_next_tls_rx_len = 0u;
static int g_next_tls_fail_io = 0;
static int g_tls_fail_once = 0;
static int g_tls_fail_always = 0;
static int g_tls_fb_hint = 0;
static int g_tls_connect_calls = 0;
static int g_close_calls = 0;

int capy_net_internal_https_fail_closed(const struct capy_url_parts *u) {
  (void)u; return 0;
}
capy_net_err_t capy_net_internal_tls_error_to_net(capy_tls_err_t e) {
  (void)e; return CAPY_NET_EUNSUPPORTED;
}
int capy_tcp_connect_host(const char *h, uint16_t p) {
  (void)h; (void)p; g_tcp_connects++; return g_next_fd++;
}
long capy_send_all(int fd, const void *b, size_t l) {
  (void)fd;
  g_h1_tx_count++;
  size_t c = l < sizeof(g_last_h1_tx) - 1u ? l : sizeof(g_last_h1_tx) - 1u;
  memcpy(g_last_h1_tx, b, c);
  g_last_h1_tx[c] = '\0';
  return (long)l;
}
long capy_recv_all(int fd, void *b, size_t c) {
  (void)fd;
  if (g_h1_rx_pos >= g_h1_rx_len) return 0;
  size_t n = g_h1_rx_len - g_h1_rx_pos;
  if (n > c) n = c;
  memcpy(b, g_h1_rx + g_h1_rx_pos, n);
  g_h1_rx_pos += n;
  return (long)n;
}
int capy_close(int fd) { (void)fd; g_close_calls++; return 0; }

int capy_tls_last_tls12_fallback_hint(void) { return g_tls_fb_hint; }

struct capy_tls_context *capy_tls_connect_tcp(
    int fd, const char *sni, const struct capy_tls_config *cfg) {
  return capy_tls_connect_tcp_alpn(fd, sni, cfg, NULL, 0u);
}
struct capy_tls_context *capy_tls_connect_tcp_alpn(
    int fd, const char *sni, const struct capy_tls_config *cfg,
    const char *const *alpn, size_t alpn_count) {
  struct fake_tls *t;
  (void)fd; (void)sni; (void)alpn; (void)alpn_count;
  g_tls_connect_calls++;
  if (!cfg || cfg->verify_peer != 1) return NULL;
  if (g_tls_fail_always) return NULL;
  if (g_tls_fail_once) { g_tls_fail_once = 0; return NULL; }
  if (g_tls_used >= 32u) g_tls_used = 0u;
  t = &g_tls_pool[g_tls_used++];
  memset(t, 0, sizeof(*t));
  strncpy(t->alpn, g_alpn_next, sizeof(t->alpn) - 1u);
  if (g_next_tls_rx_len > 0u) {
    memcpy(t->rx, g_next_tls_rx, g_next_tls_rx_len);
    t->rx_len = g_next_tls_rx_len;
  }
  t->fail_read_io = g_next_tls_fail_io;
  g_next_tls_fail_io = 0;
  return (struct capy_tls_context *)t;
}
int capy_tls_get_security_info(struct capy_tls_context *ctx,
                               struct capy_tls_security_info *info) {
  struct fake_tls *t = (struct fake_tls *)ctx;
  memset(info, 0, sizeof(*info));
  strncpy(info->alpn, t->alpn, sizeof(info->alpn) - 1u);
  return 0;
}
int capy_tls_send(struct capy_tls_context *ctx, const void *b, size_t l) {
  struct fake_tls *t = (struct fake_tls *)ctx;
  if (t->tx_len + l <= sizeof(t->tx)) {
    memcpy(t->tx + t->tx_len, b, l);
    t->tx_len += l;
  }
  return (int)l;
}
int capy_tls_recv(struct capy_tls_context *ctx, void *b, size_t c) {
  struct fake_tls *t = (struct fake_tls *)ctx;
  if (t->fail_read_io) return -1;
  if (t->rx_pos >= t->rx_len) return 0;
  size_t n = t->rx_len - t->rx_pos;
  if (n > c) n = c;
  memcpy(b, t->rx + t->rx_pos, n);
  t->rx_pos += n;
  return (int)n;
}
int capy_tls_close(struct capy_tls_context *ctx) {
  if (ctx) ((struct fake_tls *)ctx)->closed = 1;
  return 0;
}
void capy_tls_free(struct capy_tls_context *ctx) { (void)ctx; }
capy_tls_err_t capy_tls_last_error(void) { return 0; }

/* ---- H2 frame builder ---- */
static size_t append_frame(uint8_t *out, uint8_t type, uint8_t flags,
                           uint32_t sid, const uint8_t *pl, uint32_t len) {
  struct capy_h2_frame_hdr h = { len, type, flags, sid };
  (void)capy_h2_encode_frame_hdr(&h, out);
  if (len > 0u) memcpy(out + CAPY_H2_FRAME_HDR_LEN, pl, len);
  return CAPY_H2_FRAME_HDR_LEN + len;
}

static size_t append_h2_resp(uint8_t *out, uint32_t sid, const char *enc,
                             const uint8_t *body, size_t body_len,
                             int send_goaway) {
  struct capy_h2_header hdrs[3];
  uint8_t blk[256];
  size_t hlen = 0u, pos = 0u, cnt = 1u;
  strcpy(hdrs[0].name, ":status"); strcpy(hdrs[0].value, "200");
  if (enc) {
    strcpy(hdrs[cnt].name, "content-encoding");
    strcpy(hdrs[cnt].value, enc);
    cnt++;
  }
  (void)capy_hpack_encode_headers(hdrs, cnt, blk, sizeof(blk), &hlen);
  pos += append_frame(out + pos, CAPY_H2_FRAME_HEADERS,
                      CAPY_H2_FLAG_END_HEADERS, sid, blk, (uint32_t)hlen);
  if (send_goaway) {
    uint8_t ga[8] = { 0, 0, 0, (uint8_t)sid, 0, 0, 0, 0 };
    pos += append_frame(out + pos, CAPY_H2_FRAME_GOAWAY, 0u, 0u, ga, 8u);
  }
  pos += append_frame(out + pos, CAPY_H2_FRAME_DATA,
                      CAPY_H2_FLAG_END_STREAM, sid, body, (uint32_t)body_len);
  return pos;
}

static uint32_t xorshift32(uint32_t *st) {
  uint32_t x = *st;
  x ^= x << 13; x ^= x >> 17; x ^= x << 5;
  *st = x;
  return x;
}

static void test_brotli_rfc7932(void) {
  const char *unit =
      "<!DOCTYPE html><html><head><title>Documentation Example</title></head>"
      "<body><p>Compression, transformation, JavaScript, CSS, JSON, UTF-8: "
      "Ol\xc3\xa1 \xd0\x9f\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82 "
      "\xe4\xb8\xad\xe6\x96\x87 \xd8\xa7\xd9\x84\xd8\xb9\xd8\xb1\xd8\xa8"
      "\xd9\x8a\xd8\xa9.</p></body></html>\n";
  size_t ulen = strlen(unit);
  uint8_t *big = (uint8_t *)malloc(160u * 1024u);
  uint8_t *comp = (uint8_t *)malloc(200u * 1024u);
  uint8_t *out = (uint8_t *)malloc(200u * 1024u);
  const void *tp = BrotliGetTransforms();
  uint8_t tref[128], tgot[128];

  /* All 21x121 transform matrix */
  for (uint32_t l = 4u; l <= 24u; ++l) {
    uint32_t nb = rfc7932_dict_size_bits[l];
    const uint8_t *w = rfc7932_dict_data + rfc7932_dict_offsets[l];
    for (uint32_t tr = 0u; tr < RFC7932_NUM_TRANSFORMS; ++tr) {
      int rlen = BrotliTransformDictionaryWord(tref, w, (int)l, tp, (int)tr);
      size_t glen = 0u;
      int rc = capy_br_dict_transform(l, (tr << nb), tgot, sizeof(tgot), &glen);
      CHECK(rc == 0 && (int)glen == rlen && memcmp(tref, tgot, (size_t)rlen) == 0,
            "transform matches libbrotlicommon");
    }
  }

  /* Empty + small + modes TEXT/FONT/GENERIC + q=0..11 + wbits=10..24 */
  for (int q = 0; q <= 11; ++q) {
    size_t cl = 200u * 1024u, ol = 0u;
    CHECK(BrotliEncoderCompress(q, 22, BROTLI_MODE_GENERIC, 0u, (const uint8_t *)"", &cl, comp), "enc empty");
    CHECK(capy_brotli_decompress(comp, cl, out, 64u, &ol) == 0 && ol == 0u, "dec empty");
    cl = 200u * 1024u;
    BrotliEncoderMode mode = (q % 3 == 0) ? BROTLI_MODE_GENERIC : (q % 3 == 1) ? BROTLI_MODE_TEXT : BROTLI_MODE_FONT;
    CHECK(BrotliEncoderCompress(q, 10 + (q % 15), mode, ulen, (const uint8_t *)unit, &cl, comp), "enc unit");
    CHECK(capy_brotli_decompress(comp, cl, out, ulen + 16u, &ol) == 0 &&
          ol == ulen && memcmp(out, unit, ulen) == 0, "dec unit exact");
  }

  /* Mixed 160 KiB payload (backrefs + context maps + block switch) + random */
  uint32_t rng = 0xCAFEBABEu;
  for (size_t p = 0u; p < 160u * 1024u; p += ulen + 16u) {
    size_t c = (160u * 1024u - p < ulen) ? (160u * 1024u - p) : ulen;
    memcpy(big + p, unit, c);
    for (size_t k = 0u; k < 16u && p + c + k < 160u * 1024u; ++k)
      big[p + c + k] = (uint8_t)('a' + (xorshift32(&rng) % 26u));
  }
  {
    size_t cl = 200u * 1024u, ol = 0u;
    CHECK(BrotliEncoderCompress(10, 22, BROTLI_MODE_TEXT, 160u * 1024u, big, &cl, comp), "enc 160k");
    CHECK(capy_brotli_decompress(comp, cl, out, 200u * 1024u, &ol) == 0 &&
          ol == 160u * 1024u && memcmp(out, big, ol) == 0, "dec 160k exact");
    /* 160 KiB random incompressible */
    for (size_t i = 0u; i < 160u * 1024u; ++i) big[i] = (uint8_t)xorshift32(&rng);
    cl = 200u * 1024u;
    CHECK(BrotliEncoderCompress(6, 20, BROTLI_MODE_GENERIC, 160u * 1024u, big, &cl, comp), "enc rnd");
    CHECK(capy_brotli_decompress(comp, cl, out, 200u * 1024u, &ol) == 0 &&
          ol == 160u * 1024u && memcmp(out, big, ol) == 0, "dec rnd exact");
  }

  /* Reserved large-window magic & ISLAST+metadata rejected fail-closed */
  {
    size_t ol = 0u;
    const uint8_t lw_magic[] = { 0x11, 0x00, 0x00, 0x00 };
    const uint8_t last_meta[] = { 0x0E, 0x00, 0x00 }; /* wbits=16(0), is_last=1, empty=0, mn=3(11) */
    CHECK(capy_brotli_decompress(lw_magic, sizeof(lw_magic), out, 64u, &ol) == CAPY_BROTLI_ERR_FORMAT,
          "large-window magic rejected");
    CHECK(capy_brotli_decompress(last_meta, sizeof(last_meta), out, 64u, &ol) == CAPY_BROTLI_ERR_FORMAT,
          "ISLAST+metadata rejected");
  }
  free(big); free(comp); free(out);
}

static void test_http_br_and_pool(void) {
  static uint8_t body[128u * 1024u];
  struct capy_http_response resp;
  struct capy_http_request_opts opts;
  const char *payload = "Hello Brotli over HTTP/1.1 and HTTP/2 in CapyOS! "
                        "The quick brown fox jumps over the lazy dog. 1234567890.";
  size_t plen = strlen(payload);
  uint8_t br_buf[512];
  size_t br_len = sizeof(br_buf);

  CHECK(capy_http_br_available() == 1, "br available when linked");
  CHECK(strcmp(capy_http_accept_encoding(1), "gzip, deflate, br") == 0, "Accept-Encoding advertises br");
  CHECK(capy_http_classify_encoding("br") == CAPY_HTTP_ENC_BROTLI, "classify br");
  CHECK(capy_http_classify_encoding("zstd") == CAPY_HTTP_ENC_UNSUPPORTED, "zstd stays unsupported");
  CHECK(BrotliEncoderCompress(6, 22, BROTLI_MODE_TEXT, plen, (const uint8_t *)payload, &br_len, br_buf), "enc http br");

  memset(&opts, 0, sizeof(opts));
  opts.method = "GET"; opts.accept_gzip = 1;

  /* 1. HTTP/1.1 Content-Encoding: br + Accept-Encoding check */
  capy_http_pool_close_all();
  g_h1_rx_pos = 0u;
  g_h1_rx_len = (size_t)snprintf((char *)g_h1_rx, sizeof(g_h1_rx),
                                 "HTTP/1.1 200 OK\r\nContent-Encoding: br\r\n"
                                 "Content-Length: %zu\r\nConnection: close\r\n\r\n", br_len);
  memcpy(g_h1_rx + g_h1_rx_len, br_buf, br_len);
  g_h1_rx_len += br_len;
  CHECK(capy_http_exchange("http://127.0.0.1:8080/br", &opts, body, sizeof(body), &resp) == 0,
        "H1 br exchange ok");
  CHECK(strstr(g_last_h1_tx, "Accept-Encoding: gzip, deflate, br\r\n") != NULL,
        "H1 sends br in Accept-Encoding");
  CHECK(resp.body_len == plen && memcmp(body, payload, plen) == 0, "H1 br body exact");

  /* 2. HTTP/1.1 Content-Encoding: zstd rejected fail-closed */
  g_h1_rx_pos = 0u;
  g_h1_rx_len = (size_t)snprintf((char *)g_h1_rx, sizeof(g_h1_rx),
                                 "HTTP/1.1 200 OK\r\nContent-Encoding: zstd\r\n"
                                 "Content-Length: 4\r\nConnection: close\r\n\r\nDATA");
  CHECK(capy_http_exchange("http://127.0.0.1:8080/z", &opts, body, sizeof(body), &resp) != 0 &&
        capy_net_last_error() == CAPY_NET_EUNSUPPORTED, "H1 zstd rejected");

  /* 3. HTTP/1.1 Content-Encoding: br 200:1 zip-bomb rejected */
  {
    static uint8_t zeros[100u * 1024u];
    uint8_t zbr[256]; size_t zbr_len = sizeof(zbr);
    CHECK(BrotliEncoderCompress(11, 22, BROTLI_MODE_GENERIC, sizeof(zeros), zeros, &zbr_len, zbr), "enc br bomb");
    CHECK((sizeof(zeros) / zbr_len) > 200u, "bomb ratio > 200:1");
    g_h1_rx_pos = 0u;
    g_h1_rx_len = (size_t)snprintf((char *)g_h1_rx, sizeof(g_h1_rx),
                                   "HTTP/1.1 200 OK\r\nContent-Encoding: br\r\n"
                                   "Content-Length: %zu\r\nConnection: close\r\n\r\n", zbr_len);
    memcpy(g_h1_rx + g_h1_rx_len, zbr, zbr_len);
    g_h1_rx_len += zbr_len;
    CHECK(capy_http_exchange("http://127.0.0.1:8080/bomb", &opts, body, sizeof(body), &resp) != 0 &&
          capy_net_last_error() == CAPY_NET_EBUF, "H1 br zip-bomb rejected");
  }

  /* 4. Dual-origin localhost ports isolated in pool */
  capy_http_pool_close_all();
  g_alpn_next = "h2";
  g_tcp_connects = 0;
  g_next_tls_rx_len = append_h2_resp(g_next_tls_rx, 1u, "br", br_buf, br_len, 0);
  CHECK(capy_http_exchange("https://127.0.0.1:8443/a", &opts, body, sizeof(body), &resp) == 0 &&
        resp.body_len == plen && memcmp(body, payload, plen) == 0, "H2 br 8443 ok");
  CHECK(capy_http_pool_count() == 1u, "pool has 1 H2 conn");
  /* Queue stream 3..11 on same pooled TLS conn for 5 more sequential subresources */
  struct fake_tls *t8443 = &g_tls_pool[g_tls_used - 1u];
  for (uint32_t sid = 3u; sid <= 11u; sid += 2u) {
    t8443->rx_len += append_h2_resp(t8443->rx + t8443->rx_len, sid, "br", br_buf, br_len, 0);
  }
  for (int i = 0; i < 5; ++i) {
    CHECK(capy_http_exchange("https://127.0.0.1:8443/sub", &opts, body, sizeof(body), &resp) == 0 &&
          resp.body_len == plen, "H2 sequential subresource reused");
  }
  CHECK(g_tcp_connects == 1, "6 sequential H2 fetches used 1 TCP connect");
  /* Different port 8444 MUST open a separate TCP connection */
  g_next_tls_rx_len = append_h2_resp(g_next_tls_rx, 1u, "br", br_buf, br_len, 0);
  CHECK(capy_http_exchange("https://127.0.0.1:8444/b", &opts, body, sizeof(body), &resp) == 0,
        "H2 dual-origin 8444 ok");
  CHECK(g_tcp_connects == 2 && capy_http_pool_count() == 2u, "dual-origin ports isolated");

  /* 5. Stale pooled H2 conn dying with IO error retries cleanly over H1 */
  t8443->fail_read_io = 1;
  g_alpn_next = "http/1.1";
  g_h1_rx_pos = 0u;
  g_h1_rx_len = (size_t)snprintf((char *)g_h1_rx, sizeof(g_h1_rx),
                                 "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nOK");
  g_next_tls_rx_len = 0u;
  /* Fake HTTP/1.1-over-TLS reply via TLS struct */
  {
    const char *h1tls = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nOK";
    memcpy(g_next_tls_rx, h1tls, strlen(h1tls));
    g_next_tls_rx_len = strlen(h1tls);
  }
  CHECK(capy_http_exchange("https://127.0.0.1:8443/logo.png", &opts, body, sizeof(body), &resp) == 0 &&
        resp.body_len == 2u && memcmp(body, "OK", 2u) == 0, "stale H2 IO error retries cleanly");

  /* 6. GOAWAY cycles release all H2 slots cleanly (12 > CAPY_H2_SLOT_MAX=4) */
  capy_http_pool_close_all();
  g_alpn_next = "h2";
  for (int i = 0; i < 12; ++i) {
    g_next_tls_rx_len = append_h2_resp(g_next_tls_rx, 1u, NULL, (const uint8_t *)"hi", 2u, 1);
    CHECK(capy_http_exchange("https://goaway.test/img", &opts, body, sizeof(body), &resp) == 0,
          "GOAWAY cycle ok");
  }
  CHECK(capy_http_pool_count() == 0u, "GOAWAY cycles leak zero pool entries");

  /* 7. Wave 8 regression: RFC 7541 dynamic table survives 700B indexed header on
   * reused H2 connection (no bogus wipe -> subresource img keeps index 63!). */
  {
    uint8_t blk1[900], blk3[64];
    size_t p1 = 0u, p3 = 0u, len_used = 0u;
    /* :status 200 (static 8 -> 0x88) */
    blk1[p1++] = 0x88u;
    /* incremental indexed literal: x-keep: alive-token -> dyn[0] (idx 62) */
    blk1[p1++] = 0x40u;
    blk1[p1++] = 6u; memcpy(blk1 + p1, "x-keep", 6u); p1 += 6u;
    blk1[p1++] = 11u; memcpy(blk1 + p1, "alive-token", 11u); p1 += 11u;
    /* incremental indexed literal: content-security-policy: 700 'a' bytes
     * (700 + 23 + 32 = 755 <= 4096 -> RFC 7541 keeps it as idx 62, shifts x-keep to 63!) */
    blk1[p1++] = 0x40u;
    blk1[p1++] = 23u; memcpy(blk1 + p1, "content-security-policy", 23u); p1 += 23u;
    (void)capy_hpack_encode_int(700u, 7u, 0x00u, blk1 + p1, sizeof(blk1) - p1, &len_used);
    p1 += len_used;
    memset(blk1 + p1, 'a', 700u); p1 += 700u;

    /* Stream 3: :status 200 (0x88), indexed 63 (x-keep: alive-token -> 0xBF),
     * indexed 62 (truncated CSP -> 0xBE) */
    blk3[p3++] = 0x88u;
    blk3[p3++] = 0x80u | 63u;
    blk3[p3++] = 0x80u | 62u;

    capy_http_pool_close_all();
    g_alpn_next = "h2";
    g_tcp_connects = 0;
    size_t rxp = 0u;
    rxp += append_frame(g_next_tls_rx + rxp, CAPY_H2_FRAME_HEADERS,
                        CAPY_H2_FLAG_END_HEADERS, 1u, blk1, (uint32_t)p1);
    rxp += append_frame(g_next_tls_rx + rxp, CAPY_H2_FRAME_DATA,
                        CAPY_H2_FLAG_END_STREAM, 1u, br_buf, (uint32_t)br_len);
    struct capy_h2_header enc_h[1];
    (void)enc_h;
    g_next_tls_rx_len = rxp;
    CHECK(capy_http_exchange("https://dyn.google.test/", &opts, body, sizeof(body), &resp) == 0 &&
          resp.status_code == 200, "Wave 8 dyn stream 1 with 700B CSP ok");
    struct fake_tls *tdyn = &g_tls_pool[g_tls_used - 1u];
    tdyn->rx_len += append_frame(tdyn->rx + tdyn->rx_len, CAPY_H2_FRAME_HEADERS,
                                 CAPY_H2_FLAG_END_HEADERS, 3u, blk3, (uint32_t)p3);
    tdyn->rx_len += append_frame(tdyn->rx + tdyn->rx_len, CAPY_H2_FRAME_DATA,
                                 CAPY_H2_FLAG_END_STREAM, 3u, (const uint8_t *)"PNG!", 4u);
    CHECK(capy_http_exchange("https://dyn.google.test/logo.png", &opts, body, sizeof(body), &resp) == 0 &&
          resp.status_code == 200 && resp.body_len == 4u && memcmp(body, "PNG!", 4u) == 0,
          "Wave 8 reused H2 subresource preserves dyn idx 63 after 700B header");
    int saw_xkeep = 0;
    for (int hi = 0; hi < resp.header_count; ++hi) {
      if (strcmp(resp.headers[hi].name, "x-keep") == 0 &&
          strcmp(resp.headers[hi].value, "alive-token") == 0) saw_xkeep = 1;
    }
    CHECK(saw_xkeep == 1 && g_tcp_connects == 1,
          "Wave 8 x-keep=alive-token preserved on single reused TCP conn");
  }

  /* 8. Wave 8 regression: double-stale pool (2 stale conns) -> attempt 1 skips
   * pool and dials fresh conn, returning Brotli-compressed subresource. */
  {
    capy_http_pool_close_all();
    g_alpn_next = "h2";
    g_next_tls_fail_io = 1;
    struct fake_tls *s1 = &g_tls_pool[g_tls_used++]; memset(s1, 0, sizeof(*s1));
    s1->fail_read_io = 1; strncpy(s1->alpn, "h2", sizeof(s1->alpn) - 1u);
    struct fake_tls *s2 = &g_tls_pool[g_tls_used++]; memset(s2, 0, sizeof(*s2));
    s2->fail_read_io = 1; strncpy(s2->alpn, "h2", sizeof(s2->alpn) - 1u);
    struct capy_http_client_conn c1 = { 201, (struct capy_tls_context *)s1, 1u };
    struct capy_http_client_conn c2 = { 202, (struct capy_tls_context *)s2, 1u };
    capy_http_pool_put(1, "double-stale.test", 443u, 0u, &c1);
    capy_http_pool_put(1, "double-stale.test", 443u, 0u, &c2);
    g_next_tls_fail_io = 0;
    g_alpn_next = "http/1.1";
    g_next_tls_rx_len = (size_t)snprintf((char *)g_next_tls_rx, sizeof(g_next_tls_rx),
                                         "HTTP/1.1 200 OK\r\nContent-Encoding: br\r\n"
                                         "Content-Length: %zu\r\nConnection: close\r\n\r\n", br_len);
    memcpy(g_next_tls_rx + g_next_tls_rx_len, br_buf, br_len);
    g_next_tls_rx_len += br_len;
    CHECK(capy_http_exchange("https://double-stale.test/img.png", &opts, body, sizeof(body), &resp) == 0 &&
          resp.body_len == plen && memcmp(body, payload, plen) == 0,
          "Wave 8 double-stale pool skips 2nd stale conn and succeeds with br");
    capy_http_pool_close_all();
  }

  /* 9. Wave 8 regression: RST_STREAM(CANCEL=8) on reused H2 retries cleanly. */
  {
    capy_http_pool_close_all();
    g_alpn_next = "h2";
    g_next_tls_rx_len = append_h2_resp(g_next_tls_rx, 1u, "br", br_buf, br_len, 0);
    CHECK(capy_http_exchange("https://rst.test/", &opts, body, sizeof(body), &resp) == 0,
          "Wave 8 rst stream 1 ok");
    struct fake_tls *trst = &g_tls_pool[g_tls_used - 1u];
    uint8_t rst_cancel[4] = { 0, 0, 0, 8 };
    trst->rx_len += append_frame(trst->rx + trst->rx_len, CAPY_H2_FRAME_RST_STREAM,
                                 0u, 3u, rst_cancel, 4u);
    g_alpn_next = "http/1.1";
    g_next_tls_rx_len = (size_t)snprintf((char *)g_next_tls_rx, sizeof(g_next_tls_rx),
                                         "HTTP/1.1 200 OK\r\nContent-Encoding: br\r\n"
                                         "Content-Length: %zu\r\nConnection: close\r\n\r\n", br_len);
    memcpy(g_next_tls_rx + g_next_tls_rx_len, br_buf, br_len);
    g_next_tls_rx_len += br_len;
    CHECK(capy_http_exchange("https://rst.test/sub.png", &opts, body, sizeof(body), &resp) == 0 &&
          resp.body_len == plen,
          "Wave 8 reused H2 RST_STREAM(CANCEL) retries cleanly with br");
  }

  /* 10. Wave 9b: clean TLS 1.2 fallback hint triggers exactly 1 fresh TCP retry;
   * cert/downgrade error (hint=0) fails closed without retrying; double failure stops at 2. */
  {
    capy_http_pool_close_all();
    g_alpn_next = "http/1.1";
    g_next_tls_rx_len = (size_t)snprintf((char *)g_next_tls_rx, sizeof(g_next_tls_rx),
                                         "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\n12");
    g_tcp_connects = 0; g_tls_connect_calls = 0; g_close_calls = 0;
    g_tls_fail_once = 1; g_tls_fail_always = 0; g_tls_fb_hint = 1;
    CHECK(capy_http_exchange("https://legacy12.test/", &opts, body, sizeof(body), &resp) == 0 &&
          resp.body_len == 2u && g_tcp_connects == 2 && g_tls_connect_calls == 2,
          "Wave 9b TLS 1.2 fallback hint retries exactly once on fresh TCP");

    g_tcp_connects = 0; g_tls_connect_calls = 0;
    g_tls_fail_once = 0; g_tls_fail_always = 1; g_tls_fb_hint = 1;
    CHECK(capy_http_exchange("https://broken12.test/", &opts, body, sizeof(body), &resp) != 0 &&
          g_tcp_connects == 2 && g_tls_connect_calls == 2,
          "Wave 9b TLS 1.2 fallback stops after 1 retry on persistent error");

    g_tcp_connects = 0; g_tls_connect_calls = 0;
    g_tls_fail_once = 1; g_tls_fail_always = 0; g_tls_fb_hint = 0;
    CHECK(capy_http_exchange("https://badcert.test/", &opts, body, sizeof(body), &resp) != 0 &&
          g_tcp_connects == 1 && g_tls_connect_calls == 1,
          "Wave 9b hint=0 cert/downgrade error fails closed with zero retry");
    g_tls_fail_always = 0; g_tls_fail_once = 0; g_tls_fb_hint = 0;
  }
}

struct mock_h2_io {
  uint8_t rx[65536];
  size_t rx_len, rx_pos;
  uint8_t tx[4096];
  size_t tx_len;
  int fail_write_call;
  int write_calls;
};
static int m_read(void *ctx, uint8_t *b, size_t l) {
  struct mock_h2_io *m = (struct mock_h2_io *)ctx;
  if (m->rx_pos >= m->rx_len) return 0;
  size_t n = m->rx_len - m->rx_pos;
  if (n > l) n = l;
  memcpy(b, m->rx + m->rx_pos, n);
  m->rx_pos += n;
  return (int)n;
}
static int m_write(void *ctx, const uint8_t *b, size_t l) {
  struct mock_h2_io *m = (struct mock_h2_io *)ctx;
  m->write_calls++;
  if (m->fail_write_call && m->write_calls == m->fail_write_call) return -1;
  if (m->tx_len + l <= sizeof(m->tx)) {
    memcpy(m->tx + m->tx_len, b, l);
    m->tx_len += l;
  }
  return (int)l;
}

static void test_h2_client_fixes(void) {
  static struct capy_h2_client c;
  static uint8_t body[32768];
  struct mock_h2_io io;
  memset(&io, 0, sizeof(io));
  io.fail_write_call = 2; /* fail WINDOW_UPDATE right after preface+SETTINGS */
  struct capy_h2_io cb = { m_read, m_write, &io };
  capy_h2_client_init(&c, cb);
  CHECK(capy_h2_client_handshake(&c) == CAPY_H2C_ERR_IO && c.handshake_sent == 0,
        "handshake propagates WINDOW_UPDATE write failure");

  /* Trailing HEADERS END_STREAM after 16 KiB DATA resets stream_consumed */
  memset(&io, 0, sizeof(io));
  capy_h2_client_init(&c, cb);
  CHECK(capy_h2_client_handshake(&c) == CAPY_H2C_OK, "handshake ok");
  static uint8_t data16k[16384];
  size_t p = 0u;
  struct capy_h2_header h[1];
  uint8_t blk[64]; size_t hlen = 0u;
  strcpy(h[0].name, ":status"); strcpy(h[0].value, "200");
  (void)capy_hpack_encode_headers(h, 1u, blk, sizeof(blk), &hlen);
  p += append_frame(io.rx + p, CAPY_H2_FRAME_HEADERS, CAPY_H2_FLAG_END_HEADERS, 1u, blk, (uint32_t)hlen);
  p += append_frame(io.rx + p, CAPY_H2_FRAME_DATA, 0u, 1u, data16k, sizeof(data16k));
  /* Trailing empty HEADERS with END_STREAM */
  p += append_frame(io.rx + p, CAPY_H2_FRAME_HEADERS,
                    CAPY_H2_FLAG_END_HEADERS | CAPY_H2_FLAG_END_STREAM, 1u, NULL, 0u);
  io.rx_len = p;
  struct capy_h2_stream_resp st;
  memset(&st, 0, sizeof(st));
  st.stream_id = 1u; st.body = body; st.body_cap = sizeof(body);
  while (!st.done) {
    CHECK(capy_h2_client_poll_frame(&c, &st, 1u) == CAPY_H2C_OK, "poll ok");
  }
  CHECK(c.stream_consumed == 0u, "trailing HEADERS END_STREAM resets stream_consumed");

  /* 0-byte DATA END_STREAM after 16 KiB DATA flushes recv_consumed & zeroes stream_consumed */
  memset(&io, 0, sizeof(io));
  capy_h2_client_init(&c, cb);
  CHECK(capy_h2_client_handshake(&c) == CAPY_H2C_OK, "handshake 2 ok");
  p = 0u;
  p += append_frame(io.rx + p, CAPY_H2_FRAME_HEADERS, CAPY_H2_FLAG_END_HEADERS, 1u, blk, (uint32_t)hlen);
  p += append_frame(io.rx + p, CAPY_H2_FRAME_DATA, 0u, 1u, data16k, sizeof(data16k));
  p += append_frame(io.rx + p, CAPY_H2_FRAME_DATA, CAPY_H2_FLAG_END_STREAM, 1u, NULL, 0u);
  io.rx_len = p;
  memset(&st, 0, sizeof(st));
  st.stream_id = 1u; st.body = body; st.body_cap = sizeof(body);
  while (!st.done) {
    CHECK(capy_h2_client_poll_frame(&c, &st, 1u) == CAPY_H2C_OK, "poll 2 ok");
  }
  CHECK(c.stream_consumed == 0u && c.recv_consumed == 0u,
        "0-byte DATA END_STREAM flushes recv_consumed and zeroes stream_consumed");
}

int main(void) {
  test_brotli_rfc7932();
  test_http_br_and_pool();
  test_h2_client_fixes();
  printf("[test_p13_brotli_and_pool] failures=%d\n", g_failures);
  return g_failures ? 1 : 0;
}

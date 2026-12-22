/*
 * userland/lib/capylibc-net/capy_net_http_client.c
 *
 * Full browser HTTP/1.1 client built on capylibc-net TCP + BearSSL TLS 1.2:
 *   - GET / POST / HEAD requests with bounded request bodies
 *   - gzip / deflate decompression via in-tree third_party/tinf (zip-bomb safe)
 *   - Chunked transfer decoding + Content-Length + EOF framing
 *   - Streaming download sink (capy_http_download_stream) for multi-MB files
 *   - Privacy / anti-fingerprinting headers (DNT, Sec-GPC, standardized UA)
 *
 * Pure freestanding C (no host libc); large scratch buffers live in .bss so
 * the 64 KiB ring-3 task stack is never threatened.
 */
#include "capylibc-net/capy_net.h"
#include "capylibc-tls/capy_tls.h"
#include "capylibc/capylibc.h"
#include "capy_net_http_internal.h"
#include "capy_net_http_pool.h"
#include "tinf.h"

#include <stddef.h>
#include <stdint.h>

extern void capy_net_internal_set_error(capy_net_err_t err);
extern void capy_net_internal_reset_error(void);
extern int capy_net_internal_https_fail_closed(
    const struct capy_url_parts *url);
extern capy_net_err_t capy_net_internal_tls_error_to_net(capy_tls_err_t err);

#if defined(__STDC_HOSTED__) && (__STDC_HOSTED__ == 1)
#include <stdlib.h>
#define HTTP_CL_HOST_BUILD 1
#else
#define HTTP_CL_HOST_BUILD 0
#endif

#define HTTP_CLIENT_HEAD_CAP            (24u * 1024u)
#define HTTP_CLIENT_REQ_CAP             (8192u)
#define HTTP_CLIENT_STREAM_CHUNK        (4096u)
#define HTTP_CLIENT_INFLATE_MAX         (32u * 1024u * 1024u)
#define HTTP_CLIENT_MAX_INFLATE_RATIO   (200u)
#define HTTP_CLIENT_EXCHANGE_TIMEOUT_MS (12000u)

int capy_http_inflate_ratio_ok(size_t in_len, size_t out_len, size_t max_out) {
  if (out_len > max_out || out_len > HTTP_CLIENT_INFLATE_MAX) return 0;
  if (out_len <= 65536u) return 1;
  if (in_len == 0u) return 0;
  if ((out_len / in_len) > HTTP_CLIENT_MAX_INFLATE_RATIO) return 0;
  return 1;
}

static uint64_t cl_now_ms(void) {
#if !HTTP_CL_HOST_BUILD
  uint64_t us = capy_clock_monotonic_us();
  if (us > 0u) return us / 1000u;
  return (uint64_t)(capy_time() > 0 ? capy_time() : 1L) * 10u;
#else
  return 0u;
#endif
}

static int cl_timed_out(uint64_t start_ms) {
#if !HTTP_CL_HOST_BUILD
  uint64_t now = cl_now_ms();
  return (start_ms > 0u && now >= start_ms &&
          (now - start_ms) >= HTTP_CLIENT_EXCHANGE_TIMEOUT_MS);
#else
  (void)start_ms;
  return 0;
#endif
}

static void cl_maybe_yield(uint32_t iter) {
#if !HTTP_CL_HOST_BUILD
  if ((iter & 3u) == 3u) capy_yield();
#else
  (void)iter;
#endif
}

/* Static .bss scratch buffers (single-threaded ring-3 client).
 * Large inflate scratch is lazily mapped on the first compressed response. */
static char g_client_req_buf[HTTP_CLIENT_REQ_CAP];
static char g_client_head_buf[HTTP_CLIENT_HEAD_CAP];
static uint8_t g_client_stream_buf[HTTP_CLIENT_STREAM_CHUNK];
static uint8_t *g_client_inflate_buf;

static uint8_t *cl_ensure_inflate_buf(void) {
  if (g_client_inflate_buf) return g_client_inflate_buf;
#if HTTP_CL_HOST_BUILD
  g_client_inflate_buf = (uint8_t *)malloc(HTTP_CLIENT_INFLATE_MAX);
#else
  {
    void *p = capy_mmap(NULL, HTTP_CLIENT_INFLATE_MAX,
                        CAPY_PROT_READ | CAPY_PROT_WRITE, 0u);
    if (p && p != (void *)-1) g_client_inflate_buf = (uint8_t *)p;
  }
#endif
  return g_client_inflate_buf;
}

static int cl_buf_putc(char *buf, size_t cap, size_t *pos, char c) {
  if (*pos + 1u >= cap) return -1;
  buf[(*pos)++] = c;
  return 0;
}

static int cl_buf_puts(char *buf, size_t cap, size_t *pos, const char *s) {
  if (!s) return 0;
  while (*s) {
    if (cl_buf_putc(buf, cap, pos, *s++) != 0) return -1;
  }
  return 0;
}

static int cl_buf_putu(char *buf, size_t cap, size_t *pos, size_t v) {
  char tmp[24];
  int n = 0;
  if (v == 0u) tmp[n++] = '0';
  else {
    while (v > 0u && n < (int)sizeof(tmp)) {
      tmp[n++] = (char)('0' + (v % 10u));
      v /= 10u;
    }
  }
  while (n > 0) {
    if (cl_buf_putc(buf, cap, pos, tmp[--n]) != 0) return -1;
  }
  return 0;
}

static int cl_eq_ci_range(const char *s, size_t len, const char *lit) {
  size_t i = 0u;
  if (!s || !lit) return 0;
  while (i < len && lit[i]) {
    char a = s[i], b = lit[i];
    if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
    if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
    if (a != b) return 0;
    i++;
  }
  return i == len && lit[i] == '\0';
}

static long cl_send_all(struct capy_http_client_conn *c, const void *buf,
                        size_t len) {
  if (c->tls) {
    int n = capy_tls_send(c->tls, buf, len);
    return n < 0 ? -1 : (long)n;
  }
  return capy_send_all(c->fd, buf, len);
}

static long cl_recv(struct capy_http_client_conn *c, void *buf, size_t cap) {
  if (cap == 0u) return 0;
  if (c->tls) return (long)capy_tls_recv(c->tls, buf, cap);
  return capy_recv_all(c->fd, buf, cap);
}

#define cl_close(c) capy_http_conn_close(c)

static int cl_parse_content_length(const char *buf, size_t len,
                                   size_t *out_cl, int *known) {
  int seen = 0;
  size_t expected = 0u;
  size_t i = 0u;
  *out_cl = 0u;
  *known = 0;
  while (i < len) {
    size_t ls = i;
    while (i < len && buf[i] != '\n') i++;
    if (i >= len) break;
    size_t le = i++;
    if (le > ls && buf[le - 1u] == '\r') le--;
    if (le == ls) break;
    size_t colon = ls;
    while (colon < le && buf[colon] != ':') colon++;
    if (colon >= le) continue;
    if (!cl_eq_ci_range(buf + ls, colon - ls, "Content-Length")) continue;
    {
      size_t p = colon + 1u;
      size_t v = 0u;
      while (p < le && (buf[p] == ' ' || buf[p] == '\t')) p++;
      if (p >= le || buf[p] < '0' || buf[p] > '9') return -1;
      while (p < le && buf[p] >= '0' && buf[p] <= '9') {
        size_t d = (size_t)(buf[p] - '0');
        if (v > ((size_t)-1 - d) / 10u) return -1;
        v = v * 10u + d;
        p++;
      }
      while (p < le && (buf[p] == ' ' || buf[p] == '\t')) p++;
      if (p != le) return -1;
      if (seen && v != expected) return -1;
      expected = v;
      seen = 1;
    }
  }
  *out_cl = seen ? expected : 0u;
  *known = seen;
  return 0;
}

enum cl_encoding {
  CL_ENC_IDENTITY = 0,
  CL_ENC_GZIP = 1,
  CL_ENC_DEFLATE = 2,
  CL_ENC_UNSUPPORTED = 3
};

static enum cl_encoding cl_classify_encoding(const char *val) {
  size_t start = 0u;
  size_t len = 0u;
  if (!val || val[0] == '\0') return CL_ENC_IDENTITY;
  while (val[start] == ' ' || val[start] == '\t') start++;
  while (val[start + len]) len++;
  while (len > 0u &&
         (val[start + len - 1u] == ' ' || val[start + len - 1u] == '\t'))
    len--;
  if (len == 0u || cl_eq_ci_range(val + start, len, "identity"))
    return CL_ENC_IDENTITY;
  if (cl_eq_ci_range(val + start, len, "gzip") ||
      cl_eq_ci_range(val + start, len, "x-gzip"))
    return CL_ENC_GZIP;
  if (cl_eq_ci_range(val + start, len, "deflate"))
    return CL_ENC_DEFLATE;
  return CL_ENC_UNSUPPORTED;
}

static int cl_method_valid(const char *method) {
  return http_streq_ci(method, "GET") || http_streq_ci(method, "POST") ||
         http_streq_ci(method, "HEAD");
}

static int cl_build_request(const struct capy_url_parts *u,
                            const struct capy_http_request_opts *opts,
                            int keep_alive, char *buf, size_t cap) {
  const char *method = (opts && opts->method && opts->method[0])
                           ? opts->method
                           : "GET";
  const char *ua = (opts && opts->user_agent && opts->user_agent[0])
                       ? opts->user_agent
                       : "Mozilla/5.0 (X11; CapyOS) CapyBrowser/1.0";
  int accept_gzip = (opts && opts->accept_gzip) ? 1 : 0;
  int privacy = (opts && opts->privacy_headers) ? 1 : 0;
  size_t pos = 0u;

  if (!cl_method_valid(method)) {
    capy_net_internal_set_error(CAPY_NET_EINVAL);
    return -1;
  }
  if (opts && opts->header_count > 0 &&
      !http_req_headers_valid(opts->headers, opts->header_count)) {
    capy_net_internal_set_error(CAPY_NET_EPARSE);
    return -1;
  }
  if (cl_buf_puts(buf, cap, &pos, method) != 0 ||
      cl_buf_putc(buf, cap, &pos, ' ') != 0 ||
      cl_buf_puts(buf, cap, &pos, u->path[0] ? u->path : "/") != 0 ||
      cl_buf_puts(buf, cap, &pos, " HTTP/1.1\r\nHost: ") != 0 ||
      cl_buf_puts(buf, cap, &pos, u->host) != 0)
    goto overflow;
  if (u->port != 80u && u->port != 443u) {
    if (cl_buf_putc(buf, cap, &pos, ':') != 0 ||
        cl_buf_putu(buf, cap, &pos, u->port) != 0)
      goto overflow;
  }
  if (cl_buf_puts(buf, cap, &pos, "\r\nUser-Agent: ") != 0 ||
      cl_buf_puts(buf, cap, &pos, ua) != 0 ||
      cl_buf_puts(buf, cap, &pos,
                  "\r\nAccept: text/html,application/xhtml+xml,"
                  "application/xml;q=0.9,*/*;q=0.8"
                  "\r\nAccept-Language: pt-BR,pt;q=0.9,en;q=0.8\r\n") != 0)
    goto overflow;
  if (accept_gzip) {
    if (cl_buf_puts(buf, cap, &pos, "Accept-Encoding: gzip, deflate\r\n") != 0)
      goto overflow;
  } else {
    if (cl_buf_puts(buf, cap, &pos, "Accept-Encoding: identity\r\n") != 0)
      goto overflow;
  }
  if (privacy) {
    if (cl_buf_puts(buf, cap, &pos, "DNT: 1\r\nSec-GPC: 1\r\n") != 0)
      goto overflow;
    if (http_streq_ci(method, "GET") &&
        cl_buf_puts(buf, cap, &pos, "Upgrade-Insecure-Requests: 1\r\n") != 0)
      goto overflow;
  }
  if (opts && opts->cookie_header && opts->cookie_header[0]) {
    size_t clen = 0u;
    while (opts->cookie_header[clen]) clen++;
    if (!http_header_value_safe(opts->cookie_header, clen)) {
      capy_net_internal_set_error(CAPY_NET_EPARSE);
      return -1;
    }
    if (cl_buf_puts(buf, cap, &pos, "Cookie: ") != 0 ||
        cl_buf_puts(buf, cap, &pos, opts->cookie_header) != 0 ||
        cl_buf_puts(buf, cap, &pos, "\r\n") != 0)
      goto overflow;
  }
  if (opts && opts->headers) {
    int i;
    for (i = 0; i < opts->header_count; ++i) {
      if (cl_buf_puts(buf, cap, &pos, opts->headers[i].name) != 0 ||
          cl_buf_puts(buf, cap, &pos, ": ") != 0 ||
          cl_buf_puts(buf, cap, &pos, opts->headers[i].value) != 0 ||
          cl_buf_puts(buf, cap, &pos, "\r\n") != 0)
        goto overflow;
    }
  }
  if (opts && opts->body_len > 0u) {
    const char *ct = (opts->content_type && opts->content_type[0])
                         ? opts->content_type
                         : "application/x-www-form-urlencoded";
    if (cl_buf_puts(buf, cap, &pos, "Content-Type: ") != 0 ||
        cl_buf_puts(buf, cap, &pos, ct) != 0 ||
        cl_buf_puts(buf, cap, &pos, "\r\nContent-Length: ") != 0 ||
        cl_buf_putu(buf, cap, &pos, opts->body_len) != 0 ||
        cl_buf_puts(buf, cap, &pos, "\r\n") != 0)
      goto overflow;
  } else if (http_streq_ci(method, "POST")) {
    if (cl_buf_puts(buf, cap, &pos, "Content-Length: 0\r\n") != 0)
      goto overflow;
  }
  if (cl_buf_puts(buf, cap, &pos,
                  keep_alive ? "Connection: keep-alive\r\n\r\n"
                             : "Connection: close\r\n\r\n") != 0)
    goto overflow;
  return (int)pos;

overflow:
  capy_net_internal_set_error(CAPY_NET_EBUF);
  return -1;
}

static int cl_connect_and_send(const char *url,
                               const struct capy_http_request_opts *opts,
                               int keep_alive,
                               struct capy_http_client_conn *conn,
                               struct capy_url_parts *u_out,
                               struct capy_http_response *out,
                               size_t *head_len_out, size_t *status_end_out,
                               size_t *header_end_out, int *chunked_out,
                               int *cl_known_out, int *reused_out) {
  struct capy_url_parts u;
  int req_len;
  int reused = 0;
  size_t head_len = 0u;
  size_t header_end = 0u;
  int after_status;
  size_t headers_len;

  conn->fd = -1;
  conn->tls = NULL;
  if (reused_out) *reused_out = 0;
  if (status_end_out) *status_end_out = 0u;
  out->status_code = 0;
  out->header_count = 0;
  out->location[0] = '\0';
  out->content_disposition[0] = '\0';
  out->content_encoding[0] = '\0';
  out->body_len = 0u;
  out->content_length = 0u;
  out->truncated = 0;

  if (capy_url_parse(url, &u) != 0) return -1;
  if (u.is_https && capy_net_internal_https_fail_closed(&u) != 0) return -1;
  if (u_out) *u_out = u;

  req_len = cl_build_request(&u, opts, keep_alive, g_client_req_buf,
                             sizeof(g_client_req_buf));
  if (req_len <= 0) return -1;

  if (keep_alive &&
      capy_http_pool_take(u.is_https, u.host, u.port, cl_now_ms(), conn)) {
    reused = 1;
    if (reused_out) *reused_out = 1;
  } else {
    conn->fd = capy_tcp_connect_host(u.host, u.port);
    if (conn->fd < 0) return -1;

    if (u.is_https) {
      struct capy_tls_config cfg;
      cfg.verify_peer = 1;
      cfg.ca_cert = NULL;
      cfg.ca_cert_len = 0u;
      cfg.timeout_ms = CAPY_TLS_TIMEOUT_DEFAULT_MS;
      conn->tls = capy_tls_connect_tcp(conn->fd, u.host, &cfg);
      if (!conn->tls) {
        capy_net_internal_set_error(
            capy_net_internal_tls_error_to_net(capy_tls_last_error()));
        (void)capy_close(conn->fd);
        conn->fd = -1;
        return -1;
      }
    }
  }

  if (cl_send_all(conn, g_client_req_buf, (size_t)req_len) != (long)req_len) {
    cl_close(conn);
    capy_net_internal_set_error(CAPY_NET_ESEND);
    return reused ? -2 : -1;
  }
  if (opts && opts->body && opts->body_len > 0u) {
    if (cl_send_all(conn, opts->body, opts->body_len) != (long)opts->body_len) {
      cl_close(conn);
      capy_net_internal_set_error(CAPY_NET_ESEND);
      return reused ? -2 : -1;
    }
  }

  {
    uint64_t rx_start = cl_now_ms();
    uint32_t rx_iter = 0u;
    while (head_len < sizeof(g_client_head_buf)) {
      size_t i;
      long n;
      if (cl_timed_out(rx_start)) {
        cl_close(conn);
        capy_net_internal_set_error(CAPY_NET_ERECV);
        return -1;
      }
      n = cl_recv(conn, g_client_head_buf + head_len,
                  sizeof(g_client_head_buf) - head_len);
      if (n < 0) {
        cl_close(conn);
        capy_net_internal_set_error(CAPY_NET_ERECV);
        return (reused && head_len == 0u) ? -2 : -1;
      }
      if (n == 0) {
        cl_close(conn);
        capy_net_internal_set_error(CAPY_NET_EHTTP);
        return (reused && head_len == 0u) ? -2 : -1;
      }
      head_len += (size_t)n;
      for (i = 0u; i + 1u < head_len; ++i) {
        if (i + 3u < head_len && g_client_head_buf[i] == '\r' &&
            g_client_head_buf[i + 1u] == '\n' &&
            g_client_head_buf[i + 2u] == '\r' &&
            g_client_head_buf[i + 3u] == '\n') {
          header_end = i + 4u;
          goto got_head;
        }
        if (g_client_head_buf[i] == '\n' && g_client_head_buf[i + 1u] == '\n') {
          header_end = i + 2u;
          goto got_head;
        }
      }
      cl_maybe_yield(++rx_iter);
    }
  }
  cl_close(conn);
  capy_net_internal_set_error(CAPY_NET_EHTTP);
  return -1;

got_head:
  after_status = capy_http_parse_status_line(g_client_head_buf, header_end,
                                             &out->status_code);
  if (after_status < 0 ||
      (out->status_code >= 100 && out->status_code < 200)) {
    cl_close(conn);
    capy_net_internal_set_error(CAPY_NET_EHTTP);
    return -1;
  }
  headers_len = header_end - (size_t)after_status;
  if (capy_http_parse_headers(g_client_head_buf + after_status, headers_len,
                              out) < 0) {
    cl_close(conn);
    capy_net_internal_set_error(CAPY_NET_EHTTP);
    return -1;
  }
  *chunked_out = capy_http_resolve_transfer_encoding(
      g_client_head_buf + after_status, headers_len);
  if (*chunked_out < 0) {
    cl_close(conn);
    capy_net_internal_set_error(CAPY_NET_EUNSUPPORTED);
    return -1;
  }
  if (cl_parse_content_length(g_client_head_buf + after_status, headers_len,
                              &out->content_length, cl_known_out) != 0) {
    cl_close(conn);
    capy_net_internal_set_error(CAPY_NET_EHTTP);
    return -1;
  }
  if (*chunked_out && *cl_known_out) {
    cl_close(conn);
    capy_net_internal_set_error(CAPY_NET_EHTTP);
    return -1;
  }
  if (out->status_code == 204 || out->status_code == 304 ||
      (opts && opts->method && http_streq_ci(opts->method, "HEAD"))) {
    out->content_length = 0u;
    *cl_known_out = 1;
    *chunked_out = 0;
  }
  *head_len_out = head_len;
  if (status_end_out) *status_end_out = (size_t)after_status;
  *header_end_out = header_end;
  return 0;
}

static int cl_inflate_body(enum cl_encoding enc, uint8_t *body_buf,
                           size_t body_buf_cap, struct capy_http_response *out) {
  unsigned int dst_len;
  int rc;
  size_t i;

  if (enc == CL_ENC_IDENTITY || out->body_len == 0u) return 0;
  if (out->truncated) {
    /* Cannot safely decompress a truncated compressed payload. */
    capy_net_internal_set_error(CAPY_NET_EBUF);
    return -1;
  }
  if (out->body_len > 0xFFFFFFFFu) {
    capy_net_internal_set_error(CAPY_NET_EBUF);
    return -1;
  }

  uint8_t *ibuf = cl_ensure_inflate_buf();
  if (!ibuf) {
    capy_net_internal_set_error(CAPY_NET_EBUF);
    return -1;
  }
  tinf_init();
  dst_len = (unsigned int)(body_buf_cap < HTTP_CLIENT_INFLATE_MAX
                               ? body_buf_cap
                               : HTTP_CLIENT_INFLATE_MAX);
  if (enc == CL_ENC_GZIP) {
    rc = tinf_gzip_uncompress(ibuf, &dst_len, body_buf,
                              (unsigned int)out->body_len);
  } else if (enc == CL_ENC_DEFLATE) {
    rc = tinf_zlib_uncompress(ibuf, &dst_len, body_buf,
                              (unsigned int)out->body_len);
    if (rc != TINF_OK) {
      dst_len = (unsigned int)(body_buf_cap < HTTP_CLIENT_INFLATE_MAX
                                   ? body_buf_cap
                                   : HTTP_CLIENT_INFLATE_MAX);
      rc = tinf_uncompress(ibuf, &dst_len, body_buf,
                           (unsigned int)out->body_len);
    }
  } else {
    capy_net_internal_set_error(CAPY_NET_EUNSUPPORTED);
    return -1;
  }

  if (rc != TINF_OK) {
    capy_net_internal_set_error(rc == TINF_BUF_ERROR ? CAPY_NET_EBUF
                                                     : CAPY_NET_EHTTP);
    return -1;
  }
  if (!capy_http_inflate_ratio_ok(out->body_len, (size_t)dst_len,
                                  body_buf_cap)) {
    capy_net_internal_set_error(CAPY_NET_EBUF);
    return -1;
  }
  for (i = 0u; i < (size_t)dst_len; ++i) body_buf[i] = ibuf[i];
  out->body_len = (size_t)dst_len;
  out->content_length = (size_t)dst_len;
  return 0;
}

int capy_http_exchange(const char *url,
                       const struct capy_http_request_opts *opts,
                       uint8_t *body_buf, size_t body_buf_cap,
                       struct capy_http_response *out) {
  struct capy_http_client_conn conn;
  struct capy_url_parts u;
  size_t head_len = 0u, status_end = 0u, header_end = 0u;
  int chunked = 0, cl_known = 0, reused = 0, can_ka = 0, rc = -1, attempt;
  int idempotent = (!opts || !opts->method || !opts->method[0] ||
                    http_streq_ci(opts->method, "GET") ||
                    http_streq_ci(opts->method, "HEAD")) &&
                   (!opts || opts->body_len == 0u);
  enum cl_encoding enc;

  capy_net_internal_reset_error();
  if (!url || !out || (!body_buf && body_buf_cap > 0u)) {
    capy_net_internal_set_error(CAPY_NET_EINVAL);
    return -1;
  }
  for (attempt = 0; attempt < 2; ++attempt) {
    rc = cl_connect_and_send(url, opts, 1, &conn, &u, out, &head_len,
                             &status_end, &header_end, &chunked, &cl_known,
                             &reused);
    if (rc == 0) break;
    if (rc == -2 && reused && idempotent && attempt == 0) {
      capy_net_internal_reset_error();
      continue;
    }
    return -1;
  }
  if (rc != 0) return -1;

  enc = cl_classify_encoding(out->content_encoding);
  if (enc == CL_ENC_UNSUPPORTED ||
      (enc != CL_ENC_IDENTITY && (!opts || !opts->accept_gzip))) {
    cl_close(&conn);
    capy_net_internal_set_error(CAPY_NET_EUNSUPPORTED);
    return -1;
  }
  can_ka = capy_http_response_keep_alive(g_client_head_buf, status_end,
                                         header_end, chunked, cl_known);

  if (chunked) {
    struct capy_http_chunk_decoder dec;
    uint64_t rx_start = cl_now_ms();
    uint32_t rx_iter = 0u;
    int drc;
    capy_http_chunk_decoder_init(&dec, body_buf, body_buf_cap);
    drc = capy_http_chunk_decoder_feed(
        &dec, (const uint8_t *)g_client_head_buf + header_end,
        head_len - header_end);
    while (drc == 0) {
      long n;
      if (cl_timed_out(rx_start)) {
        cl_close(&conn);
        capy_net_internal_set_error(CAPY_NET_ERECV);
        return -1;
      }
      n = cl_recv(&conn, g_client_stream_buf, sizeof(g_client_stream_buf));
      if (n < 0) {
        cl_close(&conn);
        capy_net_internal_set_error(CAPY_NET_ERECV);
        return -1;
      }
      if (n == 0) {
        cl_close(&conn);
        capy_net_internal_set_error(CAPY_NET_EHTTP);
        return -1;
      }
      drc = capy_http_chunk_decoder_feed(&dec, g_client_stream_buf, (size_t)n);
      cl_maybe_yield(++rx_iter);
    }
    if (drc < 0) {
      cl_close(&conn);
      capy_net_internal_set_error(CAPY_NET_EHTTP);
      return -1;
    }
    out->body_len = dec.out_len;
    out->truncated = dec.truncated;
    out->content_length = 0u;
    rc = cl_inflate_body(enc, body_buf, body_buf_cap, out);
    if (rc == 0 && can_ka)
      capy_http_pool_put(u.is_https, u.host, u.port, cl_now_ms(), &conn);
    else
      cl_close(&conn);
    return rc;
  }

  {
    size_t body_received = 0u;
    size_t already = head_len - header_end;
    if (already > 0u) {
      size_t consume = already;
      size_t store;
      size_t i;
      if (cl_known && consume > out->content_length)
        consume = out->content_length;
      body_received += consume;
      store = consume;
      if (store > body_buf_cap) store = body_buf_cap;
      for (i = 0u; i < store; ++i)
        body_buf[i] = (uint8_t)g_client_head_buf[header_end + i];
      out->body_len = store;
      if (store < consume) out->truncated = 1;
    }
    {
      uint64_t rx_start = cl_now_ms();
      uint32_t rx_iter = 0u;
      for (;;) {
        uint8_t *dst;
        size_t cap;
        int into_body;
        long n;
        if (cl_known && body_received >= out->content_length) break;
        if (cl_timed_out(rx_start)) {
          cl_close(&conn);
          capy_net_internal_set_error(CAPY_NET_ERECV);
          return -1;
        }
        into_body = (body_buf_cap > 0u && out->body_len < body_buf_cap);
        if (into_body) {
          dst = body_buf + out->body_len;
          cap = body_buf_cap - out->body_len;
        } else {
          dst = g_client_stream_buf;
          cap = sizeof(g_client_stream_buf);
        }
        if (cl_known && cap > out->content_length - body_received)
          cap = out->content_length - body_received;
        if (cap == 0u) break;
        n = cl_recv(&conn, dst, cap);
        if (n < 0) {
          cl_close(&conn);
          capy_net_internal_set_error(CAPY_NET_ERECV);
          return -1;
        }
        if (n == 0) {
          if (cl_known && body_received < out->content_length) {
            cl_close(&conn);
            capy_net_internal_set_error(CAPY_NET_EHTTP);
            return -1;
          }
          break;
        }
        body_received += (size_t)n;
        if (into_body) {
          out->body_len += (size_t)n;
          if (cl_known && body_received < out->content_length &&
              out->body_len == body_buf_cap)
            out->truncated = 1;
        } else {
          out->truncated = 1;
        }
        cl_maybe_yield(++rx_iter);
      }
    }
  }
  rc = cl_inflate_body(enc, body_buf, body_buf_cap, out);
  if (rc == 0 && can_ka)
    capy_http_pool_put(u.is_https, u.host, u.port, cl_now_ms(), &conn);
  else
    cl_close(&conn);
  return rc;
}

static int cl_stream_chunked_feed(struct capy_http_chunk_decoder *dec,
                                  const uint8_t *data, size_t len,
                                  capy_http_stream_write_fn on_chunk,
                                  void *chunk_ctx, size_t *total_out,
                                  int *cancelled) {
  size_t off = 0u;
  while (off < len) {
    size_t step = len - off;
    int drc;
    if (step > 512u) step = 512u;
    dec->out_len = 0u;
    drc = capy_http_chunk_decoder_feed(dec, data + off, step);
    if (drc < 0) return -1;
    if (dec->out_len > 0u) {
      *total_out += dec->out_len;
      if (on_chunk(dec->out, dec->out_len, *total_out, 0u, chunk_ctx) != 0) {
        *cancelled = 1;
        return 1;
      }
    }
    off += step;
    if (drc > 0) return 1;
  }
  return 0;
}

int capy_http_download_stream(const char *url,
                              const struct capy_http_request_opts *opts,
                              capy_http_stream_write_fn on_chunk,
                              void *chunk_ctx,
                              struct capy_http_response *out) {
  struct capy_http_client_conn conn;
  struct capy_http_request_opts stream_opts;
  size_t head_len = 0u, header_end = 0u;
  int chunked = 0, cl_known = 0;
  size_t total_received = 0u;

  capy_net_internal_reset_error();
  if (!url || !on_chunk || !out) {
    capy_net_internal_set_error(CAPY_NET_EINVAL);
    return -1;
  }
  if (opts) {
    stream_opts = *opts;
    stream_opts.accept_gzip = 0; /* raw stream bytes directly to sink */
  } else {
    stream_opts.method = "GET";
    stream_opts.headers = NULL;
    stream_opts.header_count = 0;
    stream_opts.body = NULL;
    stream_opts.body_len = 0u;
    stream_opts.content_type = NULL;
    stream_opts.user_agent = NULL;
    stream_opts.accept_gzip = 0;
    stream_opts.privacy_headers = 1;
    stream_opts.cookie_header = NULL;
  }

  if (cl_connect_and_send(url, &stream_opts, 0, &conn, NULL, out, &head_len,
                          NULL, &header_end, &chunked, &cl_known, NULL) != 0)
    return -1;

  if (out->status_code < 200 || out->status_code >= 300) {
    cl_close(&conn);
    return 0; /* let caller handle 3xx redirects or 4xx/5xx errors */
  }

  if (chunked) {
    struct capy_http_chunk_decoder dec;
    uint8_t chunk_out[1024];
    int cancelled = 0;
    int drc;
    capy_http_chunk_decoder_init(&dec, chunk_out, sizeof(chunk_out));
    drc = cl_stream_chunked_feed(&dec,
                                 (const uint8_t *)g_client_head_buf + header_end,
                                 head_len - header_end, on_chunk, chunk_ctx,
                                 &total_received, &cancelled);
    while (drc == 0) {
      long n = cl_recv(&conn, g_client_stream_buf, sizeof(g_client_stream_buf));
      if (n < 0) {
        cl_close(&conn);
        capy_net_internal_set_error(CAPY_NET_ERECV);
        return -1;
      }
      if (n == 0) {
        cl_close(&conn);
        capy_net_internal_set_error(CAPY_NET_EHTTP);
        return -1;
      }
      drc = cl_stream_chunked_feed(&dec, g_client_stream_buf, (size_t)n,
                                   on_chunk, chunk_ctx, &total_received,
                                   &cancelled);
    }
    cl_close(&conn);
    out->body_len = total_received;
    if (drc < 0) {
      capy_net_internal_set_error(CAPY_NET_EHTTP);
      return -1;
    }
    if (cancelled) {
      out->truncated = 1;
      return -1;
    }
    return 0;
  }

  {
    size_t already = head_len - header_end;
    if (already > 0u) {
      if (cl_known && already > out->content_length)
        already = out->content_length;
      total_received += already;
      if (on_chunk((const uint8_t *)g_client_head_buf + header_end, already,
                   total_received, cl_known ? out->content_length : 0u,
                   chunk_ctx) != 0) {
        cl_close(&conn);
        out->body_len = total_received;
        out->truncated = 1;
        return -1;
      }
    }
    for (;;) {
      size_t want = sizeof(g_client_stream_buf);
      long n;
      if (cl_known && total_received >= out->content_length) break;
      if (cl_known && want > out->content_length - total_received)
        want = out->content_length - total_received;
      n = cl_recv(&conn, g_client_stream_buf, want);
      if (n < 0) {
        cl_close(&conn);
        capy_net_internal_set_error(CAPY_NET_ERECV);
        return -1;
      }
      if (n == 0) {
        if (cl_known && total_received < out->content_length) {
          cl_close(&conn);
          capy_net_internal_set_error(CAPY_NET_EHTTP);
          return -1;
        }
        break;
      }
      total_received += (size_t)n;
      if (on_chunk(g_client_stream_buf, (size_t)n, total_received,
                   cl_known ? out->content_length : 0u, chunk_ctx) != 0) {
        cl_close(&conn);
        out->body_len = total_received;
        out->truncated = 1;
        return -1;
      }
    }
  }
  cl_close(&conn);
  out->body_len = total_received;
  return 0;
}

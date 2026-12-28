/*
 * userland/lib/capylibc-net/capy_net_http_transport.c
 *
 * P13b-2e (Etapa 16B): ALPN negotiation ({"h2", "http/1.1"} vs {"http/1.1"})
 * over BearSSL TLS 1.2 + bounded HTTP/2 client slot pool (zero large stack
 * objects on the 64 KiB ring-3 stack). Strictly fail-closed on TLS errors.
 */
#include "capy_net_http_transport.h"

#include "capy_net_http2_client.h"
#include "capy_net_http_internal.h"
#include "capylibc-tls/capy_tls.h"
#include "capylibc/capylibc.h"
#include "tinf.h"

#if defined(__STDC_HOSTED__) && (__STDC_HOSTED__ == 1)
#include <stdlib.h>
#define HTTP_TR_HOST_BUILD 1
#else
#define HTTP_TR_HOST_BUILD 0
#endif

#define HTTP_TR_INFLATE_MAX       (32u * 1024u * 1024u)
#define HTTP_TR_MAX_INFLATE_RATIO 200u

extern void capy_net_internal_set_error(capy_net_err_t err);
extern capy_net_err_t capy_net_internal_tls_error_to_net(capy_tls_err_t err);
/* Weak binding: br is advertised and accepted ONLY when capy_brotli.c +
 * rfc7932_dict.c are linked into the build (fail-closed otherwise). */
extern int capy_brotli_decompress(const uint8_t *src, size_t src_len,
                                  uint8_t *dst, size_t dst_cap,
                                  size_t *out_len) __attribute__((weak));

static uint8_t *g_tr_inflate_buf;

int capy_http_br_available(void) {
  return capy_brotli_decompress != NULL ? 1 : 0;
}

const char *capy_http_accept_encoding(int accept_compressed) {
  if (!accept_compressed) return "identity";
  return capy_http_br_available() ? "gzip, deflate, br" : "gzip, deflate";
}

static void tr_copy_fast(uint8_t *dst, const uint8_t *src, size_t len) {
  size_t i = 0u;
  if ((((uintptr_t)dst | (uintptr_t)src) & 7u) == 0u) {
    uint64_t *d8 = (uint64_t *)(void *)dst;
    const uint64_t *s8 = (const uint64_t *)(const void *)src;
    size_t n8 = len >> 3u;
    for (size_t k = 0u; k < n8; ++k) d8[k] = s8[k];
    i = n8 << 3u;
  }
  for (; i < len; ++i) dst[i] = src[i];
}

static int tr_eq_ci_range(const char *s, size_t len, const char *lit) {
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

int capy_http_inflate_ratio_ok(size_t in_len, size_t out_len, size_t max_out) {
  if (out_len > max_out || out_len > HTTP_TR_INFLATE_MAX) return 0;
  if (out_len <= 65536u) return 1;
  if (in_len == 0u) return 0;
  return (out_len / in_len) <= HTTP_TR_MAX_INFLATE_RATIO;
}

static uint8_t *tr_ensure_inflate_buf(void) {
  if (g_tr_inflate_buf) return g_tr_inflate_buf;
#if HTTP_TR_HOST_BUILD
  g_tr_inflate_buf = (uint8_t *)malloc(HTTP_TR_INFLATE_MAX);
#else
  void *p = capy_mmap(NULL, HTTP_TR_INFLATE_MAX,
                      CAPY_PROT_READ | CAPY_PROT_WRITE, 0u);
  if (p && p != (void *)-1) g_tr_inflate_buf = (uint8_t *)p;
#endif
  return g_tr_inflate_buf;
}

enum capy_http_encoding capy_http_classify_encoding(const char *val) {
  size_t start = 0u, len = 0u;
  if (!val || val[0] == '\0') return CAPY_HTTP_ENC_IDENTITY;
  while (val[start] == ' ' || val[start] == '\t') start++;
  while (val[start + len]) len++;
  while (len > 0u &&
         (val[start + len - 1u] == ' ' || val[start + len - 1u] == '\t'))
    len--;
  if (len == 0u || tr_eq_ci_range(val + start, len, "identity"))
    return CAPY_HTTP_ENC_IDENTITY;
  if (tr_eq_ci_range(val + start, len, "gzip") ||
      tr_eq_ci_range(val + start, len, "x-gzip"))
    return CAPY_HTTP_ENC_GZIP;
  if (tr_eq_ci_range(val + start, len, "deflate"))
    return CAPY_HTTP_ENC_DEFLATE;
  if (tr_eq_ci_range(val + start, len, "br") && capy_http_br_available())
    return CAPY_HTTP_ENC_BROTLI;
  return CAPY_HTTP_ENC_UNSUPPORTED;
}

int capy_http_inflate_response(enum capy_http_encoding enc, uint8_t *body_buf,
                               size_t body_buf_cap,
                               struct capy_http_response *out) {
  unsigned int dst_len;
  int rc;
  uint8_t *ibuf;
  size_t max_out = body_buf_cap < HTTP_TR_INFLATE_MAX ? body_buf_cap
                                                      : HTTP_TR_INFLATE_MAX;
  if (enc == CAPY_HTTP_ENC_IDENTITY || out->body_len == 0u) return 0;
  if (out->truncated || out->body_len > 0xFFFFFFFFu) {
    capy_net_internal_set_error(CAPY_NET_EBUF);
    return -1;
  }
  ibuf = tr_ensure_inflate_buf();
  if (!ibuf) {
    capy_net_internal_set_error(CAPY_NET_EBUF);
    return -1;
  }
  if (enc == CAPY_HTTP_ENC_BROTLI) {
    size_t br_out = 0u;
    if (!capy_brotli_decompress) {
      capy_net_internal_set_error(CAPY_NET_EUNSUPPORTED);
      return -1;
    }
    rc = capy_brotli_decompress(body_buf, out->body_len, ibuf, max_out, &br_out);
    if (rc != 0) {
      capy_net_internal_set_error(rc == -4 || rc == -5 ? CAPY_NET_EBUF
                                                       : CAPY_NET_EHTTP);
      return -1;
    }
    if (!capy_http_inflate_ratio_ok(out->body_len, br_out, body_buf_cap)) {
      capy_net_internal_set_error(CAPY_NET_EBUF);
      return -1;
    }
    tr_copy_fast(body_buf, ibuf, br_out);
    out->body_len = br_out;
    out->content_length = br_out;
    return 0;
  }
  tinf_init();
  dst_len = (unsigned int)max_out;
  if (enc == CAPY_HTTP_ENC_GZIP) {
    rc = tinf_gzip_uncompress(ibuf, &dst_len, body_buf,
                              (unsigned int)out->body_len);
  } else if (enc == CAPY_HTTP_ENC_DEFLATE) {
    rc = tinf_zlib_uncompress(ibuf, &dst_len, body_buf,
                              (unsigned int)out->body_len);
    if (rc != TINF_OK) {
      dst_len = (unsigned int)max_out;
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
  tr_copy_fast(body_buf, ibuf, (size_t)dst_len);
  out->body_len = (size_t)dst_len;
  out->content_length = (size_t)dst_len;
  return 0;
}

/* Weak bindings preserve standalone link compatibility for legacy host tests
 * that stub only capy_tls_connect_tcp() without the ALPN extension. */
extern struct capy_tls_context *capy_tls_connect_tcp_alpn(
    int socket_fd, const char *hostname, const struct capy_tls_config *config,
    const char *const *alpn_protocols, size_t alpn_count) __attribute__((weak));
extern int capy_tls_get_security_info(
    struct capy_tls_context *ctx,
    struct capy_tls_security_info *info) __attribute__((weak));
extern int capy_tls_last_tls12_fallback_hint(void) __attribute__((weak));

int capy_http_tls_needs_v12_retry(void) {
  return (capy_tls_last_tls12_fallback_hint &&
          capy_tls_last_tls12_fallback_hint() != 0) ? 1 : 0;
}

#define CAPY_H2_SLOT_MAX      4u
#define CAPY_H2_ERR_REFUSED   7u
#define CAPY_H2_MAX_POLL_ITERS 65536u

static capy_http_poll_cb g_active_poll_cb;
static void *g_active_poll_ctx;

void capy_http_set_active_poll_cb(capy_http_poll_cb cb, void *ctx) {
  g_active_poll_cb = cb;
  g_active_poll_ctx = ctx;
}

int capy_http_check_aborted(void) {
  return (g_active_poll_cb && g_active_poll_cb(g_active_poll_ctx) != 0) ? 1 : 0;
}

struct capy_h2_slot {
  uint8_t used;
  struct capy_tls_context *tls;
  struct capy_h2_client client;
  struct capy_h2_stream_resp stream;
  struct capy_h2_header extra[CAPY_H2_MAX_HEADERS - 4u];
  char authority[CAPY_H2_VAL_MAX];
  char cl_str[32];
};

static struct capy_h2_slot g_h2_slots[CAPY_H2_SLOT_MAX];

static int tr_copy_str(char *dst, size_t cap, const char *src) {
  size_t i = 0u;
  if (!dst || cap == 0u || !src) return -1;
  while (src[i]) {
    if (i + 1u >= cap) return -1;
    dst[i] = src[i];
    i++;
  }
  dst[i] = '\0';
  return 0;
}

static int tr_append_u16(char *dst, size_t cap, size_t *pos, uint16_t v) {
  char tmp[6];
  int n = 0;
  if (v == 0u) tmp[n++] = '0';
  else {
    while (v > 0u && n < 5) {
      tmp[n++] = (char)('0' + (v % 10u));
      v = (uint16_t)(v / 10u);
    }
  }
  while (n > 0) {
    if (*pos + 1u >= cap) return -1;
    dst[(*pos)++] = tmp[--n];
  }
  return 0;
}

static int tr_append_usize(char *dst, size_t cap, size_t v) {
  char tmp[24];
  int n = 0;
  size_t pos = 0u;
  if (v == 0u) tmp[n++] = '0';
  else {
    while (v > 0u && n < (int)sizeof(tmp)) {
      tmp[n++] = (char)('0' + (v % 10u));
      v /= 10u;
    }
  }
  while (n > 0) {
    if (pos + 1u >= cap) return -1;
    dst[pos++] = tmp[--n];
  }
  dst[pos] = '\0';
  return 0;
}

static int tr_parse_content_length(const char *s, size_t *out_cl) {
  size_t v = 0u, i = 0u;
  if (!s || !s[0] || !out_cl) return -1;
  while (s[i] == ' ' || s[i] == '\t') i++;
  if (s[i] < '0' || s[i] > '9') return -1;
  while (s[i] >= '0' && s[i] <= '9') {
    size_t d = (size_t)(s[i] - '0');
    if (v > ((size_t)-1 - d) / 10u) return -1;
    v = v * 10u + d;
    i++;
  }
  while (s[i] == ' ' || s[i] == '\t') i++;
  if (s[i] != '\0') return -1;
  *out_cl = v;
  return 0;
}

static int tr_tls_read(void *ctx, uint8_t *buf, size_t len) {
  struct capy_tls_context *tls = (struct capy_tls_context *)ctx;
  if (!tls) return -1;
  return capy_tls_recv(tls, buf, len);
}

static int tr_tls_write(void *ctx, const uint8_t *buf, size_t len) {
  struct capy_tls_context *tls = (struct capy_tls_context *)ctx;
  if (!tls) return -1;
  return capy_tls_send(tls, buf, len);
}

static struct capy_h2_slot *tr_find_or_alloc_slot(struct capy_tls_context *tls,
                                                  int *out_is_new) {
  size_t i;
  struct capy_h2_io io;
  *out_is_new = 0;
  for (i = 0u; i < CAPY_H2_SLOT_MAX; ++i) {
    if (g_h2_slots[i].used && g_h2_slots[i].tls == tls)
      return &g_h2_slots[i];
  }
  for (i = 0u; i < CAPY_H2_SLOT_MAX; ++i) {
    if (!g_h2_slots[i].used) {
      g_h2_slots[i].used = 1u;
      g_h2_slots[i].tls = tls;
      io.read = tr_tls_read;
      io.write = tr_tls_write;
      io.ctx = tls;
      capy_h2_client_init(&g_h2_slots[i].client, io);
      *out_is_new = 1;
      return &g_h2_slots[i];
    }
  }
  return NULL;
}

void capy_http_h2_release_conn(struct capy_tls_context *tls) {
  size_t i;
  if (!tls) return;
  for (i = 0u; i < CAPY_H2_SLOT_MAX; ++i) {
    if (g_h2_slots[i].used && g_h2_slots[i].tls == tls) {
      g_h2_slots[i].used = 0u;
      g_h2_slots[i].tls = NULL;
      return;
    }
  }
}

int capy_http_tls_connect_with_alpn(int fd, const char *host,
                                    struct capy_tls_context **out_tls,
                                    int *out_is_h2, int offer_h2) {
  static const char *const k_alpn_h2[] = { "h2", "http/1.1" };
  static const char *const k_alpn_h1[] = { "http/1.1" };
  struct capy_tls_config cfg;
  struct capy_tls_context *tls;
  struct capy_tls_security_info info;

  if (!out_tls || !out_is_h2 || fd < 0 || !host || !host[0]) return -1;
  *out_tls = NULL;
  *out_is_h2 = 0;

  cfg.verify_peer = 1;
  cfg.ca_cert = NULL;
  cfg.ca_cert_len = 0u;
  cfg.timeout_ms = CAPY_TLS_TIMEOUT_DEFAULT_MS;

  if (capy_tls_connect_tcp_alpn) {
    tls = capy_tls_connect_tcp_alpn(
        fd, host, &cfg, offer_h2 ? k_alpn_h2 : k_alpn_h1,
        offer_h2 ? 2u : 1u);
  } else {
    tls = capy_tls_connect_tcp(fd, host, &cfg);
  }
  if (!tls) {
    capy_net_internal_set_error(
        capy_net_internal_tls_error_to_net(capy_tls_last_error()));
    return -1;
  }
  *out_tls = tls;
  if (offer_h2 && capy_tls_get_security_info &&
      capy_tls_get_security_info(tls, &info) == 0 &&
      http_streq_ci(info.alpn, "h2")) {
    *out_is_h2 = 1;
  }
  return 0;
}

static int tr_add_hdr(struct capy_h2_slot *slot, size_t *count,
                      const char *name, const char *val) {
  size_t max_extra = sizeof(slot->extra) / sizeof(slot->extra[0]);
  if (!name || !val || !val[0] || *count >= max_extra) return -1;
  if (tr_copy_str(slot->extra[*count].name, CAPY_H2_NAME_MAX, name) != 0 ||
      tr_copy_str(slot->extra[*count].value, CAPY_H2_VAL_MAX, val) != 0)
    return -1;
  (*count)++;
  return 0;
}

/* RFC 9113 §8.2.3: split combined Cookie header on ';' into separate "cookie"
 * header fields so combined cookies > 511 B fit without truncating/dropping.
 * Returns -1 if any single crumb >= CAPY_H2_VAL_MAX or slot->extra is full. */
static int tr_add_cookie_hdrs(struct capy_h2_slot *slot, size_t *ecnt,
                              const char *cookie_hdr) {
  const char *p = cookie_hdr;
  size_t max_extra = sizeof(slot->extra) / sizeof(slot->extra[0]);
  if (!cookie_hdr) return 0;
  while (*p) {
    const char *start, *end;
    size_t len, i;
    while (*p == ';' || *p == ' ' || *p == '\t') p++;
    if (!*p) break;
    start = p;
    while (*p && *p != ';') p++;
    end = p;
    while (end > start && (end[-1] == ' ' || end[-1] == '\t')) end--;
    len = (size_t)(end - start);
    if (len == 0u) continue;
    if (len >= CAPY_H2_VAL_MAX || *ecnt >= max_extra) return -1;
    if (tr_copy_str(slot->extra[*ecnt].name, CAPY_H2_NAME_MAX, "cookie") != 0)
      return -1;
    for (i = 0u; i < len; ++i) slot->extra[*ecnt].value[i] = start[i];
    slot->extra[*ecnt].value[len] = '\0';
    (*ecnt)++;
  }
  return 0;
}

static int tr_h2_allowed_hdr(const char *name) {
  return !(http_streq_ci(name, "Connection") ||
           http_streq_ci(name, "Keep-Alive") ||
           http_streq_ci(name, "Proxy-Connection") ||
           http_streq_ci(name, "Transfer-Encoding") ||
           http_streq_ci(name, "Upgrade") ||
           http_streq_ci(name, "Host"));
}

static int tr_build_authority(const struct capy_url_parts *u,
                              char *out, size_t cap) {
  size_t pos = 0u;
  if (tr_copy_str(out, cap, u->host) != 0) return -1;
  while (out[pos]) pos++;
  if (u->port != 0u && u->port != (u->is_https ? 443u : 80u)) {
    if (pos + 1u >= cap) return -1;
    out[pos++] = ':';
    if (tr_append_u16(out, cap, &pos, u->port) != 0) return -1;
    out[pos] = '\0';
  }
  return 0;
}

static int tr_map_h2_response(const struct capy_h2_stream_resp *st,
                              int is_head,
                              struct capy_http_response *out) {
  size_t i;
  int cl_seen = 0;
  size_t parsed_cl = 0u;
  out->status_code = st->status_code;
  out->header_count = 0;
  out->location[0] = '\0';
  out->content_disposition[0] = '\0';
  out->content_encoding[0] = '\0';
  out->content_length = 0u;
  out->body_len = st->body_len;
  out->truncated = 0;

  if (out->status_code < 100 || out->status_code > 599) return -1;
  for (i = 0u; i < st->header_count; ++i) {
    const char *n = st->headers[i].name;
    const char *v = st->headers[i].value;
    if (http_streq_ci(n, "location")) {
      (void)tr_copy_str(out->location, sizeof(out->location), v);
    } else if (http_streq_ci(n, "content-disposition")) {
      (void)tr_copy_str(out->content_disposition,
                        sizeof(out->content_disposition), v);
    } else if (http_streq_ci(n, "content-encoding")) {
      (void)tr_copy_str(out->content_encoding,
                        sizeof(out->content_encoding), v);
    } else if (http_streq_ci(n, "content-length")) {
      size_t val = 0u;
      if (tr_parse_content_length(v, &val) != 0) return -1;
      if (cl_seen && val != parsed_cl) return -1;
      cl_seen = 1;
      parsed_cl = val;
    }
    if (out->header_count < CAPY_HTTP_MAX_HEADERS) {
      struct capy_http_header *dst = &out->headers[out->header_count];
      if (tr_copy_str(dst->name, sizeof(dst->name), n) == 0 &&
          tr_copy_str(dst->value, sizeof(dst->value), v) == 0) {
        out->header_count++;
      }
    }
  }
  if (is_head || out->status_code == 204 || out->status_code == 304) {
    out->content_length = 0u;
    out->body_len = 0u;
    return 0;
  }
  if (cl_seen) {
    if (st->body_len != parsed_cl) return -1;
    out->content_length = parsed_cl;
  } else {
    out->content_length = st->body_len;
  }
  return 0;
}

int capy_http_h2_exchange(struct capy_http_client_conn *conn,
                          const struct capy_url_parts *u,
                          const struct capy_http_request_opts *opts,
                          int reused_conn,
                          uint8_t *body_buf, size_t body_buf_cap,
                          struct capy_http_response *out,
                          int *out_keep_conn) {
  struct capy_h2_slot *slot;
  const char *method = (opts && opts->method && opts->method[0])
                           ? opts->method
                           : "GET";
  const char *ua = (opts && opts->user_agent && opts->user_agent[0])
                       ? opts->user_agent
                       : "Mozilla/5.0 (X11; CapyOS) CapyBrowser/1.0";
  int idempotent = (http_streq_ci(method, "GET") ||
                    http_streq_ci(method, "HEAD")) &&
                   (!opts || opts->body_len == 0u);
  int is_new = 0, rc;
  size_t ecnt = 0u, iters = 0u;
  uint32_t sid = 0u;

  if (out_keep_conn) *out_keep_conn = 0;
  if (!conn || !conn->tls || !u || !out || (!body_buf && body_buf_cap > 0u)) {
    capy_net_internal_set_error(CAPY_NET_EINVAL);
    return CAPY_HTTP_TR_ERR;
  }
  slot = tr_find_or_alloc_slot(conn->tls, &is_new);
  if (!slot) {
    return idempotent ? CAPY_HTTP_TR_FALLBACK_H1 : CAPY_HTTP_TR_ERR;
  }
  if (tr_build_authority(u, slot->authority, sizeof(slot->authority)) != 0) {
    capy_net_internal_set_error(CAPY_NET_EPARSE);
    return CAPY_HTTP_TR_ERR;
  }
  if (opts && opts->header_count > 0 &&
      !http_req_headers_valid(opts->headers, opts->header_count)) {
    capy_net_internal_set_error(CAPY_NET_EPARSE);
    return CAPY_HTTP_TR_ERR;
  }

  (void)tr_add_hdr(slot, &ecnt, "user-agent", ua);
  (void)tr_add_hdr(slot, &ecnt, "accept", "*/*");
  (void)tr_add_hdr(slot, &ecnt, "accept-encoding",
                   capy_http_accept_encoding(opts && opts->accept_gzip));
  if (opts && opts->privacy_headers) {
    (void)tr_add_hdr(slot, &ecnt, "dnt", "1");
    (void)tr_add_hdr(slot, &ecnt, "sec-gpc", "1");
  }
  if (opts && opts->cookie_header && opts->cookie_header[0]) {
    if (tr_add_cookie_hdrs(slot, &ecnt, opts->cookie_header) != 0) {
      if (idempotent) return CAPY_HTTP_TR_FALLBACK_H1;
      capy_net_internal_set_error(CAPY_NET_EBUF);
      return CAPY_HTTP_TR_ERR;
    }
  }
  if (opts && opts->headers) {
    int i;
    for (i = 0; i < opts->header_count; ++i) {
      if (!tr_h2_allowed_hdr(opts->headers[i].name)) continue;
      if (tr_add_hdr(slot, &ecnt, opts->headers[i].name,
                     opts->headers[i].value) != 0) {
        capy_net_internal_set_error(CAPY_NET_EBUF);
        return CAPY_HTTP_TR_ERR;
      }
    }
  }
  if (opts && opts->body_len > 0u) {
    const char *ct = (opts->content_type && opts->content_type[0])
                         ? opts->content_type
                         : "application/x-www-form-urlencoded";
    if (tr_add_hdr(slot, &ecnt, "content-type", ct) != 0 ||
        tr_append_usize(slot->cl_str, sizeof(slot->cl_str), opts->body_len) != 0 ||
        tr_add_hdr(slot, &ecnt, "content-length", slot->cl_str) != 0) {
      capy_net_internal_set_error(CAPY_NET_EBUF);
      return CAPY_HTTP_TR_ERR;
    }
  }

  slot->client.stream_consumed = 0u;
  capy_h2_client_set_poll(&slot->client, g_active_poll_cb, g_active_poll_ctx);
  rc = capy_h2_client_open_stream(
      &slot->client, method, "https", slot->authority,
      u->path[0] ? u->path : "/", slot->extra, ecnt,
      opts ? opts->body : NULL, opts ? opts->body_len : 0u, &sid);
  if (rc == CAPY_H2C_ERR_GOAWAY) {
    return idempotent ? CAPY_HTTP_TR_FALLBACK_H1 : CAPY_HTTP_TR_ERR;
  }
  if (rc != CAPY_H2C_OK) {
    capy_net_internal_set_error(CAPY_NET_ESEND);
    return (reused_conn && idempotent) ? CAPY_HTTP_TR_FALLBACK_H1
                                       : CAPY_HTTP_TR_ERR;
  }

  slot->stream.stream_id = sid;
  slot->stream.status_code = 0;
  slot->stream.headers_done = 0;
  slot->stream.done = 0;
  slot->stream.reset = 0;
  slot->stream.reset_error = 0u;
  slot->stream.header_count = 0u;
  slot->stream.body = body_buf;
  slot->stream.body_len = 0u;
  slot->stream.body_cap = body_buf_cap;
  slot->stream.send_window = CAPY_H2_DEFAULT_WINDOW;
  slot->stream.recv_window = CAPY_H2_DEFAULT_WINDOW;

  /* Check for dynamic-table / header-block / framing error before headers_done
   * on an idempotent request: retry cleanly over ALPN http/1.1 without ever
   * weakening TLS peer verification. */
  while (!slot->stream.done && iters++ < CAPY_H2_MAX_POLL_ITERS) {
    if (g_active_poll_cb && g_active_poll_cb(g_active_poll_ctx) != 0) {
      capy_net_internal_set_error(CAPY_NET_EABORTED);
      return CAPY_HTTP_TR_ABORTED;
    }
    rc = capy_h2_client_poll_frame(&slot->client, &slot->stream, 1u);
    if (rc == CAPY_H2C_ERR_ABORTED) {
      capy_net_internal_set_error(CAPY_NET_EABORTED);
      return CAPY_HTTP_TR_ABORTED;
    }
    if (rc == CAPY_H2C_OK) {
      if (slot->client.conn.goaway_received && !slot->stream.done &&
          sid > slot->client.conn.goaway_last_stream) {
        capy_h2_set_last_diag(CAPY_H2_DIAG_FALLBACK_H1, CAPY_H2_FRAME_GOAWAY, sid);
        return idempotent ? CAPY_HTTP_TR_FALLBACK_H1 : CAPY_HTTP_TR_ERR;
      }
      continue;
    }
    if (rc == CAPY_H2C_EOF) {
      if (!slot->stream.headers_done && idempotent) {
        capy_h2_set_last_diag(CAPY_H2_DIAG_FALLBACK_H1, 0u, 0u);
        return CAPY_HTTP_TR_FALLBACK_H1;
      }
      capy_net_internal_set_error(CAPY_NET_EHTTP);
      return CAPY_HTTP_TR_ERR;
    }
    if (!slot->stream.headers_done && idempotent &&
        ((reused_conn &&
          (rc == CAPY_H2C_ERR_IO || rc == CAPY_H2C_ERR_PROTO ||
           rc == CAPY_H2C_ERR_OVERFLOW)) ||
         (!reused_conn &&
          (rc == CAPY_H2C_ERR_PROTO || rc == CAPY_H2C_ERR_OVERFLOW)))) {
      return CAPY_HTTP_TR_FALLBACK_H1;
    }
    capy_net_internal_set_error(rc == CAPY_H2C_ERR_OVERFLOW ? CAPY_NET_EBUF
                                                            : CAPY_NET_EHTTP);
    return CAPY_HTTP_TR_ERR;
  }
  if (!slot->stream.done) {
    capy_net_internal_set_error(CAPY_NET_ERECV);
    return CAPY_HTTP_TR_ERR;
  }
  if (slot->stream.reset) {
    uint32_t re = slot->stream.reset_error;
    if (!slot->stream.headers_done && idempotent &&
        (re == CAPY_H2_ERR_REFUSED ||
         (reused_conn && (re == 0u || re == 8u || re == 11u)))) {
      return CAPY_HTTP_TR_FALLBACK_H1;
    }
    capy_net_internal_set_error(CAPY_NET_EHTTP);
    return CAPY_HTTP_TR_ERR;
  }
  if (!slot->stream.headers_done && reused_conn && idempotent) {
    return CAPY_HTTP_TR_FALLBACK_H1;
  }
  if (tr_map_h2_response(&slot->stream, http_streq_ci(method, "HEAD"),
                         out) != 0) {
    capy_h2_set_last_diag(CAPY_H2_DIAG_CL_MISMATCH, CAPY_H2_FRAME_HEADERS,
                          (uint32_t)slot->stream.body_len);
    capy_net_internal_set_error(CAPY_NET_EHTTP);
    return CAPY_HTTP_TR_ERR;
  }
  if (out_keep_conn) {
    *out_keep_conn = slot->client.conn.goaway_received ? 0 : 1;
  }
  return CAPY_HTTP_TR_OK;
}

/*
 * userland/bin/capybrowse/browser_fetch.c — see browser_fetch.h.
 *
 * Multi-fetch browser fetch runtime: the persistent http_session (cache +
 * cookie jar) driven over the real ring-3 transport (capy_http_get_with_headers).
 * Freestanding: no host libc, only bounded local string helpers.
 */

#include "browser_fetch.h"
#include "browser_fetch_internal.h"

#include "capylibc-net/capy_net.h" /* capy_url_parse, capy_http_get_with_headers */

#include <stddef.h>
#include <stdint.h>

#if defined(__STDC_HOSTED__) && (__STDC_HOSTED__ == 1)
#include <stdlib.h>
#define BF_HOST_BUILD 1
#else
#include <capylibc/capylibc.h>
#define BF_HOST_BUILD 0
#endif

/* === bounded string helpers (freestanding) =================== */

/* Copy NUL-terminated `src` into `dst` (capacity `cap`, incl. terminator).
 * Returns 1 if it fit, 0 (and writes nothing) if it would overflow — callers
 * skip an over-long header rather than emit a truncated one. */
static int bf_copy_field(char *dst, size_t cap, const char *src) {
  size_t i;
  if (cap == 0) return 0;
  for (i = 0; i < cap && src[i]; i++) {}
  if (i == cap) return 0;
  for (size_t j = 0; j <= i; j++) dst[j] = src[j];
  return 1;
}

static int bf_streq_ci(const char *a, const char *b) {
  while (*a && *b) {
    char ca = *a, cb = *b;
    if (ca >= 'A' && ca <= 'Z') ca = (char)(ca + 32);
    if (cb >= 'A' && cb <= 'Z') cb = (char)(cb + 32);
    if (ca != cb) return 0;
    a++; b++;
  }
  return *a == '\0' && *b == '\0';
}

/* Append NUL-terminated `s` into buf at *pos (bounded). Returns 0 / -1. */
static int bf_append(char *buf, size_t cap, size_t *pos, const char *s) {
  while (*s) {
    if (*pos + 1 >= cap) return -1;
    buf[(*pos)++] = *s++;
  }
  return 0;
}

static int bf_append_u16(char *buf, size_t cap, size_t *pos, uint16_t v) {
  char tmp[6];
  int n = 0;
  if (v == 0) tmp[n++] = '0';
  else
    while (v > 0 && n < 5) { tmp[n++] = (char)('0' + (v % 10)); v /= 10; }
  while (n > 0) {
    if (*pos + 1 >= cap) return -1;
    buf[(*pos)++] = tmp[--n];
  }
  return 0;
}

/* === public API ============================================== */

/* Extract the scheme token (before ':') of a raw URL and classify it. A token
 * longer than the buffer, or a URL with no ':', is HTTP_SCHEME_OTHER. */
static enum http_url_scheme bf_url_scheme(const char *url) {
  char tok[16];
  size_t i = 0;
  if (!url) return HTTP_SCHEME_OTHER;
  while (url[i] && url[i] != ':' && url[i] != '/') {
    if (i + 1 >= sizeof(tok)) return HTTP_SCHEME_OTHER;
    tok[i] = url[i];
    i++;
  }
  if (url[i] != ':') return HTTP_SCHEME_OTHER; /* no scheme delimiter */
  tok[i] = '\0';
  return http_fetch_classify_scheme(tok);
}

/* Compose "scheme://host[:port]/path" into buf (bounded). The scheme-default
 * port (80 http / 443 https) is omitted; other ports are emitted. Returns the
 * length (>0) or -1 on overflow. */
static int bf_compose_url(char *buf, size_t cap, int is_https, const char *host,
                          uint16_t port, const char *path) {
  size_t pos = 0;
  if (!buf || !host || cap < 8) return -1;
  if (bf_append(buf, cap, &pos, is_https ? "https://" : "http://") != 0)
    return -1;
  if (bf_append(buf, cap, &pos, host) != 0) return -1;
  if (port != 0 && port != (is_https ? 443 : 80)) {
    if (pos + 1 >= cap) return -1;
    buf[pos++] = ':';
    if (bf_append_u16(buf, cap, &pos, port) != 0) return -1;
  }
  if (bf_append(buf, cap, &pos, (path && path[0]) ? path : "/") != 0) return -1;
  buf[pos] = '\0';
  return (int)pos;
}

/* P13: lazy per-context wire response and cookie scratch (no shared global
 * overwritten across concurrent browser_fetch_ctx instances; off ring-3 stack). */
static struct capy_http_response *bf_ensure_wire_resp(struct browser_fetch_ctx *ctx) {
  if (!ctx) return NULL;
  if (ctx->wire_resp) return (struct capy_http_response *)ctx->wire_resp;
#if BF_HOST_BUILD
  ctx->wire_resp = calloc(1u, sizeof(struct capy_http_response));
#else
  {
    void *p = capy_mmap(NULL, sizeof(struct capy_http_response),
                        CAPY_PROT_READ | CAPY_PROT_WRITE, 0u);
    if (p && p != (void *)-1) ctx->wire_resp = p;
  }
#endif
  return (struct capy_http_response *)ctx->wire_resp;
}

static char *bf_ensure_cookie_buf(struct browser_fetch_ctx *ctx) {
  if (!ctx) return NULL;
  if (ctx->cookie_buf) return ctx->cookie_buf;
#if BF_HOST_BUILD
  ctx->cookie_buf = (char *)calloc(1u, HTTP_COOKIE_HEADER_MAX);
#else
  {
    void *p = capy_mmap(NULL, HTTP_COOKIE_HEADER_MAX,
                        CAPY_PROT_READ | CAPY_PROT_WRITE, 0u);
    if (p && p != (void *)-1) ctx->cookie_buf = (char *)p;
  }
#endif
  return ctx->cookie_buf;
}

static int bf_build_origin(const char *url, char *out, size_t cap) {
  struct capy_url_parts u;
  size_t pos = 0u;
  if (!out || cap == 0u) return 0;
  out[0] = '\0';
  if (!url || capy_url_parse(url, &u) != 0) return 0;
  for (size_t i = 0; u.host[i]; ++i)
    if (u.host[i] >= 'A' && u.host[i] <= 'Z') u.host[i] += 'a' - 'A';
  if (bf_append(out, cap, &pos, u.is_https ? "https://" : "http://") != 0 ||
      bf_append(out, cap, &pos, u.host) != 0)
    return 0;
  if (u.port != 0u && u.port != (u.is_https ? 443u : 80u)) {
    if (pos + 1u >= cap) return 0;
    out[pos++] = ':';
    if (bf_append_u16(out, cap, &pos, u.port) != 0) return 0;
  }
  out[pos] = '\0';
  return 1;
}

int browser_fetch_origin(const char *url, char *out, size_t cap) {
  if (bf_build_origin(url, out, cap)) return 1;
  if (out && cap) out[0] = '\0';
  return 0;
}

static void bf_add_hdr(struct capy_http_header *chs, int *n, int cap,
                       const char *name, const char *val) {
  if (!chs || !n || *n >= cap || !name || !val || !val[0]) return;
  if (!bf_copy_field(chs[*n].name, sizeof(chs[*n].name), name)) return;
  if (!bf_copy_field(chs[*n].value, sizeof(chs[*n].value), val)) return;
  (*n)++;
}

static const char *bf_prepare_req_hdrs(struct browser_fetch_ctx *ctx,
                                       const struct capy_url_parts *u,
                                       const char *url, int is_top_nav,
                                       int is_post, int is_js_cors,
                                       struct capy_http_header *chs, int *n,
                                       long now) {
  int same_site = !is_js_cors, same_origin = !is_js_cors;
  const char *cookie_hdr = NULL;
  if (ctx->page_origin_host[0] != '\0') {
    struct capy_url_parts page;
    same_site = capy_url_parse(ctx->page_url, &page) == 0 &&
                page.is_https == u->is_https &&
                http_privacy_is_same_site(page.host, u->host);
    same_origin = same_site && page.port == u->port &&
                  bf_streq_ci(page.host, u->host);
  }
  if ((is_js_cors && !same_origin) ||
      (!same_site && ctx->privacy_mode == HTTP_PRIVACY_STRICT)) {
    ctx->privacy.third_party_cookies_blocked++;
  } else {
    char *cbuf = bf_ensure_cookie_buf(ctx);
    size_t clen = cbuf ? http_cookie_jar_header_ex(
        &ctx->session.jar, u->host, u->path[0] ? u->path : "/", u->is_https,
        same_site, is_top_nav && !is_post, 0, now, cbuf,
        HTTP_COOKIE_HEADER_MAX) : 0u;
    if (clen > 0u) cookie_hdr = cbuf;
    else if (!same_site) ctx->privacy.third_party_cookies_blocked++;
  }
  if (ctx->page_url[0] != '\0') {
    char ref_buf[CAPY_HTTP_MAX_HEADER_VALUE];
    if (http_privacy_compute_referer(ctx->privacy_mode, ctx->page_url, url,
                                     ref_buf, sizeof(ref_buf)))
      bf_add_hdr(chs, n, CAPY_HTTP_MAX_HEADERS, "Referer", ref_buf);
    if ((is_post || (is_js_cors && !same_origin)) &&
        !(ctx->privacy_mode == HTTP_PRIVACY_STRICT && !same_origin)) {
      char orig[CAPY_HTTP_MAX_HEADER_VALUE];
      if (bf_build_origin(ctx->page_url, orig, sizeof(orig)))
        bf_add_hdr(chs, n, CAPY_HTTP_MAX_HEADERS, "Origin", orig);
    }
  }
  bf_add_hdr(chs, n, CAPY_HTTP_MAX_HEADERS, "Sec-Fetch-Site",
             ctx->page_origin_host[0] == '\0' ? "none"
             : same_origin                    ? "same-origin"
             : same_site                      ? "same-site"
                                              : "cross-site");
  bf_add_hdr(chs, n, CAPY_HTTP_MAX_HEADERS, "Sec-Fetch-Mode",
             is_top_nav ? "navigate" : is_js_cors ? "cors" : "no-cors");
  bf_add_hdr(chs, n, CAPY_HTTP_MAX_HEADERS, "Sec-Fetch-Dest",
             is_top_nav ? "document" : "empty");
  return cookie_hdr;
}

int browser_fetch_same_origin(const char *a, const char *b) {
  char orig_a[CAPY_HTTP_MAX_HEADER_VALUE], orig_b[CAPY_HTTP_MAX_HEADER_VALUE];
  return bf_build_origin(a, orig_a, sizeof(orig_a)) &&
         bf_build_origin(b, orig_b, sizeof(orig_b)) && bf_streq_ci(orig_a, orig_b);
}

int browser_fetch_cors_allowed(const struct browser_fetch_ctx *ctx,
                               const char *target_url,
                               const struct http_response *resp) {
  char page_orig[CAPY_HTTP_MAX_HEADER_VALUE];
  char target_orig[CAPY_HTTP_MAX_HEADER_VALUE];
  uint32_t i;
  const char *allow = NULL;
  if (!ctx || !ctx->page_url[0] || !target_url) return 0;
  if (!bf_build_origin(ctx->page_url, page_orig, sizeof(page_orig))) return 0;
  if (!bf_build_origin(target_url, target_orig, sizeof(target_orig))) return 0;
  if (bf_streq_ci(page_orig, target_orig)) return 1;
  if (!resp) return 0;
  for (i = 0u; i < resp->header_count && i < HTTP_MAX_HEADERS; ++i) {
    if (bf_streq_ci(resp->headers[i].name, "Access-Control-Allow-Origin")) {
      if (allow) return 0;
      allow = resp->headers[i].value;
    }
  }
  if (!allow) return 0;
  if (allow[0] == '*' && !allow[1]) return 1;
  for (i = 0; page_orig[i]; i++) if (allow[i] != page_orig[i]) return 0;
  return allow[i] == '\0';
}

void browser_fetch_init(struct browser_fetch_ctx *ctx) {
  if (!ctx) return;
  http_session_init(&ctx->session);
  http_hsts_init(&ctx->hsts);
  http_csp_init(&ctx->csp);
  ctx->privacy.trackers_blocked = 0u;
  ctx->privacy.params_stripped = 0u;
  ctx->privacy.third_party_cookies_blocked = 0u;
  ctx->privacy.ssrf_blocked = 0u;
  ctx->privacy.csp_blocked = 0u;
  ctx->privacy.dangerous_scheme_blocked = 0u;
  ctx->privacy_mode = HTTP_PRIVACY_STANDARD;
  ctx->page_origin_host[0] = '\0';
  ctx->page_url[0] = '\0';
  ctx->last_content_disposition[0] = '\0';
  ctx->transport_calls = 0;
  ctx->last_now = 0L;
}

uint8_t *browser_fetch_ensure_body(struct browser_fetch_ctx *ctx) {
  if (!ctx) return NULL;
  if (ctx->fetch_body && ctx->fetch_body_cap >= BROWSER_FETCH_BODY_MAX)
    return ctx->fetch_body;
#if BF_HOST_BUILD
  ctx->fetch_body = (uint8_t *)calloc(1u, BROWSER_FETCH_BODY_MAX);
#else
  {
    void *p = capy_mmap(NULL, BROWSER_FETCH_BODY_MAX,
                        CAPY_PROT_READ | CAPY_PROT_WRITE, 0u);
    if (p && p != (void *)-1) ctx->fetch_body = (uint8_t *)p;
  }
#endif
  ctx->fetch_body_cap = ctx->fetch_body ? BROWSER_FETCH_BODY_MAX : 0u;
  return ctx->fetch_body;
}

int browser_fetch_build_url(const struct http_request *req, char *buf,
                            size_t cap) {
  if (!req) return -1;
  return bf_compose_url(buf, cap, req->use_tls, req->host, req->port, req->path);
}

enum http_fetch_decision browser_fetch_plan(struct browser_fetch_ctx *ctx,
                                            const char *url, long now,
                                            char *eff, size_t eff_cap,
                                            int *hsts_required) {
  struct capy_url_parts u;
  enum http_url_scheme scheme;
  enum http_fetch_decision dec;
  int force_https = 0;

  if (hsts_required) *hsts_required = 0;
  if (!ctx || !url || !eff || eff_cap < 8) return HTTP_FETCH_BLOCK;
  /* capy_url_parse only accepts http/https; any other top-level scheme (file:,
   * ftp:, ...) is rejected here and treated as BLOCK. */
  if (capy_url_parse(url, &u) != 0) return HTTP_FETCH_BLOCK;
  scheme = u.is_https ? HTTP_SCHEME_HTTPS : HTTP_SCHEME_HTTP;

  /* HSTS: a known host (or a parent with includeSubDomains) forces https and
   * makes the upgrade mandatory (no http fallback). */
  if (http_hsts_should_upgrade(&ctx->hsts, u.host, now)) {
    force_https = 1;
    if (hsts_required) *hsts_required = 1;
  }

  dec = http_fetch_policy_navigation(scheme); /* https->ALLOW, http->UPGRADE */
  if (force_https && scheme == HTTP_SCHEME_HTTP) dec = HTTP_FETCH_UPGRADE;
  if (dec == HTTP_FETCH_BLOCK) return HTTP_FETCH_BLOCK;

  if (dec == HTTP_FETCH_UPGRADE) {
    /* Swap to https; an http-default port (80) becomes the https default. */
    uint16_t p = (u.port == 80) ? 443 : u.port;
    if (bf_compose_url(eff, eff_cap, 1, u.host, p, u.path) < 0)
      return HTTP_FETCH_BLOCK;
    return HTTP_FETCH_UPGRADE;
  }
  if (bf_compose_url(eff, eff_cap, u.is_https, u.host, u.port, u.path) < 0)
    return HTTP_FETCH_BLOCK;
  return HTTP_FETCH_ALLOW;
}

int browser_fetch_subresource_allowed(int page_secure, const char *suburl) {
  enum http_url_scheme s;
  if (!suburl) return 0;
  s = bf_url_scheme(suburl);
  return http_fetch_policy_subresource(page_secure ? 1 : 0, s) ==
         HTTP_FETCH_ALLOW;
}

int browser_fetch_fill_request(const char *url, struct http_request *req) {
  struct capy_url_parts u;
  size_t i;
  if (!url || !req) return -1;
  if (capy_url_parse(url, &u) != 0) return -1;
  req->method = HTTP_GET;
  req->use_tls = u.is_https;
  req->port = u.port;
  req->header_count = 0;
  req->body = NULL;
  req->body_len = 0;
  req->timeout_ms = 0;
  for (i = 0; i + 1 < sizeof(req->host) && u.host[i]; i++) req->host[i] = u.host[i];
  req->host[i] = '\0';
  for (i = 0; i + 1 < sizeof(req->path) && u.path[i]; i++) req->path[i] = u.path[i];
  req->path[i] = '\0';
  return 0;
}

/* Real ring-3 transport: http_cache_fetch_fn that builds the URL, forwards the
 * cache/cookie request headers, calls capy_http_get_with_headers, and maps the
 * userland response back to the kernel http_response model. */
static int browser_fetch_real_transport(const struct http_request *req,
                                         struct http_response *resp,
                                         void *vctx) {
  struct browser_fetch_ctx *ctx = (struct browser_fetch_ctx *)vctx;
  char url[BROWSER_FETCH_URL_MAX];
  struct capy_http_header chs[CAPY_HTTP_MAX_HEADERS];
  struct capy_url_parts u;
  const char *cookie_hdr = NULL;
  uint32_t i;
  int n = 0;

  if (!ctx) return -1;
  ctx->transport_calls++;
  if (browser_fetch_build_url(req, url, sizeof(url)) < 0) return -1;
  if (capy_url_parse(url, &u) != 0) return -1;

  for (i = 0; i < req->header_count && n < CAPY_HTTP_MAX_HEADERS; i++) {
    if (bf_streq_ci(req->headers[i].name, "Cookie")) continue;
    bf_add_hdr(chs, &n, CAPY_HTTP_MAX_HEADERS, req->headers[i].name,
               req->headers[i].value);
  }
  cookie_hdr = bf_prepare_req_hdrs(ctx, &u, url, 1, 0, 0, chs, &n,
                                   ctx->last_now);

  if (!browser_fetch_ensure_body(ctx)) return -1;
  {
    struct capy_http_response *wresp = bf_ensure_wire_resp(ctx);
    if (!wresp) return -1;
#ifdef CAPYOS_HTTP_CLIENT_EX
    {
      struct capy_http_request_opts opts;
      opts.method = "GET";
      opts.headers = chs;
      opts.header_count = n;
      opts.body = NULL;
      opts.body_len = 0u;
      opts.content_type = NULL;
      opts.user_agent = "Mozilla/5.0 (X11; CapyOS) CapyBrowser/1.0";
      opts.accept_gzip = 1;
      opts.privacy_headers = 1;
      opts.cookie_header = cookie_hdr;
      if (capy_http_exchange(url, &opts, ctx->fetch_body,
                             ctx->fetch_body_cap, wresp) != 0)
        return -1;
    }
#else
    (void)cookie_hdr;
    if (capy_http_get_with_headers(url, chs, n, ctx->fetch_body,
                                   ctx->fetch_body_cap, wresp) != 0)
      return -1;
#endif
    (void)bf_copy_field(ctx->last_content_disposition,
                        sizeof(ctx->last_content_disposition),
                        wresp->content_disposition);
    if (browser_fetch_map_wire_response(wresp, ctx->fetch_body, resp) != 0)
      return -1;
  }
  /* http_session_fetch already collects Set-Cookie on network redirects. */
  return 0;
}

int browser_fetch_map_wire_response(const struct capy_http_response *wire,
                                    uint8_t *body,
                                    struct http_response *resp) {
  uint32_t i;
  if (!resp) return -1;
  /* Always clear externally observable state first. A failed/truncated fetch
   * must never leave a prior response available for caching or rendering. */
  resp->status_code = 0;
  resp->body = NULL;
  resp->body_len = 0u;
  resp->content_length = 0u;
  resp->content_length_present = 0;
  resp->connection_close = 0;
  resp->connection_keep_alive = 0;
  resp->chunked = 0;
  resp->truncated = 0;
  resp->header_count = 0u;
  resp->location[0] = '\0';
  if (!wire || wire->header_count < 0 || wire->header_count > CAPY_HTTP_MAX_HEADERS ||
      (!body && wire->body_len != 0u)) return -1;
  if (wire->location[0] != '\0' &&
      !bf_copy_field(resp->location, sizeof(resp->location), wire->location))
    return -1;

  resp->status_code = wire->status_code;
  resp->body = body;
  resp->body_len = wire->body_len;
  resp->content_length = wire->content_length;
  resp->truncated = wire->truncated ? 1 : 0;
  for (i = 0; i < (uint32_t)wire->header_count &&
              resp->header_count < HTTP_MAX_HEADERS;
       i++) {
    struct http_header *dst = &resp->headers[resp->header_count];
    if (!bf_copy_field(dst->name, sizeof(dst->name), wire->headers[i].name))
      continue;
    if (!bf_copy_field(dst->value, sizeof(dst->value), wire->headers[i].value))
      continue;
    if (bf_streq_ci(dst->name, "Location") && resp->location[0] == '\0')
      (void)bf_copy_field(resp->location, sizeof(resp->location), dst->value);
    if (bf_streq_ci(dst->name, "Content-Length"))
      resp->content_length_present = 1;
    if (bf_streq_ci(dst->name, "Connection")) {
      if (bf_streq_ci(dst->value, "close")) resp->connection_close = 1;
      if (bf_streq_ci(dst->value, "keep-alive"))
        resp->connection_keep_alive = 1;
    }
    resp->header_count++;
  }
  return 0;
}

int browser_fetch_get_with_transport(struct browser_fetch_ctx *ctx,
                                      const char *url,
                                      struct http_response *resp, long now,
                                      http_cache_fetch_fn fetch, void *fctx) {
  struct http_request req;
  int r;
  uint32_t i;
  if (!ctx || !url || !resp || !fetch) return HTTP_CACHE_RESULT_ERROR;
  if (browser_fetch_fill_request(url, &req) != 0) return HTTP_CACHE_RESULT_ERROR;
  ctx->last_now = now;
  r = http_session_fetch(&ctx->session, &req, resp, now, fetch, fctx);
  /* Harvest Strict-Transport-Security: a valid header received over a secure
   * connection registers the host so a later http navigation is forced to https
   * (http_hsts_process_header ignores it over http / without max-age). */
  if (r == HTTP_CACHE_RESULT_MISS_FETCHED || r == HTTP_CACHE_RESULT_REFETCHED ||
      r == HTTP_CACHE_RESULT_REVALIDATED) {
    for (i = 0; i < resp->header_count; i++) {
      if (bf_streq_ci(resp->headers[i].name, "Strict-Transport-Security")) {
        http_hsts_process_header(&ctx->hsts, req.host, resp->headers[i].value,
                                 req.use_tls, now);
        break;
      }
    }
  }
  return r;
}

int browser_fetch_get_reload_with_transport(
    struct browser_fetch_ctx *ctx, const char *url,
    struct http_response *resp, long now, http_cache_fetch_fn fetch,
    void *fctx) {
  struct http_request req;
  if (!ctx || !url || !resp || !fetch) return HTTP_CACHE_RESULT_ERROR;
  if (browser_fetch_fill_request(url, &req) != 0)
    return HTTP_CACHE_RESULT_ERROR;
  (void)http_cache_invalidate(&ctx->session.cache, &req);
  return browser_fetch_get_with_transport(ctx, url, resp, now, fetch, fctx);
}

int browser_fetch_get(struct browser_fetch_ctx *ctx, const char *url,
                      struct http_response *resp, long now) {
  return browser_fetch_get_with_transport(ctx, url, resp, now,
                                           browser_fetch_real_transport, ctx);
}

int browser_fetch_get_reload(struct browser_fetch_ctx *ctx, const char *url,
                             struct http_response *resp, long now) {
  return browser_fetch_get_reload_with_transport(
      ctx, url, resp, now, browser_fetch_real_transport, ctx);
}

void browser_fetch_set_document_context(struct browser_fetch_ctx *ctx,
                                        const char *page_url,
                                        const struct http_response *resp) {
  struct capy_url_parts u;
  uint32_t i;
  if (!ctx) return;
  http_csp_init(&ctx->csp);
  ctx->page_origin_host[0] = '\0';
  ctx->page_url[0] = '\0';
  if (page_url && page_url[0]) {
    (void)bf_copy_field(ctx->page_url, sizeof(ctx->page_url), page_url);
    if (capy_url_parse(page_url, &u) == 0) {
      (void)bf_copy_field(ctx->page_origin_host, sizeof(ctx->page_origin_host),
                          u.host);
    }
  }
  if (resp) {
    for (i = 0u; i < resp->header_count && i < HTTP_MAX_HEADERS; ++i) {
      if (bf_streq_ci(resp->headers[i].name, "Content-Security-Policy")) {
        http_csp_parse_header(&ctx->csp, resp->headers[i].value);
      }
    }
  }
}

int browser_fetch_subresource_allowed_ex(struct browser_fetch_ctx *ctx,
                                         int page_secure,
                                         enum http_csp_directive directive,
                                         const char *suburl) {
  struct capy_url_parts u;
  if (!suburl || !suburl[0]) return 0;
  if (!browser_fetch_subresource_allowed(page_secure, suburl)) {
    if (ctx) ctx->privacy.dangerous_scheme_blocked++;
    return 0;
  }
  if (capy_url_parse(suburl, &u) == 0) {
    if (http_privacy_is_tracker_host(u.host)) {
      if (ctx) ctx->privacy.trackers_blocked++;
      return 0;
    }
    if (ctx && ctx->page_origin_host[0] != '\0' &&
        !http_privacy_ssrf_allowed(ctx->page_origin_host, u.host)) {
      ctx->privacy.ssrf_blocked++;
      return 0;
    }
    if (ctx && ctx->privacy_mode == HTTP_PRIVACY_STRICT &&
        ctx->page_origin_host[0] != '\0' &&
        !http_privacy_is_same_site(ctx->page_origin_host, u.host)) {
      ctx->privacy.trackers_blocked++;
      return 0;
    }
  }
  if (ctx && ctx->csp.has_policy &&
      !http_csp_allow_url(&ctx->csp, directive, ctx->page_origin_host,
                          page_secure, suburl)) {
    ctx->privacy.csp_blocked++;
    return 0;
  }
  return 1;
}

static int bf_exchange(struct browser_fetch_ctx *ctx, const char *url,
                       const char *content_type, const uint8_t *body,
                       size_t body_len,
                       const struct browser_fetch_header *extra_headers,
                       int extra_header_count, const char *user_agent,
                       struct http_response *resp, long now, int is_post,
                       int is_top_nav) {
  struct capy_url_parts u;
  if (!ctx || !url || !resp) return HTTP_CACHE_RESULT_ERROR;
  if (capy_url_parse(url, &u) != 0) return HTTP_CACHE_RESULT_ERROR;
  if (ctx->page_origin_host[0] != '\0' &&
      !http_privacy_ssrf_allowed(ctx->page_origin_host, u.host)) {
    ctx->privacy.ssrf_blocked++;
    return HTTP_CACHE_RESULT_ERROR;
  }
  ctx->transport_calls++;
  ctx->last_now = now;
#ifdef CAPYOS_HTTP_CLIENT_EX
  {
    struct capy_http_header chs[CAPY_HTTP_MAX_HEADERS];
    struct capy_http_request_opts opts;
    int i, n = 0;
    const char *cookie_hdr =
        bf_prepare_req_hdrs(ctx, &u, url, is_top_nav, is_post, !is_top_nav,
                            chs, &n, now);
    if (extra_headers && extra_header_count > 0) {
      for (i = 0; i < extra_header_count && n < CAPY_HTTP_MAX_HEADERS; ++i)
        bf_add_hdr(chs, &n, CAPY_HTTP_MAX_HEADERS, extra_headers[i].name,
                   extra_headers[i].value);
    }
    opts.method = is_post ? "POST" : "GET";
    opts.headers = n > 0 ? chs : NULL;
    opts.header_count = n;
    opts.body = body;
    opts.body_len = body_len;
    opts.content_type = content_type;
    opts.user_agent = (user_agent && user_agent[0])
                          ? user_agent
                          : "Mozilla/5.0 (X11; CapyOS) CapyBrowser/1.0";
    opts.accept_gzip = 1;
    opts.privacy_headers = 1;
    opts.cookie_header = cookie_hdr;
    {
      struct capy_http_response *wresp = bf_ensure_wire_resp(ctx);
      if (!wresp || !browser_fetch_ensure_body(ctx)) return HTTP_CACHE_RESULT_ERROR;
      if (capy_http_exchange(url, &opts, ctx->fetch_body,
                             ctx->fetch_body_cap, wresp) != 0)
        return HTTP_CACHE_RESULT_ERROR;
      (void)bf_copy_field(ctx->last_content_disposition,
                          sizeof(ctx->last_content_disposition),
                          wresp->content_disposition);
      if (browser_fetch_map_wire_response(wresp, ctx->fetch_body, resp) != 0)
        return HTTP_CACHE_RESULT_ERROR;
    }
  }
  if (is_top_nav || browser_fetch_same_origin(ctx->page_url, url))
    (void)http_cookie_jar_set_from_response(&ctx->session.jar, u.host, u.path,
                                            resp, now);
  return HTTP_CACHE_RESULT_MISS_FETCHED;
#else
  (void)content_type; (void)body; (void)body_len; (void)extra_headers;
  (void)extra_header_count; (void)user_agent; (void)is_post; (void)is_top_nav;
  return HTTP_CACHE_RESULT_ERROR;
#endif
}

int browser_fetch_post_ex(struct browser_fetch_ctx *ctx, const char *url,
                          const char *content_type, const uint8_t *body,
                          size_t body_len,
                          const struct browser_fetch_header *extra_headers,
                          int extra_header_count, const char *user_agent,
                          struct http_response *resp, long now) {
  return bf_exchange(ctx, url, content_type, body, body_len, extra_headers,
                     extra_header_count, user_agent, resp, now, 1, 0);
}

int browser_fetch_post(struct browser_fetch_ctx *ctx, const char *url,
                       const char *content_type, const uint8_t *body,
                       size_t body_len, struct http_response *resp, long now) {
  return bf_exchange(ctx, url, content_type, body, body_len, NULL, 0, NULL,
                     resp, now, 1, 1);
}

#ifdef CAPYOS_HTTP_CLIENT_EX
static int bf_build_extra_headers(
    const struct browser_fetch_header *extra_headers, int extra_header_count,
    struct capy_http_header *chs, int cap) {
  int i, n = 0;
  if (!extra_headers || extra_header_count <= 0) return 0;
  for (i = 0; i < extra_header_count && n < cap; ++i) {
    if (!extra_headers[i].name || !extra_headers[i].value) continue;
    if (!bf_copy_field(chs[n].name, sizeof(chs[n].name), extra_headers[i].name))
      continue;
    if (!bf_copy_field(chs[n].value, sizeof(chs[n].value),
                       extra_headers[i].value))
      continue;
    n++;
  }
  return n;
}
#endif

int browser_fetch_get_ex(struct browser_fetch_ctx *ctx, const char *url,
                         const struct browser_fetch_header *extra_headers,
                         int extra_header_count, const char *user_agent,
                         struct http_response *resp, long now) {
  return bf_exchange(ctx, url, NULL, NULL, 0u, extra_headers, extra_header_count,
                     user_agent, resp, now, 0, 0);
}

int browser_fetch_stream(struct browser_fetch_ctx *ctx, const char *url,
                         const struct browser_fetch_header *extra_headers,
                         int extra_header_count, const char *user_agent,
                         browser_fetch_stream_fn on_chunk, void *chunk_ctx,
                         struct http_response *resp) {
  struct capy_url_parts u;
  if (!ctx || !url || !on_chunk || !resp) return HTTP_CACHE_RESULT_ERROR;
  if (capy_url_parse(url, &u) != 0) return HTTP_CACHE_RESULT_ERROR;
  if (ctx->page_origin_host[0] != '\0' &&
      !http_privacy_ssrf_allowed(ctx->page_origin_host, u.host)) {
    ctx->privacy.ssrf_blocked++;
    return HTTP_CACHE_RESULT_ERROR;
  }
  ctx->transport_calls++;
#ifdef CAPYOS_HTTP_CLIENT_EX
  {
    struct capy_http_header chs[CAPY_HTTP_MAX_HEADERS];
    struct capy_http_request_opts opts;
    int n = bf_build_extra_headers(extra_headers, extra_header_count, chs,
                                   CAPY_HTTP_MAX_HEADERS);
    const char *cookie_hdr =
        bf_prepare_req_hdrs(ctx, &u, url, 0, 0, 0, chs, &n, ctx->last_now);
    opts.method = "GET";
    opts.headers = n > 0 ? chs : NULL;
    opts.header_count = n;
    opts.body = NULL;
    opts.body_len = 0u;
    opts.content_type = NULL;
    opts.user_agent = (user_agent && user_agent[0])
                          ? user_agent
                          : "Mozilla/5.0 (X11; CapyOS) CapyBrowser/1.0";
    opts.accept_gzip = 0;
    opts.privacy_headers = 1;
    opts.cookie_header = cookie_hdr;
    {
      struct capy_http_response *wresp = bf_ensure_wire_resp(ctx);
      if (!wresp) return HTTP_CACHE_RESULT_ERROR;
      if (capy_http_download_stream(url, &opts, on_chunk, chunk_ctx,
                                    wresp) != 0)
        return HTTP_CACHE_RESULT_ERROR;
      (void)bf_copy_field(ctx->last_content_disposition,
                          sizeof(ctx->last_content_disposition),
                          wresp->content_disposition);
      if (browser_fetch_map_wire_response(wresp, NULL, resp) != 0) {
        resp->status_code = wresp->status_code;
        resp->body = NULL;
        resp->body_len = wresp->body_len;
        resp->content_length = wresp->content_length;
        resp->truncated = wresp->truncated ? 1 : 0;
        if (wresp->location[0])
          (void)bf_copy_field(resp->location, sizeof(resp->location),
                              wresp->location);
      }
    }
  }
  return HTTP_CACHE_RESULT_MISS_FETCHED;
#else
  (void)extra_headers; (void)extra_header_count; (void)user_agent;
  (void)on_chunk; (void)chunk_ctx;
  return HTTP_CACHE_RESULT_ERROR;
#endif
}

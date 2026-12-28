/*
 * userland/bin/capybrowse/browser_fetch.h — CapyOS-side multi-fetch browser
 * fetch runtime (Etapa 7 / Slice 7.5 transport binding).
 *
 * Binds the pure, host-tested CapyOS fetch-policy suite (http_session = cache +
 * per-domain cookie jar, net/http_session.h) to the real ring-3 HTTP transport
 * (capy_http_get_with_headers, capylibc-net). This is the piece the single-shot
 * text app was missing: a PERSISTENT, MULTI-FETCH runtime whose http_session
 * survives across navigations, so a repeat visit to a cacheable URL is served
 * from the in-process cache WITHOUT a second network request (the observable
 * "cache accelerates the 2nd visit" of the Etapa 7 acceptance criteria), and so
 * cookies set by one response ride along on later same-site requests.
 *
 * The whole context is CALLER-OWNED (no globals): a ring-3 app declares one in
 * .bss. The transport is seam-injected so the orchestration is host-testable
 * without a network (browser_fetch_get_with_transport + a fake fetch fn); the
 * convenience browser_fetch_get wires the real capylibc-net transport.
 */
#ifndef CAPYOS_BROWSER_FETCH_H
#define CAPYOS_BROWSER_FETCH_H

#include <stddef.h>
#include <stdint.h>

#include "net/http.h"          /* struct http_request / http_response (kernel model) */
#include "net/http_cache.h"    /* http_cache_fetch_fn, enum http_cache_result */
#include "net/http_session.h"  /* struct http_session */
#include "net/http_fetch_policy.h" /* HTTPS-first nav + mixed-content gate */
#include "net/http_hsts.h"     /* Strict-Transport-Security store */
#include "net/http_privacy.h"  /* Anti-tracking, SSRF, Referrer-Policy */
#include "net/http_csp.h"      /* Content-Security-Policy enforcement */

/* Absolute-URL scratch: scheme + Host (<=HTTP_MAX_HOST) + ":port" + path
 * (<=HTTP_MAX_PATH). */
#define BROWSER_FETCH_URL_MAX (HTTP_MAX_HOST + HTTP_MAX_PATH + 16u)

/* Per-fetch response body scratch (32 MiB lazy capy_mmap/calloc arena). */
#define BROWSER_FETCH_BODY_MAX (32u * 1024u * 1024u)
/* Concurrent per-request scratch slots (zero shared global wire_resp). */
#define BROWSER_FETCH_SCRATCH_SLOTS 8u

struct browser_fetch_header {
  const char *name;
  const char *value;
};

typedef int (*browser_fetch_stream_fn)(const uint8_t *chunk, size_t len,
                                       size_t total_received,
                                       size_t content_length, void *ctx);

struct browser_fetch_ctx {
  struct http_session session;        /* persistent cache + cookie jar */
  struct http_hsts_store hsts;        /* Strict-Transport-Security store */
  struct http_csp_policy csp;         /* Active document CSP policy */
  struct http_privacy_stats privacy;  /* Live anti-tracking / security counters */
  enum http_privacy_mode privacy_mode;/* Standard vs Strict/Private mode */
  char page_origin_host[HTTP_MAX_HOST];
  char page_url[BROWSER_FETCH_URL_MAX];
  char last_content_disposition[256];
  uint32_t transport_calls;           /* REAL network fetches actually issued */
  long last_now;                      /* injected clock for active transport */
  uint8_t *fetch_body;                /* lazy real-transport body scratch */
  size_t fetch_body_cap;
  void *wire_resp;                    /* unused legacy slot (kept for layout) */
  char *cookie_buf;                   /* unused legacy slot (kept for layout) */
  void *scratch_pool;                 /* P13b-2e: lazy per-request scratch pool */
};

/* Opaque per-request scratch handle (safe for concurrent requests on one ctx). */
struct browser_fetch_scratch;

/* Reset the session (cache + jar), the HSTS store and the transport counter. */
void browser_fetch_init(struct browser_fetch_ctx *ctx);

/* Release lazily mapped body arena and all per-request scratch handles. */
void browser_fetch_destroy(struct browser_fetch_ctx *ctx);

/* Acquire/release an isolated per-request scratch handle (capy_http_response
 * + Cookie header buffer) owned by `ctx` or heap/mmap overflow slot. */
struct browser_fetch_scratch *browser_fetch_scratch_acquire(
    struct browser_fetch_ctx *ctx);
void browser_fetch_scratch_release(struct browser_fetch_ctx *ctx,
                                   struct browser_fetch_scratch *s);
/* Cooperative abort poll callback invoked during HTTP/1.1 & HTTP/2 recv loops.
 * Return non-zero to abort the active transfer immediately (socket closed cleanly). */
typedef int (*browser_fetch_poll_fn)(void *ctx);
void browser_fetch_set_poll_cb(struct browser_fetch_ctx *ctx,
                               browser_fetch_poll_fn cb, void *user_ctx);

/* Count currently busy pooled scratch slots (test observability). */
uint32_t browser_fetch_scratch_busy_count(const struct browser_fetch_ctx *ctx);

/* Ensure ctx->fetch_body is lazily mapped (16 MiB). Returns pointer or NULL. */
uint8_t *browser_fetch_ensure_body(struct browser_fetch_ctx *ctx);

/* Plan a top-level navigation to `url`: classify its scheme, consult the HSTS
 * store (a known HSTS host forces https), then apply the HTTPS-first navigation
 * policy. Writes the EFFECTIVE url to use into `eff` (the https-upgraded form
 * when upgrading; the original normalized form otherwise) and, when non-NULL,
 * sets *hsts_required to 1 if HSTS makes the upgrade MANDATORY (a downgrade to
 * http must then be refused, never silently retried over http). Returns the
 * decision: ALLOW (fetch eff as-is), UPGRADE (fetch the https eff), or BLOCK
 * (refuse: unsupported scheme / unparseable url). Pure + host-testable. */
enum http_fetch_decision browser_fetch_plan(struct browser_fetch_ctx *ctx,
                                            const char *url, long now,
                                            char *eff, size_t eff_cap,
                                            int *hsts_required);

/* Mixed-content gate for a sub-resource (image/style/...). `page_secure` is 1
 * when the embedding document was loaded over https. Returns 1 if `suburl` may
 * be fetched (per http_fetch_policy_subresource), 0 if it must be blocked (e.g.
 * an http image on an https page, or a file:/javascript: sub-resource). A
 * NULL/unparseable suburl is blocked (0). Pure + host-testable. */
int browser_fetch_subresource_allowed(int page_secure, const char *suburl);

/* Compose an absolute URL ("http(s)://host[:port]/path") from a kernel-model
 * http_request into `buf`. The scheme-default port (80 http / 443 https) is
 * omitted; other ports are emitted. Returns the length (>0) or -1 on a NULL
 * arg or buffer overflow. Pure + host-testable. */
int browser_fetch_build_url(const struct http_request *req, char *buf,
                            size_t cap);

/* Parse `url` (via capylibc-net capy_url_parse) into a fresh GET http_request
 * (host/path/port/use_tls; no headers, no body). Returns 0 on success, -1 on a
 * NULL arg or a URL the parser rejects. Pure + host-testable. */
int browser_fetch_fill_request(const char *url, struct http_request *req);

/* Fetch `url` through the session (attach cookies -> cache flow -> harvest
 * Set-Cookie) using the caller-injected transport `fetch`. `now` is the cache
 * clock (seconds). Returns an enum http_cache_result (>=0) or
 * HTTP_CACHE_RESULT_ERROR (-1) on a NULL/parse error. Host-testable with a fake
 * transport: a 2nd fetch of a still-fresh URL returns FRESH_SERVED without
 * calling `fetch`. */
int browser_fetch_get_with_transport(struct browser_fetch_ctx *ctx,
                                      const char *url,
                                      struct http_response *resp, long now,
                                      http_cache_fetch_fn fetch, void *fctx);

/* Reload `url` by invalidating only its exact cache entry before going through
 * the normal session fetch flow. Cookies, HSTS state, statistics, and every
 * other cached URL remain intact. The injected form is host-testable. */
int browser_fetch_get_reload_with_transport(
    struct browser_fetch_ctx *ctx, const char *url,
    struct http_response *resp, long now, http_cache_fetch_fn fetch, void *fctx);

/* Same, but drives the REAL ring-3 transport (capy_http_get_with_headers over
 * the Etapa 5 TLS/socket path). The request's cache/cookie headers (Cookie,
 * If-None-Match, If-Modified-Since) are forwarded to the wire; the response
 * body lands in ctx->fetch_body. Not host-testable (needs syscalls/network);
 * exercised by the ring-3 multi-fetch smoke. */
int browser_fetch_get(struct browser_fetch_ctx *ctx, const char *url,
                      struct http_response *resp, long now);

/* Exact-cache-entry reload over the real ring-3 transport. */
int browser_fetch_get_reload(struct browser_fetch_ctx *ctx, const char *url,
                             struct http_response *resp, long now);

/* Set active document context for first-party cookie isolation, Referer
 * computation, SSRF checking, and Content-Security-Policy enforcement. */
void browser_fetch_set_document_context(struct browser_fetch_ctx *ctx,
                                        const char *page_url,
                                        const struct http_response *resp);

/* Extended subresource gate: checks mixed-content, dangerous schemes,
 * anti-tracking domain blocklist, SSRF/Private-Network-Access, and CSP. */
int browser_fetch_subresource_allowed_ex(struct browser_fetch_ctx *ctx,
                                         int page_secure,
                                         enum http_csp_directive directive,
                                         const char *suburl);

/* HTTP POST over the real ring-3 transport (HTML forms & JSON/REST APIs). */
int browser_fetch_post(struct browser_fetch_ctx *ctx, const char *url,
                       const char *content_type, const uint8_t *body,
                       size_t body_len, struct http_response *resp, long now);

/* Extended POST/GET/stream helpers allowing caller-supplied headers (such as
 * custom API headers or Range) and custom User-Agent. */
int browser_fetch_post_ex(struct browser_fetch_ctx *ctx, const char *url,
                          const char *content_type, const uint8_t *body,
                          size_t body_len,
                          const struct browser_fetch_header *extra_headers,
                          int extra_header_count, const char *user_agent,
                          struct http_response *resp, long now);

int browser_fetch_get_ex(struct browser_fetch_ctx *ctx, const char *url,
                         const struct browser_fetch_header *extra_headers,
                         int extra_header_count, const char *user_agent,
                         struct http_response *resp, long now);

int browser_fetch_stream(struct browser_fetch_ctx *ctx, const char *url,
                         const struct browser_fetch_header *extra_headers,
                         int extra_header_count, const char *user_agent,
                         browser_fetch_stream_fn on_chunk, void *chunk_ctx,
                         struct http_response *resp);

/* Concurrent-safe request exchange writing body into caller-owned `out_body`
 * and using an isolated per-request scratch handle (zero shared wire_resp). */
int browser_fetch_exchange_into(
    struct browser_fetch_ctx *ctx, const char *method, const char *url,
    const char *content_type, const uint8_t *body, size_t body_len,
    const struct browser_fetch_header *extra_headers, int extra_header_count,
    const char *user_agent, uint8_t *out_body, size_t out_body_cap,
    struct http_response *resp, long now, int is_top_nav);

/* Serialize a web origin for storage, clearing output on error. */
int browser_fetch_origin(const char *url, char *out, size_t cap);

/* Compare parsed (scheme, host, port) tuples, rejecting invalid origins. */
int browser_fetch_same_origin(const char *a, const char *b);

/* Check CORS Access-Control-Allow-Origin for a JS fetch/XHR response. */
int browser_fetch_cors_allowed(const struct browser_fetch_ctx *ctx,
                               const char *target_url,
                               const struct http_response *resp);

/* Extended CORS check enforcing Fetch rule: wildcard `*` is rejected when
 * `with_credentials != 0`, and `Access-Control-Allow-Credentials: true` is
 * required. Defined in browser_fetch_cors.c. */
int browser_fetch_cors_allowed_ex(const struct browser_fetch_ctx *ctx,
                                  const char *target_url,
                                  int with_credentials,
                                  const struct http_response *resp);

/* Validate an OPTIONS CORS preflight response against requested method,
 * comma-separated header list, and credentials mode. */
int browser_fetch_cors_preflight_allowed(const struct browser_fetch_ctx *ctx,
                                         const char *target_url,
                                         const char *req_method,
                                         const char *req_headers_csv,
                                         int with_credentials,
                                         const struct http_response *opt_resp);

#endif /* CAPYOS_BROWSER_FETCH_H */

/*
 * include/net/http_csp.h — Bounded Content-Security-Policy (CSP) parser and
 * enforcer for CapyBrowser (anti-XSS / anti-injection defense in depth).
 *
 * Pure freestanding C (no libc, no heap, deterministic, fail-closed).
 */
#ifndef NET_HTTP_CSP_H
#define NET_HTTP_CSP_H

#include <stddef.h>

#define HTTP_CSP_MAX_SOURCES 12u
#define HTTP_CSP_SOURCE_MAX  64u
#define HTTP_CSP_MAX_NONCES  8u
#define HTTP_CSP_NONCE_MAX   64u

enum http_csp_directive {
  HTTP_CSP_DEFAULT_SRC = 0,
  HTTP_CSP_SCRIPT_SRC = 1,
  HTTP_CSP_STYLE_SRC = 2,
  HTTP_CSP_IMG_SRC = 3,
  HTTP_CSP_MEDIA_SRC = 4,
  HTTP_CSP_DIR_COUNT = 5
};

struct http_csp_rule {
  int present;
  int allow_none;
  int allow_self;
  int allow_any;
  int allow_https;
  int allow_data;
  int allow_unsafe_inline;
  size_t host_count;
  char hosts[HTTP_CSP_MAX_SOURCES][HTTP_CSP_SOURCE_MAX];
  size_t nonce_count;
  char nonces[HTTP_CSP_MAX_NONCES][HTTP_CSP_NONCE_MAX];
};

struct http_csp_policy {
  int has_policy;
  int upgrade_insecure_requests;
  int block_all_mixed_content;
  struct http_csp_rule rules[HTTP_CSP_DIR_COUNT];
};

void http_csp_init(struct http_csp_policy *policy);

/* Parse a raw `Content-Security-Policy` header value into `policy`.
 * Multiple headers can be merged by calling repeatedly (intersection/tighten
 * or additive on first header). */
void http_csp_parse_header(struct http_csp_policy *policy, const char *value);

/* Returns 1 if inline <script> execution is allowed under `policy`. */
int http_csp_allow_inline_script(const struct http_csp_policy *policy);

/* W3C CSP2/3 inline <script nonce="..."> check (constant-time comparison).
 * When a policy specifies one or more nonces, 'unsafe-inline' is ignored per
 * CSP2 §4.2 (use http_csp_allow_inline_script() only when no nonce exists). */
int http_csp_allow_inline_script_nonce(const struct http_csp_policy *policy,
                                       const char *nonce);

/* Returns 1 if inline <style> is allowed under `policy`. */
int http_csp_allow_inline_style(const struct http_csp_policy *policy);

/* Returns 1 if loading `target_url` for `directive` from `page_origin_host`
 * (and `page_secure`) is permitted by `policy`. Fail-closed on unknown/bad
 * URLs when a policy is active. */
int http_csp_allow_url(const struct http_csp_policy *policy,
                       enum http_csp_directive directive,
                       const char *page_origin_host, int page_secure,
                       const char *target_url);

#endif /* NET_HTTP_CSP_H */

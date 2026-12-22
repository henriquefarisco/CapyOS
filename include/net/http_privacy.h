/*
 * include/net/http_privacy.h — Anti-tracking, anti-fingerprinting,
 * first-party cookie isolation, Referrer-Policy, and SSRF / Private Network
 * Access (PNA) protection for CapyBrowser.
 *
 * Pure freestanding C (zero libc, zero heap, deterministic, fail-closed).
 */
#ifndef NET_HTTP_PRIVACY_H
#define NET_HTTP_PRIVACY_H

#include <stddef.h>
#include <stdint.h>

enum http_privacy_mode {
  HTTP_PRIVACY_STANDARD = 0, /* Tracker block + strip params + 1P cookies + strict-origin referrer */
  HTTP_PRIVACY_STRICT = 1    /* Above + no-referrer + ephemeral session */
};

struct http_privacy_stats {
  uint32_t trackers_blocked;
  uint32_t params_stripped;
  uint32_t third_party_cookies_blocked;
  uint32_t ssrf_blocked;
  uint32_t csp_blocked;
  uint32_t dangerous_scheme_blocked;
};

/* Returns 1 if `host` matches a known tracker, ad network, analytics, or
 * telemetry domain (exact match or subdomain suffix). Pure, case-insensitive. */
int http_privacy_is_tracker_host(const char *host);

/* Returns 1 if `host` is a private, loopback, link-local, or local network
 * address (localhost, *.local, 127.0.0.0/8, 10.0.0.0/8, 172.16.0.0/12,
 * 192.168.0.0/16, 169.254.0.0/16, 0.0.0.0/8). */
int http_privacy_is_private_host(const char *host);

/* SSRF / Private Network Access guard: returns 1 if `origin_host` is allowed
 * to initiate a request or redirect to `target_host`. Public internet origins
 * are blocked from targeting private/loopback/metadata addresses; local/private
 * origins (e.g. local dev / QEMU 10.0.2.2) remain allowed to reach local targets. */
int http_privacy_ssrf_allowed(const char *origin_host, const char *target_host);

/* First-party site check (registrable eTLD+1 heuristic): returns 1 if `host_a`
 * and `host_b` share the same first-party site so cookies may be sent/stored. */
int http_privacy_is_same_site(const char *host_a, const char *host_b);

/* Strip known tracking query parameters (utm_*, fbclid, gclid, dclid, msclkid,
 * yclid, mc_cid, mc_eid, igshid, _hsenc, _hsmi, ref_src, si, pp, spm, etc.)
 * from `url` into `out_url` (capacity `out_cap`). Preserves all functional
 * query parameters (v, q, search_query, t, list, etc.).
 * Returns the number of parameters stripped (>= 0), or -1 on invalid/overflow. */
int http_privacy_strip_tracking_params(const char *url, char *out_url,
                                       size_t out_cap);

/* Compute the Referer header value under `strict-origin-when-cross-origin`
 * (or empty in HTTP_PRIVACY_STRICT mode or HTTPS->HTTP downgrade).
 * Returns 1 if a Referer should be emitted, 0 if omitted. */
int http_privacy_compute_referer(enum http_privacy_mode mode,
                                 const char *current_url,
                                 const char *target_url,
                                 char *out_referer, size_t out_cap);

#endif /* NET_HTTP_PRIVACY_H */

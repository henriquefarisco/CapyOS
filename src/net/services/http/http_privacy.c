/*
 * src/net/services/http/http_privacy.c — Anti-tracking, SSRF/PNA protection,
 * query-param sanitization, first-party cookie isolation, and Referrer-Policy.
 *
 * Pure freestanding C (no libc, no heap, deterministic, fail-closed).
 */
#include "net/http_privacy.h"

#include <stddef.h>
#include <stdint.h>

static char pv_lower(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static size_t pv_len(const char *s) {
  size_t n = 0u;
  if (!s) return 0u;
  while (s[n]) n++;
  return n;
}

static int pv_eq_ci(const char *a, const char *b) {
  size_t i = 0u;
  if (!a || !b) return 0;
  while (a[i] && b[i]) {
    if (pv_lower(a[i]) != pv_lower(b[i])) return 0;
    i++;
  }
  return a[i] == '\0' && b[i] == '\0';
}

static int pv_eq_ci_range(const char *s, size_t len, const char *lit) {
  size_t i = 0u;
  if (!s || !lit) return 0;
  while (i < len && lit[i]) {
    if (pv_lower(s[i]) != pv_lower(lit[i])) return 0;
    i++;
  }
  return i == len && lit[i] == '\0';
}

static int pv_prefix_ci_range(const char *s, size_t len, const char *pfx) {
  size_t i = 0u;
  if (!s || !pfx) return 0;
  while (pfx[i]) {
    if (i >= len || pv_lower(s[i]) != pv_lower(pfx[i])) return 0;
    i++;
  }
  return 1;
}

/* Returns 1 if `host` equals `domain` or ends with `.domain` (case-insensitive). */
static int pv_host_matches_domain(const char *host, const char *domain) {
  size_t hlen = pv_len(host);
  size_t dlen = pv_len(domain);
  size_t off;
  size_t i;
  if (hlen == 0u || dlen == 0u || hlen < dlen) return 0;
  off = hlen - dlen;
  if (off > 0u && host[off - 1u] != '.') return 0;
  for (i = 0u; i < dlen; ++i) {
    if (pv_lower(host[off + i]) != pv_lower(domain[i])) return 0;
  }
  return 1;
}

/* Curated tracker, ad-network, session-replay, and telemetry domains. */
static const char *const g_tracker_domains[] = {
    "doubleclick.net",
    "googlesyndication.com",
    "google-analytics.com",
    "googletagmanager.com",
    "googleadservices.com",
    "adservice.google.com",
    "pagead2.googlesyndication.com",
    "fundingchoicesmessages.google.com",
    "analytics.google.com",
    "connect.facebook.net",
    "pixel.facebook.com",
    "an.facebook.com",
    "ads-twitter.com",
    "analytics.twitter.com",
    "static.ads-twitter.com",
    "analytics.tiktok.com",
    "scorecardresearch.com",
    "quantserve.com",
    "hotjar.com",
    "hotjar.io",
    "mixpanel.com",
    "segment.io",
    "segment.com",
    "amplitude.com",
    "adnxs.com",
    "criteo.com",
    "criteo.net",
    "taboola.com",
    "outbrain.com",
    "clarity.ms",
    "bat.bing.com",
    "amazon-adsystem.com",
    "pubmatic.com",
    "rubiconproject.com",
    "openx.net",
    "casalemedia.com",
    "moatads.com",
    "newrelic.com",
    "nr-data.net",
    "fullstory.com",
    "mouseflow.com",
    "crazyegg.com",
    "optimizely.com",
    "branch.io",
    "appsflyer.com",
    "adjust.com",
    "bugsnag.com",
    "sentry.io",
    "datadoghq.com",
    "matomo.cloud",
    "mc.yandex.ru",
    "ads.yahoo.com",
    "advertising.com",
    "demdex.net",
    "omtrdc.net",
    "krxd.net",
    "bluekai.com",
    "rlcdn.com",
    "sharethrough.com",
    "teads.tv",
    "spotxchange.com",
    "zedo.com"
};

int http_privacy_is_tracker_host(const char *host) {
  size_t i;
  if (!host || host[0] == '\0') return 0;
  for (i = 0u; i < sizeof(g_tracker_domains) / sizeof(g_tracker_domains[0]);
       ++i) {
    if (pv_host_matches_domain(host, g_tracker_domains[i])) return 1;
  }
  return 0;
}

static int pv_parse_ipv4(const char *host, uint8_t out[4]) {
  size_t i = 0u;
  int octet = 0;
  while (octet < 4) {
    unsigned int val = 0u;
    int digits = 0;
    while (host[i] >= '0' && host[i] <= '9') {
      val = val * 10u + (unsigned int)(host[i] - '0');
      if (val > 255u) return 0;
      digits = 1;
      i++;
    }
    if (!digits) return 0;
    out[octet++] = (uint8_t)val;
    if (octet < 4) {
      if (host[i] != '.') return 0;
      i++;
    }
  }
  return host[i] == '\0';
}

int http_privacy_is_private_host(const char *host) {
  uint8_t ip[4];
  if (!host || host[0] == '\0') return 1; /* fail-closed */
  if (pv_eq_ci(host, "localhost") || pv_host_matches_domain(host, "localhost") ||
      pv_host_matches_domain(host, "local") ||
      pv_host_matches_domain(host, "internal") ||
      pv_host_matches_domain(host, "capyos"))
    return 1;
  if (pv_parse_ipv4(host, ip)) {
    if (ip[0] == 0u) return 1;                                    /* 0.0.0.0/8 */
    if (ip[0] == 10u) return 1;                                   /* 10.0.0.0/8 */
    if (ip[0] == 127u) return 1;                                  /* 127.0.0.0/8 */
    if (ip[0] == 169u && ip[1] == 254u) return 1;                 /* 169.254.0.0/16 metadata */
    if (ip[0] == 172u && ip[1] >= 16u && ip[1] <= 31u) return 1;  /* 172.16.0.0/12 */
    if (ip[0] == 192u && ip[1] == 168u) return 1;                 /* 192.168.0.0/16 */
    if (ip[0] == 100u && ip[1] >= 64u && ip[1] <= 127u) return 1; /* CGNAT 100.64.0.0/10 */
    return 0;
  }
  return 0;
}

int http_privacy_ssrf_allowed(const char *origin_host, const char *target_host) {
  int origin_priv;
  int target_priv;
  if (!target_host || target_host[0] == '\0') return 0;
  target_priv = http_privacy_is_private_host(target_host);
  if (!target_priv) return 1; /* targeting public host is always allowed */
  if (!origin_host || origin_host[0] == '\0') return 1; /* direct user nav */
  origin_priv = http_privacy_is_private_host(origin_host);
  return origin_priv ? 1 : 0; /* block public -> private SSRF */
}

/* Extract the registrable suffix (last 2 labels, or 3 for common ccSLDs like
 * .com.br / .co.uk) to isolate cookies to the first-party site. */
static const char *pv_site_root(const char *host) {
  size_t len = pv_len(host);
  size_t dots = 0u;
  size_t last_dot = len;
  size_t prev_dot = len;
  size_t third_dot = len;
  size_t i;
  uint8_t ip[4];
  if (len == 0u || pv_parse_ipv4(host, ip)) return host;
  for (i = len; i > 0u; --i) {
    if (host[i - 1u] == '.') {
      dots++;
      if (dots == 1u) last_dot = i - 1u;
      else if (dots == 2u) prev_dot = i - 1u;
      else if (dots == 3u) { third_dot = i - 1u; break; }
    }
  }
  if (dots < 2u) return host;
  /* Handle 2-letter ccTLDs with short SLD (e.g., .com.br, .co.uk, .org.br). */
  if (len - last_dot == 3u && last_dot - prev_dot <= 4u) {
    if (dots >= 3u) return host + third_dot + 1u;
    return host;
  }
  return host + prev_dot + 1u;
}

int http_privacy_is_same_site(const char *host_a, const char *host_b) {
  if (!host_a || !host_b || !host_a[0] || !host_b[0]) return 0;
  if (pv_eq_ci(host_a, host_b)) return 1;
  return pv_eq_ci(pv_site_root(host_a), pv_site_root(host_b));
}

static int pv_is_tracking_param(const char *key, size_t len) {
  static const char *const exact[] = {
      "fbclid", "gclid", "dclid", "gbraid", "wbraid", "msclkid", "yclid",
      "mc_cid", "mc_eid", "igshid", "ref_src", "ref_url", "_hsenc", "_hsmi",
      "hsctatracking", "mkt_tok", "vero_id", "oly_anon_id", "oly_enc_id",
      "s_cid", "spm", "si", "pp", "ved", "ei", "gs_lcrp", "oq", "uact"
  };
  size_t i;
  if (len == 0u) return 0;
  if (pv_prefix_ci_range(key, len, "utm_")) return 1;
  if (pv_prefix_ci_range(key, len, "hsa_")) return 1;
  if (pv_prefix_ci_range(key, len, "pk_")) return 1;
  if (pv_prefix_ci_range(key, len, "mtm_")) return 1;
  for (i = 0u; i < sizeof(exact) / sizeof(exact[0]); ++i) {
    if (pv_eq_ci_range(key, len, exact[i])) return 1;
  }
  return 0;
}

static int pv_append(char *dst, size_t cap, size_t *pos, const char *s,
                     size_t len) {
  size_t i;
  if (*pos + len >= cap) return 0;
  for (i = 0u; i < len; ++i) dst[(*pos)++] = s[i];
  dst[*pos] = '\0';
  return 1;
}

int http_privacy_strip_tracking_params(const char *url, char *out_url,
                                       size_t out_cap) {
  size_t len, qpos = 0u, fpos = 0u, pos = 0u;
  size_t cur;
  int stripped = 0;
  int kept_any = 0;

  if (!url || !out_url || out_cap == 0u) return -1;
  out_url[0] = '\0';
  len = pv_len(url);
  if (len >= out_cap) return -1;

  while (qpos < len && url[qpos] != '?' && url[qpos] != '#') qpos++;
  if (qpos >= len || url[qpos] != '?') {
    if (!pv_append(out_url, out_cap, &pos, url, len)) return -1;
    return 0;
  }
  fpos = qpos + 1u;
  while (fpos < len && url[fpos] != '#') fpos++;

  if (!pv_append(out_url, out_cap, &pos, url, qpos)) return -1;

  cur = qpos + 1u;
  while (cur < fpos) {
    size_t seg_start = cur;
    size_t eq_pos = fpos;
    size_t seg_end;
    size_t key_len;
    while (cur < fpos && url[cur] != '&') {
      if (url[cur] == '=' && eq_pos == fpos) eq_pos = cur;
      cur++;
    }
    seg_end = cur;
    if (cur < fpos && url[cur] == '&') cur++;
    key_len = (eq_pos < seg_end) ? (eq_pos - seg_start) : (seg_end - seg_start);
    if (pv_is_tracking_param(url + seg_start, key_len)) {
      stripped++;
      continue;
    }
    if (!pv_append(out_url, out_cap, &pos, kept_any ? "&" : "?", 1u))
      return -1;
    if (!pv_append(out_url, out_cap, &pos, url + seg_start,
                   seg_end - seg_start))
      return -1;
    kept_any = 1;
  }

  if (fpos < len) {
    if (!pv_append(out_url, out_cap, &pos, url + fpos, len - fpos)) return -1;
  }
  return stripped;
}

static int pv_extract_origin(const char *url, int *is_https, size_t *origin_end) {
  size_t i;
  if (!url) return 0;
  if (pv_prefix_ci_range(url, pv_len(url), "https://")) {
    *is_https = 1;
    i = 8u;
  } else if (pv_prefix_ci_range(url, pv_len(url), "http://")) {
    *is_https = 0;
    i = 7u;
  } else {
    return 0;
  }
  while (url[i] && url[i] != '/' && url[i] != '?' && url[i] != '#') i++;
  if (i <= (*is_https ? 8u : 7u)) return 0;
  *origin_end = i;
  return 1;
}

int http_privacy_compute_referer(enum http_privacy_mode mode,
                                 const char *current_url,
                                 const char *target_url,
                                 char *out_referer, size_t out_cap) {
  int cur_sec = 0, tgt_sec = 0;
  size_t cur_orig = 0u, tgt_orig = 0u;
  size_t pos = 0u;
  int same_origin = 0;

  if (!out_referer || out_cap == 0u) return 0;
  out_referer[0] = '\0';
  if (mode == HTTP_PRIVACY_STRICT || !current_url || !target_url) return 0;
  if (!pv_extract_origin(current_url, &cur_sec, &cur_orig) ||
      !pv_extract_origin(target_url, &tgt_sec, &tgt_orig))
    return 0;
  /* Never leak an HTTPS referrer to a plain HTTP target. */
  if (cur_sec && !tgt_sec) return 0;

  if (cur_orig == tgt_orig) {
    size_t i;
    same_origin = 1;
    for (i = 0u; i < cur_orig; ++i) {
      if (pv_lower(current_url[i]) != pv_lower(target_url[i])) {
        same_origin = 0;
        break;
      }
    }
  }

  if (same_origin) {
    /* Strip fragment only. */
    size_t end = 0u;
    while (current_url[end] && current_url[end] != '#') end++;
    if (!pv_append(out_referer, out_cap, &pos, current_url, end)) return 0;
    return 1;
  }
  /* Cross-origin: send origin + '/' only (strict-origin-when-cross-origin). */
  if (!pv_append(out_referer, out_cap, &pos, current_url, cur_orig)) return 0;
  if (!pv_append(out_referer, out_cap, &pos, "/", 1u)) return 0;
  return 1;
}

/*
 * src/net/services/http/http_csp.c — Content-Security-Policy parser & enforcer.
 * Pure freestanding C (no libc, no heap, fail-closed).
 */
#include "net/http_csp.h"

#include <stddef.h>

static char csp_lower(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static int csp_is_ws(char c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static int csp_eq_ci_range(const char *s, size_t len, const char *lit) {
  size_t i = 0u;
  if (!s || !lit) return 0;
  while (i < len && lit[i]) {
    if (csp_lower(s[i]) != csp_lower(lit[i])) return 0;
    i++;
  }
  return i == len && lit[i] == '\0';
}

static int csp_prefix_ci(const char *s, const char *pfx) {
  size_t i = 0u;
  if (!s || !pfx) return 0;
  while (pfx[i]) {
    if (!s[i] || csp_lower(s[i]) != csp_lower(pfx[i])) return 0;
    i++;
  }
  return 1;
}

static int csp_eq_ci(const char *a, const char *b) {
  size_t i = 0u;
  if (!a || !b) return 0;
  while (a[i] && b[i]) {
    if (csp_lower(a[i]) != csp_lower(b[i])) return 0;
    i++;
  }
  return a[i] == '\0' && b[i] == '\0';
}

static void csp_zero(void *p, size_t n) {
  unsigned char *b = (unsigned char *)p;
  size_t i;
  for (i = 0u; i < n; ++i) b[i] = 0u;
}

void http_csp_init(struct http_csp_policy *policy) {
  if (!policy) return;
  csp_zero(policy, sizeof(*policy));
}

static void csp_add_host(struct http_csp_rule *rule, const char *tok,
                         size_t len) {
  size_t i;
  const char *start = tok;
  size_t hlen = len;

  if (!rule || rule->host_count >= HTTP_CSP_MAX_SOURCES || len == 0u) return;
  /* Strip optional scheme prefix (https:// or http://) and trailing path. */
  if (hlen > 8u && csp_eq_ci_range(start, 8u, "https://")) {
    start += 8u;
    hlen -= 8u;
  } else if (hlen > 7u && csp_eq_ci_range(start, 7u, "http://")) {
    start += 7u;
    hlen -= 7u;
  }
  for (i = 0u; i < hlen; ++i) {
    if (start[i] == '/' || start[i] == ':') {
      hlen = i;
      break;
    }
  }
  if (hlen == 0u || hlen >= HTTP_CSP_SOURCE_MAX) return;
  for (i = 0u; i < hlen; ++i) {
    rule->hosts[rule->host_count][i] = csp_lower(start[i]);
  }
  rule->hosts[rule->host_count][hlen] = '\0';
  rule->host_count++;
}

static int csp_is_nonce_char(unsigned char c) {
  /* RFC 7230 / W3C CSP3 base64-value chars (allow base64url + '=' padding). */
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
         (c >= '0' && c <= '9') || c == '+' || c == '/' ||
         c == '-' || c == '_' || c == '=';
}

static void csp_add_nonce(struct http_csp_rule *rule, const char *tok,
                          size_t len) {
  size_t i, vlen;
  const char *val;
  if (!rule || rule->nonce_count >= HTTP_CSP_MAX_NONCES) return;
  /* Expect `'nonce-<value>'` (prefix len 7 + closing single quote). */
  if (len <= 8u || tok[len - 1u] != '\'') return;
  val = tok + 7u;
  vlen = len - 8u;
  if (vlen == 0u || vlen >= HTTP_CSP_NONCE_MAX) return;
  for (i = 0u; i < vlen; ++i) {
    if (!csp_is_nonce_char((unsigned char)val[i])) return;
  }
  for (i = 0u; i < vlen; ++i) rule->nonces[rule->nonce_count][i] = val[i];
  rule->nonces[rule->nonce_count][vlen] = '\0';
  rule->nonce_count++;
}

static int csp_ct_eq(const char *a, const char *b) {
  size_t la = 0u, lb = 0u, n, i;
  unsigned char diff;
  if (!a || !b) return 0;
  while (a[la]) la++;
  while (b[lb]) lb++;
  if (la == 0u) return 0;
  diff = (unsigned char)(la != lb ? 1u : 0u);
  n = la < lb ? la : lb;
  for (i = 0u; i < n; ++i) {
    diff |= (unsigned char)((unsigned char)a[i] ^ (unsigned char)b[i]);
  }
  return diff == 0u;
}

static void csp_parse_sources(struct http_csp_rule *rule, const char *s,
                              size_t len) {
  size_t i = 0u;
  if (!rule) return;
  rule->present = 1;
  while (i < len) {
    size_t start, tlen;
    while (i < len && csp_is_ws(s[i])) i++;
    if (i >= len) break;
    start = i;
    while (i < len && !csp_is_ws(s[i])) i++;
    tlen = i - start;
    if (csp_eq_ci_range(s + start, tlen, "'none'")) {
      rule->allow_none = 1;
    } else if (csp_eq_ci_range(s + start, tlen, "'self'")) {
      rule->allow_self = 1;
    } else if (csp_eq_ci_range(s + start, tlen, "'unsafe-inline'")) {
      rule->allow_unsafe_inline = 1;
    } else if (tlen > 8u && csp_eq_ci_range(s + start, 7u, "'nonce-")) {
      csp_add_nonce(rule, s + start, tlen);
    } else if (csp_eq_ci_range(s + start, tlen, "*")) {
      rule->allow_any = 1;
    } else if (csp_eq_ci_range(s + start, tlen, "https:")) {
      rule->allow_https = 1;
    } else if (csp_eq_ci_range(s + start, tlen, "data:")) {
      rule->allow_data = 1;
    } else if (tlen > 0u && s[start] != '\'') {
      csp_add_host(rule, s + start, tlen);
    }
  }
}

void http_csp_parse_header(struct http_csp_policy *policy, const char *value) {
  size_t i = 0u;
  if (!policy || !value) return;
  while (value[i]) {
    size_t dir_start, dir_end, name_start, name_end;
    while (value[i] && (csp_is_ws(value[i]) || value[i] == ';')) i++;
    if (!value[i]) break;
    dir_start = i;
    while (value[i] && value[i] != ';') i++;
    dir_end = i;

    name_start = dir_start;
    while (name_start < dir_end && csp_is_ws(value[name_start])) name_start++;
    name_end = name_start;
    while (name_end < dir_end && !csp_is_ws(value[name_end])) name_end++;
    if (name_end == name_start) continue;

    {
      const char *name = value + name_start;
      size_t nlen = name_end - name_start;
      const char *rest = value + name_end;
      size_t rlen = dir_end - name_end;

      if (csp_eq_ci_range(name, nlen, "default-src")) {
        policy->has_policy = 1;
        csp_parse_sources(&policy->rules[HTTP_CSP_DEFAULT_SRC], rest, rlen);
      } else if (csp_eq_ci_range(name, nlen, "script-src")) {
        policy->has_policy = 1;
        csp_parse_sources(&policy->rules[HTTP_CSP_SCRIPT_SRC], rest, rlen);
      } else if (csp_eq_ci_range(name, nlen, "style-src")) {
        policy->has_policy = 1;
        csp_parse_sources(&policy->rules[HTTP_CSP_STYLE_SRC], rest, rlen);
      } else if (csp_eq_ci_range(name, nlen, "img-src")) {
        policy->has_policy = 1;
        csp_parse_sources(&policy->rules[HTTP_CSP_IMG_SRC], rest, rlen);
      } else if (csp_eq_ci_range(name, nlen, "media-src")) {
        policy->has_policy = 1;
        csp_parse_sources(&policy->rules[HTTP_CSP_MEDIA_SRC], rest, rlen);
      } else if (csp_eq_ci_range(name, nlen, "upgrade-insecure-requests")) {
        policy->has_policy = 1;
        policy->upgrade_insecure_requests = 1;
      } else if (csp_eq_ci_range(name, nlen, "block-all-mixed-content")) {
        policy->has_policy = 1;
        policy->block_all_mixed_content = 1;
      }
    }
  }
}

static const struct http_csp_rule *csp_effective_rule(
    const struct http_csp_policy *policy, enum http_csp_directive dir) {
  if (!policy || !policy->has_policy) return NULL;
  if (dir < HTTP_CSP_DIR_COUNT && policy->rules[dir].present)
    return &policy->rules[dir];
  if (policy->rules[HTTP_CSP_DEFAULT_SRC].present)
    return &policy->rules[HTTP_CSP_DEFAULT_SRC];
  return NULL;
}

int http_csp_allow_inline_script(const struct http_csp_policy *policy) {
  const struct http_csp_rule *r = csp_effective_rule(policy, HTTP_CSP_SCRIPT_SRC);
  if (!r) return 1;
  if (r->allow_none || r->nonce_count > 0u) return 0; /* CSP2 §4.2 */
  return r->allow_unsafe_inline ? 1 : 0;
}

int http_csp_allow_inline_script_nonce(const struct http_csp_policy *policy,
                                       const char *nonce) {
  const struct http_csp_rule *r = csp_effective_rule(policy, HTTP_CSP_SCRIPT_SRC);
  int matched = 0;
  size_t i;
  if (!r) return 1;
  if (r->allow_none) return 0;
  if (r->nonce_count > 0u) {
    if (!nonce || !nonce[0]) return 0;
    for (i = 0u; i < r->nonce_count; ++i) {
      matched |= csp_ct_eq(r->nonces[i], nonce);
    }
    return matched ? 1 : 0;
  }
  return r->allow_unsafe_inline ? 1 : 0;
}

int http_csp_allow_inline_style(const struct http_csp_policy *policy) {
  const struct http_csp_rule *r = csp_effective_rule(policy, HTTP_CSP_STYLE_SRC);
  if (!r) return 1;
  if (r->allow_none) return 0;
  return (r->allow_unsafe_inline || r->allow_any) ? 1 : 0;
}

static int csp_host_pattern_match(const char *pattern, const char *host) {
  if (!pattern || !host || !pattern[0] || !host[0]) return 0;
  if (pattern[0] == '*' && pattern[1] == '.') {
    const char *suffix = pattern + 2;
    size_t hlen = 0u, slen = 0u, off, i;
    while (host[hlen]) hlen++;
    while (suffix[slen]) slen++;
    if (hlen <= slen) return 0;
    off = hlen - slen;
    if (host[off - 1u] != '.') return 0;
    for (i = 0u; i < slen; ++i) {
      if (csp_lower(host[off + i]) != csp_lower(suffix[i])) return 0;
    }
    return 1;
  }
  return csp_eq_ci(pattern, host);
}

int http_csp_allow_url(const struct http_csp_policy *policy,
                       enum http_csp_directive directive,
                       const char *page_origin_host, int page_secure,
                       const char *target_url) {
  const struct http_csp_rule *r;
  int target_https = 0;
  int target_data = 0;
  char host[192];
  size_t i, hlen = 0u;

  if (!target_url || !target_url[0]) return 0;
  r = csp_effective_rule(policy, directive);
  if (!r) return 1;
  if (r->allow_none) return 0;

  if (csp_prefix_ci(target_url, "data:")) {
    target_data = 1;
    return r->allow_data ? 1 : 0;
  }
  (void)target_data;
  if (csp_prefix_ci(target_url, "https://")) {
    target_https = 1;
    i = 8u;
  } else if (csp_prefix_ci(target_url, "http://")) {
    target_https = 0;
    i = 7u;
  } else {
    return 0;
  }
  if (policy->block_all_mixed_content && page_secure && !target_https) return 0;
  while (target_url[i] && target_url[i] != '/' && target_url[i] != ':' &&
         target_url[i] != '?' && target_url[i] != '#' &&
         hlen + 1u < sizeof(host)) {
    host[hlen++] = csp_lower(target_url[i++]);
  }
  host[hlen] = '\0';
  if (hlen == 0u) return 0;

  if (r->allow_any) return 1;
  if (r->allow_https && target_https) return 1;
  if (r->allow_self && page_origin_host && csp_eq_ci(host, page_origin_host))
    return 1;
  for (i = 0u; i < r->host_count; ++i) {
    if (csp_host_pattern_match(r->hosts[i], host)) return 1;
  }
  return 0;
}

/*
 * userland/bin/capybrowse/browser_oauth_pkce.c
 *
 * P14b-1 (Etapa 16B): Freestanding OAuth 2.0 + PKCE (S256, RFC 7636).
 * Reuses BearSSL `br_sha256_*`; enforces strict unreserved verifier rules,
 * constant-time CSRF `state` verification, and safe URL percent-encoding.
 */
#include "browser_oauth_pkce.h"

#include "bearssl_hash.h"

static size_t pk_strlen(const char *s) {
  size_t n = 0u;
  if (!s) return 0u;
  while (s[n]) n++;
  return n;
}

static int pk_unreserved(unsigned char c) {
  if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
      (c >= '0' && c <= '9'))
    return 1;
  return (c == '-' || c == '.' || c == '_' || c == '~');
}

static int pk_has_ctl(const char *s) {
  size_t i = 0u;
  if (!s) return 1;
  while (s[i]) {
    unsigned char c = (unsigned char)s[i++];
    if (c < 0x20u || c == 0x7fu) return 1;
  }
  return 0;
}

static int pk_streq_ct(const char *a, const char *b) {
  size_t la = pk_strlen(a);
  size_t lb = pk_strlen(b);
  unsigned char diff = (unsigned char)(la != lb ? 1u : 0u);
  size_t n = la < lb ? la : lb;
  size_t i;
  if (!a || !b || la == 0u) return 0;
  for (i = 0u; i < n; ++i) {
    diff |= (unsigned char)((unsigned char)a[i] ^ (unsigned char)b[i]);
  }
  return diff == 0u;
}

static int pk_putc(char *out, size_t cap, size_t *pos, char c) {
  if (*pos + 1u >= cap) return -1;
  out[(*pos)++] = c;
  return 0;
}

static int pk_puts(char *out, size_t cap, size_t *pos, const char *s) {
  while (*s) {
    if (pk_putc(out, cap, pos, *s++) != 0) return -1;
  }
  return 0;
}

static int pk_put_pct(char *out, size_t cap, size_t *pos, const char *s) {
  static const char hex[] = "0123456789ABCDEF";
  size_t i = 0u;
  if (!s) return -1;
  while (s[i]) {
    unsigned char c = (unsigned char)s[i++];
    if (c < 0x20u || c == 0x7fu) return -1;
    if (pk_unreserved(c)) {
      if (pk_putc(out, cap, pos, (char)c) != 0) return -1;
    } else {
      if (pk_putc(out, cap, pos, '%') != 0 ||
          pk_putc(out, cap, pos, hex[(c >> 4) & 0xFu]) != 0 ||
          pk_putc(out, cap, pos, hex[c & 0xFu]) != 0)
        return -1;
    }
  }
  return 0;
}

static int pk_hex_val(char c) {
  if (c >= '0' && c <= '9') return (int)(c - '0');
  if (c >= 'a' && c <= 'f') return (int)(c - 'a' + 10);
  if (c >= 'A' && c <= 'F') return (int)(c - 'A' + 10);
  return -1;
}

static int pk_pct_decode(const char *src, size_t src_len,
                         char *out, size_t out_cap) {
  size_t i = 0u, pos = 0u;
  if (!src || !out || out_cap == 0u) return -1;
  while (i < src_len) {
    unsigned char c = (unsigned char)src[i++];
    if (c == '+') {
      c = ' ';
    } else if (c == '%') {
      int hi, lo;
      if (i + 1u >= src_len) return -1;
      hi = pk_hex_val(src[i]);
      lo = pk_hex_val(src[i + 1u]);
      if (hi < 0 || lo < 0) return -1;
      c = (unsigned char)((hi << 4) | lo);
      i += 2u;
    }
    if (c < 0x20u || c == 0x7fu) return -1;
    if (pos + 1u >= out_cap) return -1;
    out[pos++] = (char)c;
  }
  out[pos] = '\0';
  return 0;
}

size_t browser_pkce_base64url(const uint8_t *in, size_t in_len,
                              char *out, size_t out_cap) {
  static const char alpha[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  size_t i = 0u, pos = 0u;
  if (!out || out_cap == 0u) return 0u;
  if (!in && in_len > 0u) return 0u;
  while (i < in_len) {
    uint32_t v = ((uint32_t)in[i]) << 16;
    size_t rem = in_len - i;
    if (rem > 1u) v |= ((uint32_t)in[i + 1u]) << 8;
    if (rem > 2u) v |= (uint32_t)in[i + 2u];
    if (pos + (rem >= 3u ? 4u : rem + 1u) >= out_cap) return 0u;
    out[pos++] = alpha[(v >> 18) & 0x3Fu];
    out[pos++] = alpha[(v >> 12) & 0x3Fu];
    if (rem > 1u) out[pos++] = alpha[(v >> 6) & 0x3Fu];
    if (rem > 2u) out[pos++] = alpha[v & 0x3Fu];
    i += 3u;
  }
  out[pos] = '\0';
  return pos;
}

int browser_pkce_verifier_valid(const char *verifier) {
  size_t len = pk_strlen(verifier);
  size_t i;
  if (len < BROWSER_PKCE_VERIFIER_MIN || len > BROWSER_PKCE_VERIFIER_MAX)
    return 0;
  for (i = 0u; i < len; ++i) {
    if (!pk_unreserved((unsigned char)verifier[i])) return 0;
  }
  return 1;
}

int browser_pkce_challenge_s256(const char *verifier,
                                char *out_challenge, size_t out_cap) {
  br_sha256_context ctx;
  uint8_t digest[32];
  size_t out_len;
  if (!out_challenge || out_cap < BROWSER_PKCE_CHALLENGE_LEN + 1u) return -1;
  if (!browser_pkce_verifier_valid(verifier)) return -1;
  br_sha256_init(&ctx);
  br_sha256_update(&ctx, verifier, pk_strlen(verifier));
  br_sha256_out(&ctx, digest);
  out_len = browser_pkce_base64url(digest, sizeof(digest), out_challenge, out_cap);
  return (out_len == BROWSER_PKCE_CHALLENGE_LEN) ? 0 : -1;
}

int browser_pkce_from_entropy(const uint8_t entropy[32],
                              char *out_verifier, size_t verifier_cap,
                              char *out_challenge, size_t challenge_cap) {
  if (!entropy || !out_verifier || verifier_cap < BROWSER_PKCE_VERIFIER_MIN + 1u)
    return -1;
  if (browser_pkce_base64url(entropy, 32u, out_verifier, verifier_cap) !=
      BROWSER_PKCE_VERIFIER_MIN)
    return -1;
  return browser_pkce_challenge_s256(out_verifier, out_challenge, challenge_cap);
}

static int pk_scheme_ok(const char *url) {
  static const char http[] = "http://";
  static const char https[] = "https://";
  size_t i;
  int ok = 1;
  for (i = 0u; http[i]; ++i) {
    char c = url[i];
    if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
    if (c != http[i]) { ok = 0; break; }
  }
  if (ok) return 1;
  ok = 1;
  for (i = 0u; https[i]; ++i) {
    char c = url[i];
    if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
    if (c != https[i]) { ok = 0; break; }
  }
  return ok;
}

int browser_oauth_build_auth_url(const char *auth_endpoint,
                                 const char *client_id,
                                 const char *redirect_uri,
                                 const char *scope,
                                 const char *state,
                                 const char *challenge,
                                 char *out_url, size_t out_cap) {
  size_t pos = 0u, i;
  int has_q = 0;
  if (!auth_endpoint || !client_id || !client_id[0] || !redirect_uri ||
      !redirect_uri[0] || !state || !state[0] || !challenge || !out_url)
    return -1;
  if (pk_has_ctl(auth_endpoint) || !pk_scheme_ok(auth_endpoint) ||
      pk_strlen(challenge) != BROWSER_PKCE_CHALLENGE_LEN)
    return -1;
  for (i = 0u; auth_endpoint[i]; ++i) {
    if (auth_endpoint[i] == '#') return -1;
    if (auth_endpoint[i] == '?') has_q = 1;
  }
  if (pk_puts(out_url, out_cap, &pos, auth_endpoint) != 0 ||
      pk_puts(out_url, out_cap, &pos, has_q ? "&" : "?") != 0 ||
      pk_puts(out_url, out_cap, &pos, "response_type=code&client_id=") != 0 ||
      pk_put_pct(out_url, out_cap, &pos, client_id) != 0 ||
      pk_puts(out_url, out_cap, &pos, "&redirect_uri=") != 0 ||
      pk_put_pct(out_url, out_cap, &pos, redirect_uri) != 0 ||
      pk_puts(out_url, out_cap, &pos, "&state=") != 0 ||
      pk_put_pct(out_url, out_cap, &pos, state) != 0 ||
      pk_puts(out_url, out_cap, &pos, "&code_challenge=") != 0 ||
      pk_put_pct(out_url, out_cap, &pos, challenge) != 0 ||
      pk_puts(out_url, out_cap, &pos, "&code_challenge_method=S256") != 0)
    return -1;
  if (scope && scope[0]) {
    if (pk_puts(out_url, out_cap, &pos, "&scope=") != 0 ||
        pk_put_pct(out_url, out_cap, &pos, scope) != 0)
      return -1;
  }
  out_url[pos] = '\0';
  return 0;
}

int browser_oauth_validate_callback(const char *expected_state,
                                    const char *callback_url,
                                    char *out_code, size_t code_cap) {
  const char *q = NULL;
  char got_state[256];
  char got_code[256];
  int has_state = 0, has_code = 0, has_err = 0;
  size_t i = 0u;

  if (!expected_state || !expected_state[0] || !callback_url || !out_code ||
      code_cap == 0u || pk_has_ctl(callback_url))
    return -1;
  while (callback_url[i]) {
    if (callback_url[i] == '?') { q = callback_url + i + 1u; break; }
    i++;
  }
  if (!q) return -1;
  got_state[0] = '\0';
  got_code[0] = '\0';

  while (*q && *q != '#') {
    const char *ks = q, *eq = NULL, *ve;
    while (*q && *q != '&' && *q != '#') {
      if (*q == '=' && !eq) eq = q;
      q++;
    }
    ve = q;
    if (eq && eq > ks) {
      size_t klen = (size_t)(eq - ks);
      const char *vs = eq + 1u;
      size_t vlen = (size_t)(ve - vs);
      if (klen == 5u && ks[0] == 'e' && ks[1] == 'r' && ks[2] == 'r' &&
          ks[3] == 'o' && ks[4] == 'r') {
        has_err = 1;
      } else if (klen == 5u && ks[0] == 's' && ks[1] == 't' && ks[2] == 'a' &&
                 ks[3] == 't' && ks[4] == 'e') {
        if (pk_pct_decode(vs, vlen, got_state, sizeof(got_state)) != 0) return -1;
        has_state = 1;
      } else if (klen == 4u && ks[0] == 'c' && ks[1] == 'o' && ks[2] == 'd' &&
                 ks[3] == 'e') {
        if (pk_pct_decode(vs, vlen, got_code, sizeof(got_code)) != 0) return -1;
        has_code = 1;
      }
    }
    if (*q == '&') q++;
  }
  if (has_err || !has_state || !has_code || !got_code[0]) return -1;
  if (!pk_streq_ct(expected_state, got_state)) return -1;
  {
    size_t clen = pk_strlen(got_code);
    if (clen + 1u > code_cap) return -1;
    for (i = 0u; i <= clen; ++i) out_code[i] = got_code[i];
  }
  return 0;
}

int browser_oauth_build_token_body(const char *client_id,
                                   const char *redirect_uri,
                                   const char *code,
                                   const char *verifier,
                                   char *out_body, size_t out_cap) {
  size_t pos = 0u;
  if (!client_id || !client_id[0] || !redirect_uri || !redirect_uri[0] ||
      !code || !code[0] || !browser_pkce_verifier_valid(verifier) || !out_body)
    return -1;
  if (pk_puts(out_body, out_cap, &pos, "grant_type=authorization_code&code=") != 0 ||
      pk_put_pct(out_body, out_cap, &pos, code) != 0 ||
      pk_puts(out_body, out_cap, &pos, "&redirect_uri=") != 0 ||
      pk_put_pct(out_body, out_cap, &pos, redirect_uri) != 0 ||
      pk_puts(out_body, out_cap, &pos, "&client_id=") != 0 ||
      pk_put_pct(out_body, out_cap, &pos, client_id) != 0 ||
      pk_puts(out_body, out_cap, &pos, "&code_verifier=") != 0 ||
      pk_put_pct(out_body, out_cap, &pos, verifier) != 0)
    return -1;
  out_body[pos] = '\0';
  return (int)pos;
}

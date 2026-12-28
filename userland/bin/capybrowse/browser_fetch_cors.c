/*
 * userland/bin/capybrowse/browser_fetch_cors.c
 *
 * P14b-2e (Etapa 16B): Fetch-compliant extended CORS + OPTIONS preflight
 * validation (credentials vs wildcard `*` rejection, duplicate ACAO rejection,
 * method and header list checks). Pure freestanding C11.
 */
#include "browser_fetch.h"

#include "capylibc-net/capy_net.h"

static char bfc_lower(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static int bfc_eq_ci(const char *a, const char *b) {
  if (!a || !b) return 0;
  while (*a && *b) {
    if (bfc_lower(*a) != bfc_lower(*b)) return 0;
    a++; b++;
  }
  return *a == '\0' && *b == '\0';
}

static int bfc_eq_ci_range(const char *s, size_t len, const char *lit,
                           size_t lit_len) {
  size_t i;
  if (!s || !lit || len != lit_len) return 0;
  for (i = 0u; i < len; ++i) {
    if (bfc_lower(s[i]) != bfc_lower(lit[i])) return 0;
  }
  return 1;
}

static int bfc_csv_has_token(const char *csv, const char *tok, size_t tok_len,
                             int allow_wildcard) {
  size_t i = 0u;
  if (!csv || !tok || tok_len == 0u) return 0;
  while (csv[i]) {
    size_t start, end;
    while (csv[i] == ' ' || csv[i] == '\t' || csv[i] == ',') i++;
    start = i;
    while (csv[i] && csv[i] != ',') i++;
    end = i;
    while (end > start && (csv[end - 1u] == ' ' || csv[end - 1u] == '\t'))
      end--;
    if (end > start) {
      if (allow_wildcard && end - start == 1u && csv[start] == '*') return 1;
      if (bfc_eq_ci_range(csv + start, end - start, tok, tok_len)) return 1;
    }
  }
  return 0;
}

static const char *bfc_single_header(const struct http_response *resp,
                                     const char *name, int *ambiguous) {
  const char *found = NULL;
  uint32_t i;
  if (ambiguous) *ambiguous = 0;
  if (!resp || !name) return NULL;
  for (i = 0u; i < resp->header_count && i < HTTP_MAX_HEADERS; ++i) {
    if (bfc_eq_ci(resp->headers[i].name, name)) {
      if (found) {
        if (ambiguous) *ambiguous = 1;
        return NULL;
      }
      found = resp->headers[i].value;
    }
  }
  return found;
}

int browser_fetch_cors_allowed_ex(const struct browser_fetch_ctx *ctx,
                                  const char *target_url,
                                  int with_credentials,
                                  const struct http_response *resp) {
  char page_orig[CAPY_HTTP_MAX_HEADER_VALUE];
  char target_orig[CAPY_HTTP_MAX_HEADER_VALUE];
  const char *acao;
  const char *acac;
  int amb = 0;

  if (!ctx || !ctx->page_url[0] || !target_url) return 0;
  if (!browser_fetch_origin(ctx->page_url, page_orig, sizeof(page_orig)) ||
      !browser_fetch_origin(target_url, target_orig, sizeof(target_orig)))
    return 0;
  if (bfc_eq_ci(page_orig, target_orig)) return 1;
  if (!resp) return 0;

  acao = bfc_single_header(resp, "Access-Control-Allow-Origin", &amb);
  if (amb || !acao) return 0;

  if (with_credentials) {
    if (acao[0] == '*' && acao[1] == '\0') return 0;
    acac = bfc_single_header(resp, "Access-Control-Allow-Credentials", &amb);
    if (amb || !acac || !bfc_eq_ci(acac, "true")) return 0;
  } else if (acao[0] == '*' && acao[1] == '\0') {
    return 1;
  }
  return bfc_eq_ci(acao, page_orig);
}

static int bfc_simple_method(const char *m) {
  return bfc_eq_ci(m, "GET") || bfc_eq_ci(m, "HEAD") || bfc_eq_ci(m, "POST");
}

int browser_fetch_cors_preflight_allowed(const struct browser_fetch_ctx *ctx,
                                         const char *target_url,
                                         const char *req_method,
                                         const char *req_headers_csv,
                                         int with_credentials,
                                         const struct http_response *opt_resp) {
  const char *allow_methods;
  const char *allow_headers;
  size_t mlen = 0u;
  int amb = 0;

  if (!ctx || !target_url || !req_method || !req_method[0] || !opt_resp)
    return 0;
  if (browser_fetch_same_origin(ctx->page_url, target_url)) return 1;
  if (opt_resp->status_code < 200 || opt_resp->status_code >= 300) return 0;
  if (!browser_fetch_cors_allowed_ex(ctx, target_url, with_credentials,
                                     opt_resp))
    return 0;

  while (req_method[mlen]) mlen++;
  if (!bfc_simple_method(req_method)) {
    allow_methods = bfc_single_header(opt_resp, "Access-Control-Allow-Methods",
                                      &amb);
    if (amb || !allow_methods ||
        !bfc_csv_has_token(allow_methods, req_method, mlen, !with_credentials))
      return 0;
  }

  if (req_headers_csv && req_headers_csv[0]) {
    size_t i = 0u;
    allow_headers = bfc_single_header(opt_resp, "Access-Control-Allow-Headers",
                                      &amb);
    if (amb || !allow_headers) return 0;
    while (req_headers_csv[i]) {
      size_t start, end;
      while (req_headers_csv[i] == ' ' || req_headers_csv[i] == '\t' ||
             req_headers_csv[i] == ',')
        i++;
      start = i;
      while (req_headers_csv[i] && req_headers_csv[i] != ',') i++;
      end = i;
      while (end > start &&
             (req_headers_csv[end - 1u] == ' ' ||
              req_headers_csv[end - 1u] == '\t'))
        end--;
      if (end > start &&
          !bfc_csv_has_token(allow_headers, req_headers_csv + start,
                             end - start, !with_credentials)) {
        return 0;
      }
    }
  }
  return 1;
}

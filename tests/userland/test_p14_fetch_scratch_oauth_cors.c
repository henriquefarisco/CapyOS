/*
 * tests/userland/test_p14_fetch_scratch_oauth_cors.c
 *
 * P13b-2e / P14b-2e (Etapa 16B) host ASan/UBSan+LSan verification:
 *   1. 8 pthreads x 25 concurrent requests on ONE browser_fetch_ctx using
 *      per-request scratch handles + caller body buffers (zero overwrite,
 *      zero busy leaks, overflow >8 slots safe, clean destroy).
 *   2. OAuth2 + PKCE S256 multi-origin redirect flow with HttpOnly/SameSite/
 *      Secure cookies (HttpOnly hidden from JS, SameSite Lax/Strict enforced).
 *   3. 301/302/303 (POST->GET drop body) vs 307/308 (preserve same-origin,
 *      fail-closed cross-origin without authorization).
 *   4. CORS + OPTIONS preflight (exact origin, credentials vs `*` rejection,
 *      duplicate ACAO rejection, Allow-Methods & Allow-Headers checks).
 */
#define _POSIX_C_SOURCE 200809L
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "browser_downloads.h"
#include "browser_fetch.h"
#include "browser_oauth_pkce.h"
#include "capylibc-net/capy_net.h"

static int g_failures = 0;
#define CHECK(cond, msg)                                                      \
  do {                                                                        \
    if (!(cond)) {                                                            \
      fprintf(stderr, "FAIL: %s (%s:%d)\n", (msg), __FILE__, __LINE__);       \
      __atomic_add_fetch(&g_failures, 1, __ATOMIC_RELAXED);                   \
    }                                                                         \
  } while (0)

/* Thread-safe fake capy_http_exchange echoing URL + Cookie header back. */
int capy_http_exchange(const char *url,
                       const struct capy_http_request_opts *opts,
                       uint8_t *body_buf, size_t body_buf_cap,
                       struct capy_http_response *out) {
  char reply[256];
  int n;
  memset(out, 0, sizeof(*out));
  /* Stagger briefly to force concurrent scratch overlap across threads. */
  {
    struct timespec ts = {0, 500000L};
    (void)nanosleep(&ts, NULL);
  }
  n = snprintf(reply, sizeof(reply), "%s|%s", url ? url : "",
               (opts && opts->cookie_header) ? opts->cookie_header : "");
  if (n < 0 || (size_t)n > body_buf_cap) return -1;
  memcpy(body_buf, reply, (size_t)n);
  out->status_code = 200;
  out->body_len = (size_t)n;
  out->content_length = (size_t)n;
  return 0;
}

int capy_http_download_stream(const char *url,
                              const struct capy_http_request_opts *opts,
                              capy_http_stream_write_fn cb, void *ctx,
                              struct capy_http_response *out) {
  (void)url; (void)opts; (void)cb; (void)ctx; (void)out;
  return -1;
}
int capy_http_get_with_headers(const char *url,
                               const struct capy_http_header *hdrs, int cnt,
                               uint8_t *buf, size_t cap,
                               struct capy_http_response *out) {
  (void)url; (void)hdrs; (void)cnt; (void)buf; (void)cap; (void)out;
  return -1;
}
int capy_open(const char *p, int fl, int m) { (void)p; (void)fl; (void)m; return -1; }
long capy_write(int fd, const void *b, size_t n) { (void)fd; (void)b; (void)n; return -1; }
int capy_close(int fd) { (void)fd; return 0; }
int capy_mkdir(const char *p) { (void)p; return -1; }
int capy_unlink(const char *p) { (void)p; return -1; }
int capy_rename(const char *a, const char *b) { (void)a; (void)b; return -1; }
int browser_navigation_resolve_redirect(const char *base, const char *loc,
                                        char *out, size_t cap) {
  (void)base; (void)loc; (void)out; (void)cap; return -1;
}

struct worker_arg {
  struct browser_fetch_ctx *ctx;
  int tid;
};

static void *fetch_worker(void *arg) {
  struct worker_arg *w = (struct worker_arg *)arg;
  for (int i = 0; i < 25; ++i) {
    char url[128], expected[192];
    uint8_t body[256];
    struct http_response resp;
    memset(&resp, 0, sizeof(resp));
    snprintf(url, sizeof(url), "https://app.example.test/t%d/r%d", w->tid, i);
    snprintf(expected, sizeof(expected), "%s|sid=SHARED_SESS", url);
    int rc = browser_fetch_exchange_into(
        w->ctx, "GET", url, NULL, NULL, 0u, NULL, 0, NULL, body, sizeof(body),
        &resp, 100L, 1);
    CHECK(rc >= 0 && resp.status_code == 200 &&
          resp.body_len == strlen(expected) &&
          memcmp(body, expected, resp.body_len) == 0,
          "concurrent per-request fetch response intact");
  }
  return NULL;
}

static void test_concurrent_scratch(void) {
  static struct browser_fetch_ctx ctx;
  struct browser_fetch_scratch *handles[12];
  pthread_t th[8];
  struct worker_arg args[8];

  browser_fetch_init(&ctx);
  /* Acquire 12 handles simultaneously (> 8 pooled slots -> overflow safe). */
  for (int i = 0; i < 12; ++i) {
    handles[i] = browser_fetch_scratch_acquire(&ctx);
    CHECK(handles[i] != NULL, "acquire scratch slot/overflow");
  }
  CHECK(browser_fetch_scratch_busy_count(&ctx) == BROWSER_FETCH_SCRATCH_SLOTS,
        "all 8 pooled slots busy");
  for (int i = 0; i < 12; ++i) browser_fetch_scratch_release(&ctx, handles[i]);
  CHECK(browser_fetch_scratch_busy_count(&ctx) == 0u, "all slots released");

  /* Seed one shared cookie and run 200 concurrent requests across 8 threads. */
  {
    struct http_response seed;
    memset(&seed, 0, sizeof(seed));
    seed.header_count = 1u;
    strcpy(seed.headers[0].name, "Set-Cookie");
    strcpy(seed.headers[0].value, "sid=SHARED_SESS; HttpOnly; Secure; SameSite=Lax");
    CHECK(http_cookie_jar_set_from_response(&ctx.session.jar, "app.example.test",
                                            "/", &seed, 100L) == 1, "seed cookie");
  }
  for (int t = 0; t < 8; ++t) {
    args[t].ctx = &ctx;
    args[t].tid = t;
    CHECK(pthread_create(&th[t], NULL, fetch_worker, &args[t]) == 0, "spawn thread");
  }
  for (int t = 0; t < 8; ++t) (void)pthread_join(th[t], NULL);
  CHECK(browser_fetch_scratch_busy_count(&ctx) == 0u, "zero busy after threads");
  CHECK(ctx.transport_calls == 200u, "200 concurrent transport calls counted");
  browser_fetch_destroy(&ctx);
}

static void test_oauth_pkce_redirects_cookies_cors(void) {
  static struct browser_fetch_ctx ctx;
  struct http_response r_auth, r_opt;
  char verifier[64], challenge[64], auth_url[BROWSER_OAUTH_URL_MAX];
  char code[128], tok_body[BROWSER_OAUTH_URL_MAX], cbuf[256];
  uint8_t ent[32];
  const char *next_method = NULL;
  int drop_body = 0;

  browser_fetch_init(&ctx);
  browser_fetch_set_document_context(&ctx, "https://app.example.test:8443/home", NULL);

  /* 1. OAuth2 + PKCE S256 multi-origin redirect flow. */
  for (size_t i = 0u; i < sizeof(ent); ++i) ent[i] = (uint8_t)(i * 13u + 5u);
  CHECK(browser_pkce_from_entropy(ent, verifier, sizeof(verifier),
                                  challenge, sizeof(challenge)) == 0, "pkce gen");
  CHECK(browser_oauth_build_auth_url(
            "https://auth.example.test:9443/authorize", "demo-client",
            "https://app.example.test:8443/callback", "openid", "csrf-xyz-99",
            challenge, auth_url, sizeof(auth_url)) == 0, "auth url");

  /* Auth server sets HttpOnly + Secure + SameSite=Lax cookie on auth origin. */
  memset(&r_auth, 0, sizeof(r_auth));
  r_auth.header_count = 2u;
  strcpy(r_auth.headers[0].name, "Set-Cookie");
  strcpy(r_auth.headers[0].value, "asid=OPAQUE99; Path=/; HttpOnly; Secure; SameSite=Lax");
  strcpy(r_auth.headers[1].name, "Set-Cookie");
  strcpy(r_auth.headers[1].value, "strictk=1; Path=/; Secure; SameSite=Strict");
  CHECK(http_cookie_jar_set_from_response(&ctx.session.jar, "auth.example.test",
                                          "/authorize", &r_auth, 100L) == 2,
        "auth cookies stored");

  /* JS (for_js=1) must NOT see HttpOnly `asid`. */
  cbuf[0] = '\0';
  (void)http_cookie_jar_header_ex(&ctx.session.jar, "auth.example.test", "/",
                                  1, 1, 1, 1, 100L, cbuf, sizeof(cbuf));
  CHECK(strstr(cbuf, "asid=") == NULL && strstr(cbuf, "strictk=1") != NULL,
        "HttpOnly hidden from JS");

  /* Cross-site POST must NOT send SameSite=Lax or Strict cookies. */
  cbuf[0] = '\0';
  (void)http_cookie_jar_header_ex(&ctx.session.jar, "auth.example.test", "/token",
                                  1, 0, 0, 0, 100L, cbuf, sizeof(cbuf));
  CHECK(strstr(cbuf, "asid=") == NULL && strstr(cbuf, "strictk=") == NULL,
        "SameSite blocks cross-site POST");

  /* Top-level GET cross-site navigation sends Lax but NOT Strict. */
  cbuf[0] = '\0';
  (void)http_cookie_jar_header_ex(&ctx.session.jar, "auth.example.test", "/authorize",
                                  1, 0, 1, 0, 100L, cbuf, sizeof(cbuf));
  CHECK(strstr(cbuf, "asid=OPAQUE99") != NULL && strstr(cbuf, "strictk=") == NULL,
        "SameSite Lax allows top-level GET, Strict blocked");

  /* Validate callback state & exchange code+verifier. */
  CHECK(browser_oauth_validate_callback(
            "csrf-xyz-99",
            "https://app.example.test:8443/callback?code=c0d3&state=csrf-xyz-99",
            code, sizeof(code)) == 0 && strcmp(code, "c0d3") == 0, "cb ok");
  CHECK(browser_oauth_validate_callback(
            "csrf-xyz-99",
            "https://app.example.test:8443/callback?code=c0d3&state=WRONG",
            code, sizeof(code)) != 0, "cb CSRF state rejected");
  CHECK(browser_oauth_build_token_body(
            "demo-client", "https://app.example.test:8443/callback", code,
            verifier, tok_body, sizeof(tok_body)) > 0 &&
        strstr(tok_body, "code_verifier=") != NULL, "token body built");

  /* 2. Redirect matrix: 301/302/303 vs 307/308. */
  CHECK(browser_downloads_redirect_policy(301, "POST", 1, 0, &next_method, &drop_body) == 0 &&
        strcmp(next_method, "GET") == 0 && drop_body == 1, "301 POST->GET");
  CHECK(browser_downloads_redirect_policy(302, "POST", 0, 0, &next_method, &drop_body) == 0 &&
        strcmp(next_method, "GET") == 0 && drop_body == 1, "302 POST->GET");
  CHECK(browser_downloads_redirect_policy(303, "POST", 0, 0, &next_method, &drop_body) == 0 &&
        strcmp(next_method, "GET") == 0 && drop_body == 1, "303 POST->GET");
  CHECK(browser_downloads_redirect_policy(307, "POST", 1, 0, &next_method, &drop_body) == 0 &&
        strcmp(next_method, "POST") == 0 && drop_body == 0, "307 same-origin keeps POST");
  CHECK(browser_downloads_redirect_policy(308, "POST", 0, 0, &next_method, &drop_body) != 0,
        "308 cross-origin POST denied without auth");

  /* 3. CORS + OPTIONS preflight checks. */
  memset(&r_opt, 0, sizeof(r_opt));
  r_opt.status_code = 204;
  r_opt.header_count = 4u;
  strcpy(r_opt.headers[0].name, "Access-Control-Allow-Origin");
  strcpy(r_opt.headers[0].value, "https://app.example.test:8443");
  strcpy(r_opt.headers[1].name, "Access-Control-Allow-Credentials");
  strcpy(r_opt.headers[1].value, "true");
  strcpy(r_opt.headers[2].name, "Access-Control-Allow-Methods");
  strcpy(r_opt.headers[2].value, "GET, PUT, OPTIONS");
  strcpy(r_opt.headers[3].name, "Access-Control-Allow-Headers");
  strcpy(r_opt.headers[3].value, "Authorization, X-Custom");
  CHECK(browser_fetch_cors_preflight_allowed(
            &ctx, "https://auth.example.test:9443/api", "PUT",
            "Authorization, x-custom", 1, &r_opt) == 1, "preflight allow ok");
  CHECK(browser_fetch_cors_preflight_allowed(
            &ctx, "https://auth.example.test:9443/api", "DELETE",
            "Authorization", 1, &r_opt) == 0, "preflight unapproved method denied");
  CHECK(browser_fetch_cors_preflight_allowed(
            &ctx, "https://auth.example.test:9443/api", "PUT",
            "X-Evil", 1, &r_opt) == 0, "preflight unapproved header denied");
  /* Wildcard `*` with credentials MUST be rejected. */
  strcpy(r_opt.headers[0].value, "*");
  CHECK(browser_fetch_cors_allowed_ex(&ctx, "https://auth.example.test:9443/api",
                                      1, &r_opt) == 0, "wildcard+creds rejected");
  CHECK(browser_fetch_cors_allowed_ex(&ctx, "https://auth.example.test:9443/api",
                                      0, &r_opt) == 1, "wildcard w/o creds allowed");
  /* Duplicate ACAO MUST be rejected. */
  strcpy(r_opt.headers[0].value, "https://app.example.test:8443");
  r_opt.header_count = 5u;
  strcpy(r_opt.headers[4].name, "Access-Control-Allow-Origin");
  strcpy(r_opt.headers[4].value, "https://app.example.test:8443");
  CHECK(browser_fetch_cors_allowed_ex(&ctx, "https://auth.example.test:9443/api",
                                      1, &r_opt) == 0, "duplicate ACAO rejected");

  browser_fetch_destroy(&ctx);
}

int main(void) {
  test_concurrent_scratch();
  test_oauth_pkce_redirects_cookies_cors();
  printf("[test_p14_fetch_scratch_oauth_cors] failures=%d\n", g_failures);
  return g_failures ? 1 : 0;
}

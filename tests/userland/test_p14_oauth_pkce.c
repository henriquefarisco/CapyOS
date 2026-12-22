/*
 * tests/userland/test_p14_oauth_pkce.c — P14b-1 host ASan/UBSan test for
 * RFC 7636 OAuth 2.0 + PKCE (S256), including official Appendix B vector.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "browser_oauth_pkce.h"

int main(void) {
  int f = 0;
  /* RFC 7636 Appendix B official test vector */
  static const char rfc_verifier[] =
      "dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk";
  static const char rfc_challenge[] =
      "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM";
  char challenge[64];
  char verifier[64];
  char url[BROWSER_OAUTH_URL_MAX];
  char code[128];
  char body[BROWSER_OAUTH_URL_MAX];
  uint8_t entropy[32];

  if (browser_pkce_challenge_s256(rfc_verifier, challenge, sizeof(challenge)) != 0 ||
      strcmp(challenge, rfc_challenge) != 0) {
    printf("[FAIL] RFC 7636 Appendix B mismatch: got='%s'\n", challenge);
    f++;
  }

  /* Verifier bounds and character class validation */
  if (browser_pkce_verifier_valid("short_verifier_42_bytes_012345678901234567") != 0) f++;
  if (browser_pkce_verifier_valid("bad!char_verifier_43_bytes_0123456789012345") != 0) f++;
  if (browser_pkce_verifier_valid(rfc_verifier) != 1) f++;

  /* Entropy -> verifier -> S256 challenge roundtrip */
  for (size_t i = 0u; i < sizeof(entropy); ++i) entropy[i] = (uint8_t)(i * 7u + 3u);
  if (browser_pkce_from_entropy(entropy, verifier, sizeof(verifier),
                                challenge, sizeof(challenge)) != 0 ||
      strlen(verifier) != 43u || strlen(challenge) != 43u ||
      !browser_pkce_verifier_valid(verifier)) f++;

  /* Authorization URL builder + dangerous scheme rejection */
  if (browser_oauth_build_auth_url("https://auth.example.test/authorize",
                                   "capy-app", "http://127.0.0.1:8080/cb",
                                   "openid profile", "st-123+x", challenge,
                                   url, sizeof(url)) != 0 ||
      strstr(url, "code_challenge_method=S256") == NULL ||
      strstr(url, "redirect_uri=http%3A%2F%2F127.0.0.1%3A8080%2Fcb") == NULL ||
      strstr(url, "scope=openid%20profile") == NULL ||
      strstr(url, "state=st-123%2Bx") == NULL) f++;
  if (browser_oauth_build_auth_url("javascript:alert(1)", "c", "http://a/b",
                                   NULL, "s", challenge, url, sizeof(url)) == 0) f++;

  /* Callback validation: constant-time state match, reject mismatch/error */
  if (browser_oauth_validate_callback(
          "st-123+x",
          "http://127.0.0.1:8080/cb?code=abc%2F42&state=st-123%2Bx#frag",
          code, sizeof(code)) != 0 ||
      strcmp(code, "abc/42") != 0) f++;
  if (browser_oauth_validate_callback(
          "st-123+x",
          "http://127.0.0.1:8080/cb?code=abc&state=st-123%2By",
          code, sizeof(code)) == 0) f++;
  if (browser_oauth_validate_callback(
          "st-123+x",
          "http://127.0.0.1:8080/cb?error=access_denied&state=st-123%2Bx",
          code, sizeof(code)) == 0) f++;

  /* Token exchange POST body */
  if (browser_oauth_build_token_body("capy-app", "http://127.0.0.1:8080/cb",
                                     "abc/42", rfc_verifier,
                                     body, sizeof(body)) <= 0 ||
      strstr(body, "grant_type=authorization_code") == NULL ||
      strstr(body, "code=abc%2F42") == NULL ||
      strstr(body, "code_verifier=dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk") == NULL) f++;

  printf("[test_p14_oauth_pkce] failures=%d\n", f);
  return f ? 1 : 0;
}

/*
 * userland/bin/capybrowse/browser_oauth_pkce.h
 *
 * P14b-1 (Etapa 16B): Generic OAuth 2.0 + PKCE (S256, RFC 7636) helpers.
 * Pure freestanding C11 reusing BearSSL SHA-256 (no domain-specific logic,
 * zero dynamic allocation, zero secret logging).
 */
#ifndef CAPYOS_BROWSER_OAUTH_PKCE_H
#define CAPYOS_BROWSER_OAUTH_PKCE_H

#include <stddef.h>
#include <stdint.h>

#define BROWSER_PKCE_VERIFIER_MIN 43u
#define BROWSER_PKCE_VERIFIER_MAX 128u
#define BROWSER_PKCE_CHALLENGE_LEN 43u
#define BROWSER_OAUTH_URL_MAX 1024u

/* Base64URL encode without '=' padding (RFC 4648 §5). Returns output length
 * excluding NUL, or 0 on insufficient capacity. */
size_t browser_pkce_base64url(const uint8_t *in, size_t in_len,
                              char *out, size_t out_cap);

/* RFC 7636 §4.1 unreserved character validator (len in 43..128). */
int browser_pkce_verifier_valid(const char *verifier);

/* Derive S256 code_challenge = BASE64URL(SHA256(ASCII(verifier))).
 * Returns 0 on success, -1 on invalid verifier or short buffer. */
int browser_pkce_challenge_s256(const char *verifier,
                                char *out_challenge, size_t out_cap);

/* Build a 43-char code_verifier and its S256 challenge from 32 CSPRNG bytes.
 * Returns 0 on success, -1 on invalid buffers. */
int browser_pkce_from_entropy(const uint8_t entropy[32],
                              char *out_verifier, size_t verifier_cap,
                              char *out_challenge, size_t challenge_cap);

/* Build an RFC 7636 authorization URL (requires http:// or https:// base).
 * Returns 0 on success, -1 on invalid inputs or buffer overflow. */
int browser_oauth_build_auth_url(const char *auth_endpoint,
                                 const char *client_id,
                                 const char *redirect_uri,
                                 const char *scope,
                                 const char *state,
                                 const char *challenge,
                                 char *out_url, size_t out_cap);

/* Validate OAuth callback query string: constant-time `state` match, rejects
 * `error=...`, extracts and percent-decodes `code` (CTL-free).
 * Returns 0 on success, -1 on mismatch/error/malformed input. */
int browser_oauth_validate_callback(const char *expected_state,
                                    const char *callback_url,
                                    char *out_code, size_t code_cap);

/* Format application/x-www-form-urlencoded token exchange body with PKCE
 * code_verifier. Returns body length (excl. NUL) or -1 on error. */
int browser_oauth_build_token_body(const char *client_id,
                                   const char *redirect_uri,
                                   const char *code,
                                   const char *verifier,
                                   char *out_body, size_t out_cap);

#endif /* CAPYOS_BROWSER_OAUTH_PKCE_H */

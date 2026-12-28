/*
 * userland/lib/capylibc-net/capy_net_http_transport.h
 *
 * P13b-2e (Etapa 16B): Internal ALPN TLS handshake + HTTP/2 client bridge
 * connecting capy_net_http_client.c to capy_tls_connect_tcp_alpn() and
 * capy_net_http2_client.{h,c} with clean fallback to HTTP/1.1 Keep-Alive.
 */
#ifndef CAPY_NET_HTTP_TRANSPORT_H
#define CAPY_NET_HTTP_TRANSPORT_H

#include <stddef.h>
#include <stdint.h>

#include "capy_net_http_pool.h"
#include "capylibc-net/capy_net.h"

#define CAPY_HTTP_TR_OK          0
#define CAPY_HTTP_TR_ERR         (-1)
#define CAPY_HTTP_TR_FALLBACK_H1 (-2)
#define CAPY_HTTP_TR_ABORTED     (-3)

typedef int (*capy_http_poll_cb)(void *ctx);
void capy_http_set_active_poll_cb(capy_http_poll_cb cb, void *ctx);
int capy_http_check_aborted(void);

/* Establish fail-closed TLS 1.2/1.3 session on `fd`. When `offer_h2 != 0`, offers
 * ALPN {"h2", "http/1.1"}; otherwise offers {"http/1.1"}. Never downgrades on
 * certificate or handshake failure. */
int capy_http_tls_connect_with_alpn(int fd, const char *host,
                                    struct capy_tls_context **out_tls,
                                    int *out_is_h2, int offer_h2);

/* Returns 1 iff the last TLS connect failed cleanly because the peer
 * negotiated TLS 1.2 with no RFC 8446 §4.1.3 downgrade sentinel. */
int capy_http_tls_needs_v12_retry(void);

/* Execute one HTTP/2 request/response exchange on an ALPN-"h2" TLS connection.
 * Returns CAPY_HTTP_TR_OK, CAPY_HTTP_TR_FALLBACK_H1 (retryable idempotent
 * refusal before headers), or CAPY_HTTP_TR_ERR. Writes `out_keep_conn=1` when
 * the HTTP/2 session remains healthy for reuse in capy_http_pool. */
int capy_http_h2_exchange(struct capy_http_client_conn *conn,
                          const struct capy_url_parts *u,
                          const struct capy_http_request_opts *opts,
                          int reused_conn,
                          uint8_t *body_buf, size_t body_buf_cap,
                          struct capy_http_response *out,
                          int *out_keep_conn);

/* Release the HTTP/2 session state associated with `tls` (if any). */
void capy_http_h2_release_conn(struct capy_tls_context *tls);

/* Content-Encoding classification & bounded gzip/deflate/brotli decompression
 * (32 MiB cap, 200:1 anti-zip-bomb ratio; br enabled iff capy_brotli_decompress
 * is linked, zstd rejected fail-closed). */
enum capy_http_encoding {
  CAPY_HTTP_ENC_IDENTITY = 0,
  CAPY_HTTP_ENC_GZIP = 1,
  CAPY_HTTP_ENC_DEFLATE = 2,
  CAPY_HTTP_ENC_UNSUPPORTED = 3,
  CAPY_HTTP_ENC_BROTLI = 4
};
int capy_http_br_available(void);
const char *capy_http_accept_encoding(int accept_compressed);
int capy_http_inflate_ratio_ok(size_t in_len, size_t out_len, size_t max_out);
enum capy_http_encoding capy_http_classify_encoding(const char *val);
int capy_http_inflate_response(enum capy_http_encoding enc, uint8_t *body_buf,
                               size_t body_buf_cap,
                               struct capy_http_response *out);

#endif /* CAPY_NET_HTTP_TRANSPORT_H */

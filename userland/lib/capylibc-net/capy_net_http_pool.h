/*
 * userland/lib/capylibc-net/capy_net_http_pool.h
 *
 * P13b-1 (Etapa 16B): Bounded HTTP/1.1 persistent connection pool (Keep-Alive).
 * Pure freestanding C11; internal to libcapy-net (no public ABI change).
 */
#ifndef CAPY_NET_HTTP_POOL_H
#define CAPY_NET_HTTP_POOL_H

#include <stddef.h>
#include <stdint.h>

#include "capylibc-net/capy_net.h"

struct capy_http_client_conn {
  int fd;
  struct capy_tls_context *tls;
  uint8_t is_h2;
};

/* Return active idle slot count (host-test observability). */
size_t capy_http_pool_count(void);

/* Acquire an idle connection for (is_https, host, port) if valid and fresh.
 * Returns 1 if `*out` received a pooled connection, 0 otherwise. */
int capy_http_pool_take(int is_https, const char *host, uint16_t port,
                        uint64_t now_ms, struct capy_http_client_conn *out);

/* Return a clean, message-complete connection to the pool. Closes the oldest
 * slot when full, or closes `conn` directly if host cannot be stored. */
void capy_http_pool_put(int is_https, const char *host, uint16_t port,
                        uint64_t now_ms, struct capy_http_client_conn *conn);

/* Close a single client connection (TLS shutdown/free + fd close). */
void capy_http_conn_close(struct capy_http_client_conn *conn);

/* Close and drop every idle pooled connection. */
void capy_http_pool_close_all(void);

/* RFC 9112 §9.3 persistence check over the raw status line and header block
 * (before the stored-header cap). Returns 1 only when the server agrees to
 * keep the connection open AND the response has self-delimiting framing. */
int capy_http_response_keep_alive(const char *head_buf, size_t status_end,
                                  size_t header_end, int chunked, int cl_known);

#endif /* CAPY_NET_HTTP_POOL_H */

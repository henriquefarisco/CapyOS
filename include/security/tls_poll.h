#ifndef SECURITY_TLS_POLL_H
#define SECURITY_TLS_POLL_H

#include "security/tls.h"

/* Cooperative I/O. The caller polls TCP and owns the context until free.
 * Connect returns 1 when authenticated, 0 while pending, and -1 on failure.
 * Application I/O returns a byte count, TLS_WOULD_BLOCK, or -1. */
#define TLS_WOULD_BLOCK (-2)
struct tls_context *tls_connect_start(int socket_fd, const char *hostname,
                                      const struct tls_config *config);
int tls_connect_poll(struct tls_context *ctx);
int tls_send_poll(struct tls_context *ctx, const void *data, size_t len);
int tls_recv_poll(struct tls_context *ctx, void *data, size_t len);

#endif

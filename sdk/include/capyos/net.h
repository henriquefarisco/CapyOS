#ifndef CAPYOS_SDK_NET_H
#define CAPYOS_SDK_NET_H

#include <stddef.h>
#include <stdint.h>

#ifndef CAPYLIBC_CAPYLIBC_H
struct capy_sockaddr_in {
  uint16_t sin_family;
  uint16_t sin_port;
  uint32_t sin_addr;
  uint8_t sin_zero[8];
};

#define CAPY_AF_INET 2
#define CAPY_SOCK_STREAM 1
#define CAPY_SOCK_DGRAM 2
#endif

#ifdef __cplusplus
extern "C" {
#endif

int capy_socket(int domain, int type, int protocol);
int capy_bind(int fd, const struct capy_sockaddr_in *addr,
              unsigned int addrlen);
int capy_listen(int fd, int backlog);
int capy_accept(int fd, struct capy_sockaddr_in *addr, unsigned int *addrlen);
int capy_connect(int fd, const struct capy_sockaddr_in *addr,
                 unsigned int addrlen);
long capy_send(int fd, const void *buf, size_t len, int flags);
long capy_recv(int fd, void *buf, size_t len, int flags);
int capy_dns_resolve(const char *name, uint32_t *out_ip, int flags);

#ifdef __cplusplus
}
#endif

#endif /* CAPYOS_SDK_NET_H */

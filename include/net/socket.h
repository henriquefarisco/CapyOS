#ifndef NET_SOCKET_H
#define NET_SOCKET_H

#include <stdint.h>
#include <stddef.h>

#define AF_INET     2
#define SOCK_STREAM 1
#define SOCK_DGRAM  2
#define SOCK_RAW    3

#define IPPROTO_TCP 6
#define IPPROTO_UDP 17
#define IPPROTO_ICMP 1

#define SOL_SOCKET  1
#define SO_REUSEADDR 2
#define SO_KEEPALIVE 9
#define SO_RCVTIMEO 20
#define SO_SNDTIMEO 21
#define SO_RCVBUF   8
#define SO_SNDBUF   7
#define SO_ERROR    4

#define SOCKET_MAX 64
#define SOCKET_SYSTEM_RESERVE 8u
#define SOCKET_MAX_PER_OWNER 24u
#define SOCKET_MAX_PER_ORIGIN 8u
#define SOCKET_OWNER_OVERRIDE_MAX 16u
#define SOCKET_BUF_SIZE 512

#define MSG_DONTWAIT 0x40
#define MSG_PEEK     0x02
#define SOCKET_WOULD_BLOCK (-2)

struct sockaddr {
  uint16_t sa_family;
  uint8_t  sa_data[14];
};

struct sockaddr_in {
  uint16_t sin_family;
  uint16_t sin_port;
  uint32_t sin_addr;
  uint8_t  sin_zero[8];
};

enum socket_state {
  SOCK_STATE_UNUSED = 0,
  SOCK_STATE_CREATED,
  SOCK_STATE_BOUND,
  SOCK_STATE_LISTENING,
  SOCK_STATE_CONNECTING,
  SOCK_STATE_CONNECTED,
  SOCK_STATE_CLOSING,
  SOCK_STATE_CLOSED,
  SOCK_STATE_ERROR
};

struct socket {
  int fd;
  uint16_t domain;
  uint16_t type;
  uint16_t protocol;
  enum socket_state state;
  struct sockaddr_in local_addr;
  struct sockaddr_in remote_addr;
  uint8_t *recv_buf;
  uint32_t recv_head;
  uint32_t recv_tail;
  uint32_t recv_len;
  uint32_t recv_cap;
  uint8_t *send_buf;
  uint32_t send_head;
  uint32_t send_tail;
  uint32_t send_len;
  uint32_t send_cap;
  uint32_t timeout_ms;
  int error;
  int backlog;
  uint32_t owner_id;
  uint32_t origin_hash;
  void *protocol_data;
};

struct socket_stats {
  uint32_t active_sockets;
  uint64_t bytes_sent;
  uint64_t bytes_received;
  uint64_t connections;
  uint64_t errors;
};

void socket_system_init(void);
int socket_create(int domain, int type, int protocol);
int socket_create_owned(int domain, int type, int protocol, uint32_t owner_id);
int socket_create_owned_origin(int domain, int type, int protocol,
                               uint32_t owner_id, uint32_t origin_hash);
int socket_connect_set_origin(int fd, uint32_t origin_hash);
uint32_t socket_origin_hash(const char *scheme, const char *host, uint16_t port);
uint32_t socket_count_owned(uint32_t owner_id);
uint32_t socket_count_origin(uint32_t origin_hash);
void socket_set_owner_quota(uint32_t max_per_owner);
void socket_set_owner_quota_override(uint32_t owner_id, uint32_t max_sockets);
void socket_set_origin_quota(uint32_t max_per_origin);
void socket_set_dynamic_pressure(uint32_t free_ram_pct);
uint32_t socket_effective_owner_quota(uint32_t owner_id);
uint32_t socket_effective_origin_quota(void);
int socket_bind(int fd, const struct sockaddr_in *addr);
int socket_listen(int fd, int backlog);
int socket_accept(int fd, struct sockaddr_in *addr);
int socket_connect(int fd, const struct sockaddr_in *addr);
/* Start the connection without waiting for TCP. Once the caller has polled
 * the network, poll returns 1 for established, 0 for pending, -1 on error. */
int socket_connect_start(int fd, const struct sockaddr_in *addr);
int socket_connect_poll(int fd);
void socket_connect_retransmit(int fd);
int socket_send(int fd, const void *buf, size_t len, int flags);
int socket_recv(int fd, void *buf, size_t len, int flags);
int socket_sendto(int fd, const void *buf, size_t len, int flags,
                  const struct sockaddr_in *addr);
int socket_recvfrom(int fd, void *buf, size_t len, int flags,
                    struct sockaddr_in *addr);
int socket_ref(int fd);
int socket_close(int fd);
int socket_setsockopt(int fd, int level, int optname, const void *optval,
                      uint32_t optlen);
int socket_getsockopt(int fd, int level, int optname, void *optval,
                      uint32_t *optlen);
int socket_shutdown(int fd, int how);
void socket_stats_get(struct socket_stats *out);
int socket_poll_ready(int fd, int events, uint32_t timeout_ms);
uint32_t socket_poll_events(int fd);
int socket_tcp_is_idle_established(int fd);
void socket_receive_packet(uint8_t protocol, uint32_t src_ip, uint16_t src_port,
                           uint16_t dst_port, const uint8_t *data, size_t len);

#endif /* NET_SOCKET_H */

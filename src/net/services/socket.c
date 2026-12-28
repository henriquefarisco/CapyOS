#include "net/socket.h"
#include "net/stack.h"
#include "net/tcp.h"
#include "memory/kmem.h"
#include "security/csprng.h"
#include "../internal/stack_utils.h"
#include <stddef.h>

#define SOCKET_EPHEMERAL_PORT_MIN 49152u
#define SOCKET_EPHEMERAL_PORT_COUNT 16384u
#define SOCKET_MAX_TIMEOUT_MS 15000u

extern uint64_t x64_timebase_now_us(void) __attribute__((weak));
extern void task_yield(void) __attribute__((weak));

static uint32_t socket_clamp_timeout_ms(uint32_t timeout_ms) {
  if (timeout_ms == 0u || timeout_ms > SOCKET_MAX_TIMEOUT_MS) {
    return SOCKET_MAX_TIMEOUT_MS;
  }
  return timeout_ms;
}

static void socket_wait_step(uint64_t step_us) {
  if (task_yield) task_yield();
  net_stack_delay_us(step_us);
}

static struct socket socket_table[SOCKET_MAX];
static uint32_t g_sock_refs[SOCKET_MAX];
static struct socket_stats sock_stats;
struct socket_owner_override {
  uint8_t used;
  uint32_t owner_id;
  uint32_t quota;
};

static uint32_t g_owner_quota = SOCKET_MAX_PER_OWNER;
static uint32_t g_origin_quota = SOCKET_MAX_PER_ORIGIN;
static uint32_t g_free_ram_pct = 100u;
static struct socket_owner_override g_owner_overrides[SOCKET_OWNER_OVERRIDE_MAX];
static int socket_initialized = 1;
static uint16_t socket_next_ephemeral_port;

static void socket_memset(void *dst, int val, size_t len) {
  if (dst && len) __builtin_memset(dst, val, len);
}

static uint64_t socket_backoff_us(uint32_t empty_polls) {
  if (empty_polls < 8u) return 25ULL;
  if (empty_polls < 24u) return 100ULL;
  return 500ULL;
}

static int socket_local_port_in_use(uint16_t port) {
  for (int i = 0; i < SOCKET_MAX; ++i) {
    if (socket_table[i].state != SOCK_STATE_UNUSED &&
        socket_table[i].local_addr.sin_port == port) {
      return 1;
    }
  }
  return 0;
}

static void socket_seed_ephemeral_port(void) {
  uint8_t random_bytes[2];
  uint16_t random_value;

  csprng_fill(random_bytes, sizeof(random_bytes));
  random_value =
      (uint16_t)(((uint16_t)random_bytes[0] << 8) | random_bytes[1]);
  socket_next_ephemeral_port =
      (uint16_t)(SOCKET_EPHEMERAL_PORT_MIN +
                 (random_value % SOCKET_EPHEMERAL_PORT_COUNT));
}

static uint16_t socket_allocate_ephemeral_port(void) {
  if (socket_next_ephemeral_port < SOCKET_EPHEMERAL_PORT_MIN) {
    socket_seed_ephemeral_port();
  }
  for (uint32_t attempt = 0; attempt < SOCKET_EPHEMERAL_PORT_COUNT;
       ++attempt) {
    uint16_t candidate = socket_next_ephemeral_port++;
    if (socket_next_ephemeral_port < SOCKET_EPHEMERAL_PORT_MIN) {
      socket_next_ephemeral_port = SOCKET_EPHEMERAL_PORT_MIN;
    }
    if (!socket_local_port_in_use(candidate)) {
      return candidate;
    }
  }
  return 0u;
}

static int socket_wait_for_tcp_state(int conn_id, uint8_t target_state,
                                     uint32_t timeout_ms) {
  uint32_t eff_ms = socket_clamp_timeout_ms(timeout_ms);
  uint64_t start_us = x64_timebase_now_us ? x64_timebase_now_us() : 0ULL;
  uint64_t timeout_us = (uint64_t)eff_ms * 1000ULL;
  uint64_t elapsed_us = 0ULL;
  uint32_t next_retransmit_at = TCP_RTO_INIT_MS;
  uint32_t retransmit_count = 0;
  uint32_t empty_polls = 0;
  for (;;) {
    int state = tcp_connection_state(conn_id);
    if (state == target_state) return 0;
    if (state == TCP_STATE_CLOSED || state == TCP_STATE_CLOSE_WAIT ||
        state == TCP_STATE_CLOSING || state == TCP_STATE_LAST_ACK ||
        state == TCP_STATE_TIME_WAIT) {
      return -1;
    }
    (void)net_stack_poll();
    state = tcp_connection_state(conn_id);
    if (state == target_state) return 0;
    if (state == TCP_STATE_CLOSED || state == TCP_STATE_CLOSE_WAIT ||
        state == TCP_STATE_CLOSING || state == TCP_STATE_LAST_ACK ||
        state == TCP_STATE_TIME_WAIT) {
      return -1;
    }
    uint64_t now_us = x64_timebase_now_us ? x64_timebase_now_us() : 0ULL;
    if (x64_timebase_now_us && now_us > start_us) {
      elapsed_us = now_us - start_us;
    }
    uint32_t elapsed_ms = (uint32_t)(elapsed_us / 1000ULL);
    if (state == TCP_STATE_SYN_SENT && elapsed_ms >= next_retransmit_at &&
        retransmit_count < TCP_MAX_RETRIES) {
      tcp_retransmit_syn(conn_id);
      retransmit_count++;
      next_retransmit_at = elapsed_ms + (TCP_RTO_INIT_MS << retransmit_count);
    }
    if (elapsed_us >= timeout_us) break;
    uint64_t step_us = socket_backoff_us(empty_polls++);
    socket_wait_step(step_us);
    if (!x64_timebase_now_us || now_us <= start_us) elapsed_us += step_us;
  }
  return -1;
}

void socket_system_init(void) {
  socket_memset(socket_table, 0, sizeof(socket_table));
  socket_memset(g_sock_refs, 0, sizeof(g_sock_refs));
  socket_memset(&sock_stats, 0, sizeof(sock_stats));
  socket_memset(g_owner_overrides, 0, sizeof(g_owner_overrides));
  g_owner_quota = SOCKET_MAX_PER_OWNER;
  g_origin_quota = SOCKET_MAX_PER_ORIGIN;
  g_free_ram_pct = 100u;
  socket_next_ephemeral_port = 0u;
  socket_initialized = 1;
}

static struct socket *socket_get(int fd) {
  if (fd < 0 || fd >= SOCKET_MAX) return NULL;
  if (socket_table[fd].state == SOCK_STATE_UNUSED) return NULL;
  return &socket_table[fd];
}

uint32_t socket_count_owned(uint32_t owner_id) {
  uint32_t n = 0u;
  for (int i = 0; i < SOCKET_MAX; ++i) {
    if (socket_table[i].state != SOCK_STATE_UNUSED &&
        socket_table[i].owner_id == owner_id) {
      n++;
    }
  }
  return n;
}

uint32_t socket_count_origin(uint32_t origin_hash) {
  uint32_t n = 0u;
  if (origin_hash == 0u) return 0u;
  for (int i = 0; i < SOCKET_MAX; ++i) {
    if (socket_table[i].state != SOCK_STATE_UNUSED &&
        socket_table[i].origin_hash == origin_hash) {
      n++;
    }
  }
  return n;
}

uint32_t socket_origin_hash(const char *scheme, const char *host, uint16_t port) {
  uint32_t h = 2166136261u;
  const char *p;
  if (!host || !host[0]) return 0u;
  for (p = (scheme ? scheme : ""); *p; ++p) {
    unsigned char c = (unsigned char)*p;
    if (c >= 'A' && c <= 'Z') c = (unsigned char)(c + 32u);
    h ^= c;
    h *= 16777619u;
  }
  h ^= (uint32_t)':'; h *= 16777619u;
  for (p = host; *p; ++p) {
    unsigned char c = (unsigned char)*p;
    if (c >= 'A' && c <= 'Z') c = (unsigned char)(c + 32u);
    h ^= c;
    h *= 16777619u;
  }
  h ^= (uint32_t)':'; h *= 16777619u;
  h ^= (uint32_t)(port & 0xFFu); h *= 16777619u;
  h ^= (uint32_t)((port >> 8) & 0xFFu); h *= 16777619u;
  return h == 0u ? 1u : h;
}

void socket_set_owner_quota(uint32_t max_per_owner) {
  if (max_per_owner == 0u || max_per_owner > (uint32_t)(SOCKET_MAX - SOCKET_SYSTEM_RESERVE)) {
    g_owner_quota = SOCKET_MAX_PER_OWNER;
    return;
  }
  g_owner_quota = max_per_owner;
}

void socket_set_owner_quota_override(uint32_t owner_id, uint32_t max_sockets) {
  size_t i;
  int free_idx = -1;
  uint32_t cap = (uint32_t)(SOCKET_MAX - SOCKET_SYSTEM_RESERVE);
  if (owner_id == 0u) return;
  for (i = 0u; i < SOCKET_OWNER_OVERRIDE_MAX; ++i) {
    if (g_owner_overrides[i].used && g_owner_overrides[i].owner_id == owner_id) {
      if (max_sockets == 0u) {
        g_owner_overrides[i].used = 0u;
        g_owner_overrides[i].owner_id = 0u;
        g_owner_overrides[i].quota = 0u;
      } else {
        g_owner_overrides[i].quota = max_sockets > cap ? cap : max_sockets;
      }
      return;
    }
    if (!g_owner_overrides[i].used && free_idx < 0) free_idx = (int)i;
  }
  if (max_sockets > 0u && free_idx >= 0) {
    g_owner_overrides[free_idx].used = 1u;
    g_owner_overrides[free_idx].owner_id = owner_id;
    g_owner_overrides[free_idx].quota = max_sockets > cap ? cap : max_sockets;
  }
}

void socket_set_origin_quota(uint32_t max_per_origin) {
  uint32_t cap = (uint32_t)(SOCKET_MAX - SOCKET_SYSTEM_RESERVE);
  if (max_per_origin == 0u || max_per_origin > cap) {
    g_origin_quota = SOCKET_MAX_PER_ORIGIN;
    return;
  }
  g_origin_quota = max_per_origin;
}

void socket_set_dynamic_pressure(uint32_t free_ram_pct) {
  g_free_ram_pct = free_ram_pct > 100u ? 100u : free_ram_pct;
}

static uint32_t socket_apply_pressure(uint32_t base_quota) {
  if (g_free_ram_pct < 10u) {
    uint32_t q = base_quota / 4u;
    return q < 2u ? 2u : q;
  }
  if (g_free_ram_pct < 25u) {
    uint32_t q = base_quota / 2u;
    return q < 2u ? 2u : q;
  }
  return base_quota;
}

uint32_t socket_effective_owner_quota(uint32_t owner_id) {
  uint32_t base = g_owner_quota;
  if (owner_id == 0u) return SOCKET_MAX;
  for (size_t i = 0u; i < SOCKET_OWNER_OVERRIDE_MAX; ++i) {
    if (g_owner_overrides[i].used && g_owner_overrides[i].owner_id == owner_id) {
      base = g_owner_overrides[i].quota;
      break;
    }
  }
  return socket_apply_pressure(base);
}

uint32_t socket_effective_origin_quota(void) {
  return socket_apply_pressure(g_origin_quota);
}

int socket_connect_set_origin(int fd, uint32_t origin_hash) {
  struct socket *s = socket_get(fd);
  if (!s) return -1;
  if (origin_hash != 0u && s->origin_hash != origin_hash && s->owner_id != 0u) {
    if (socket_count_origin(origin_hash) >= socket_effective_origin_quota())
      return -1;
  }
  s->origin_hash = origin_hash;
  return 0;
}

int socket_create_owned_origin(int domain, int type, int protocol,
                               uint32_t owner_id, uint32_t origin_hash) {
  if (!socket_initialized) return -1;
  if (owner_id != 0u) {
    uint32_t active = 0u, owned = 0u, orig = 0u;
    uint32_t eff_owner = socket_effective_owner_quota(owner_id);
    uint32_t eff_origin = socket_effective_origin_quota();
    for (int i = 0; i < SOCKET_MAX; ++i) {
      if (socket_table[i].state != SOCK_STATE_UNUSED) {
        active++;
        if (socket_table[i].owner_id == owner_id) owned++;
        if (origin_hash != 0u && socket_table[i].origin_hash == origin_hash)
          orig++;
      }
    }
    if (active >= (uint32_t)SOCKET_MAX - SOCKET_SYSTEM_RESERVE) return -1;
    if (owned >= eff_owner) return -1;
    if (origin_hash != 0u && orig >= eff_origin) return -1;
  }
  for (int i = 0; i < SOCKET_MAX; i++) {
    if (socket_table[i].state == SOCK_STATE_UNUSED) {
      struct socket *s = &socket_table[i];
      socket_memset(s, 0, sizeof(*s));
      s->fd = i;
      s->domain = (uint16_t)domain;
      s->type = (uint16_t)type;
      s->protocol = (uint16_t)(protocol ? protocol :
        (type == SOCK_STREAM ? IPPROTO_TCP : IPPROTO_UDP));
      s->state = SOCK_STATE_CREATED;
      s->timeout_ms = 5000;
      s->owner_id = owner_id;
      s->origin_hash = origin_hash;
      s->recv_buf = (uint8_t *)kmalloc(SOCKET_BUF_SIZE);
      s->send_buf = (uint8_t *)kmalloc(SOCKET_BUF_SIZE);
      s->recv_cap = s->recv_buf ? SOCKET_BUF_SIZE : 0;
      s->send_cap = s->send_buf ? SOCKET_BUF_SIZE : 0;
      g_sock_refs[i] = 1u;
      sock_stats.active_sockets++;
      return i;
    }
  }
  return -1;
}

int socket_create_owned(int domain, int type, int protocol, uint32_t owner_id) {
  return socket_create_owned_origin(domain, type, protocol, owner_id, 0u);
}

int socket_create(int domain, int type, int protocol) {
  return socket_create_owned(domain, type, protocol, 0u);
}

int socket_bind(int fd, const struct sockaddr_in *addr) {
  struct socket *s = socket_get(fd);
  if (!s || !addr) return -1;
  if (s->state != SOCK_STATE_CREATED) return -1;
  s->local_addr = *addr;
  s->state = SOCK_STATE_BOUND;
  return 0;
}

static int socket_tcp_id(const struct socket *s) {
  return (int)(uintptr_t)s->protocol_data - 1;
}

int socket_listen(int fd, int backlog) {
  struct socket *s = socket_get(fd);
  uint16_t lp_h;
  int conn;
  if (!s || s->state != SOCK_STATE_BOUND || s->type != SOCK_STREAM) return -1;
  lp_h = (uint16_t)((s->local_addr.sin_port >> 8) |
                    ((s->local_addr.sin_port & 0xFFu) << 8));
  conn = tcp_listen(s->local_addr.sin_addr, lp_h, fd);
  if (conn < 0) return -1;
  s->protocol_data = (void *)(uintptr_t)(conn + 1);
  s->backlog = backlog > 0 ? backlog : 1;
  s->state = SOCK_STATE_LISTENING;
  return 0;
}

int socket_accept(int fd, struct sockaddr_in *addr) {
  struct socket *s = socket_get(fd);
  uint32_t rip = 0u;
  uint16_t rport = 0u;
  int child_conn, child_fd;
  struct socket *cs;
  if (!s || s->state != SOCK_STATE_LISTENING || s->type != SOCK_STREAM ||
      !s->protocol_data)
    return -1;
  child_conn = tcp_accept(socket_tcp_id(s), &rip, &rport);
  if (child_conn < 0) return SOCKET_WOULD_BLOCK;
  child_fd = socket_create_owned(s->domain, s->type, s->protocol, s->owner_id);
  if (child_fd < 0) {
    (void)tcp_close(child_conn);
    return -1;
  }
  cs = socket_get(child_fd);
  cs->state = SOCK_STATE_CONNECTED;
  cs->local_addr = s->local_addr;
  cs->remote_addr.sin_family = AF_INET;
  cs->remote_addr.sin_addr =
      ((rip >> 24) & 0xFFu) | ((rip >> 8) & 0xFF00u) |
      ((rip << 8) & 0xFF0000u) | ((rip << 24) & 0xFF000000u);
  cs->remote_addr.sin_port =
      (uint16_t)((rport >> 8) | ((rport & 0xFFu) << 8));
  cs->protocol_data = (void *)(uintptr_t)(child_conn + 1);
  sock_stats.connections++;
  if (addr) *addr = cs->remote_addr;
  return child_fd;
}

int socket_connect_start(int fd, const struct sockaddr_in *addr) {
  struct socket *s = socket_get(fd);
  if (!s || !addr) return -1;
  s->remote_addr = *addr;
  s->state = SOCK_STATE_CONNECTING;

  if (s->type == SOCK_DGRAM) {
    s->state = SOCK_STATE_CONNECTED;
    sock_stats.connections++;
    return 0;
  }

  if (s->type == SOCK_STREAM) {
    struct net_ipv4_config ipv4;
    struct net_stack_status st;
    net_stack_status(&st);
    ipv4 = st.ipv4;

    if (s->local_addr.sin_port == 0) {
      s->local_addr.sin_port = socket_allocate_ephemeral_port();
      if (s->local_addr.sin_port == 0u) {
        s->state = SOCK_STATE_ERROR;
        s->error = -1;
        return -1;
      }
      s->local_addr.sin_addr = ipv4.addr;
    }

    uint16_t rp = addr->sin_port;
    uint16_t rp_h = (uint16_t)((rp >> 8) | ((rp & 0xFF) << 8));
    uint32_t ra = addr->sin_addr;
    uint32_t ra_h = ((ra >> 24) & 0xFFu) | ((ra >> 8) & 0xFF00u) |
                    ((ra << 8) & 0xFF0000u) | ((ra << 24) & 0xFF000000u);
    int conn = tcp_open(s->local_addr.sin_addr, s->local_addr.sin_port,
                        ra_h, rp_h, fd);
    if (conn < 0) {
      s->state = SOCK_STATE_ERROR;
      s->error = conn;
      return -1;
    }
    /* The TCP table can return slot zero. NULL means no TCP ownership. */
    s->protocol_data = (void *)(uintptr_t)(conn + 1);
    return 0;
  }
  return -1;
}

int socket_connect_poll(int fd) {
  struct socket *s = socket_get(fd);
  if (!s) return -1;
  if (s->state == SOCK_STATE_CONNECTED) return 1;
  if (s->state != SOCK_STATE_CONNECTING || !s->protocol_data) return -1;
  int state = tcp_connection_state(socket_tcp_id(s));
  if (state == TCP_STATE_SYN_SENT) return 0;
  if (state != TCP_STATE_ESTABLISHED) return -1;
  s->state = SOCK_STATE_CONNECTED;
  sock_stats.connections++;
  return 1;
}

void socket_connect_retransmit(int fd) {
  struct socket *s = socket_get(fd);
  if (s && s->state == SOCK_STATE_CONNECTING && s->protocol_data) {
    (void)tcp_retransmit_syn(socket_tcp_id(s));
  }
}

int socket_connect(int fd, const struct sockaddr_in *addr) {
  if (socket_connect_start(fd, addr) != 0) return -1;
  struct socket *s = socket_get(fd);
  if (s->type == SOCK_DGRAM) return 0;
  int conn = socket_tcp_id(s);
  if (socket_wait_for_tcp_state(conn, TCP_STATE_ESTABLISHED, s->timeout_ms) == 0 &&
      socket_connect_poll(fd) == 1) return 0;
  tcp_close(conn);
  s->protocol_data = NULL;
  s->state = SOCK_STATE_ERROR;
  s->error = -1;
  return -1;
}

int socket_send(int fd, const void *buf, size_t len, int flags) {
  struct socket *s = socket_get(fd);
  if (!s || s->state != SOCK_STATE_CONNECTED) return -1;
  if (s->type == SOCK_STREAM) {
    int conn = socket_tcp_id(s);
    if ((flags & MSG_DONTWAIT) == 0 && socket_wait_for_tcp_state(conn, TCP_STATE_ESTABLISHED,
                                  s->timeout_ms) != 0) {
      s->error = -1;
      return -1;
    }
    int r = tcp_send(conn, buf, len);
    if (r >= 0) sock_stats.bytes_sent += (uint64_t)r;
    return r;
  }

  if (s->type == SOCK_DGRAM) {
    const uint8_t *data = (const uint8_t *)buf;
    uint16_t src_port = s->local_addr.sin_port;
    uint16_t dst_port = s->remote_addr.sin_port;

    uint8_t udp_pkt[8 + SOCKET_BUF_SIZE];
    if (len > SOCKET_BUF_SIZE) len = SOCKET_BUF_SIZE;
    uint16_t total = (uint16_t)(8 + len);
    udp_pkt[0] = (uint8_t)(src_port >> 8);
    udp_pkt[1] = (uint8_t)src_port;
    udp_pkt[2] = (uint8_t)(dst_port >> 8);
    udp_pkt[3] = (uint8_t)dst_port;
    udp_pkt[4] = (uint8_t)(total >> 8);
    udp_pkt[5] = (uint8_t)total;
    udp_pkt[6] = 0; udp_pkt[7] = 0;
    if (len > 0u) __builtin_memcpy(udp_pkt + 8, data, len);

    int r = net_stack_send_ipv4(NET_L4_PROTO_UDP, s->remote_addr.sin_addr,
                                 udp_pkt, total);
    if (r == 0) { sock_stats.bytes_sent += len; return (int)len; }
    return -1;
  }
  return -1;
}

int socket_recv(int fd, void *buf, size_t len, int flags) {
  struct socket *s = socket_get(fd);
  if (!s || s->state != SOCK_STATE_CONNECTED) return -1;
  if (s->type == SOCK_STREAM) {
    int conn = socket_tcp_id(s);
    if (flags & MSG_DONTWAIT) {
      if (tcp_available(conn) == 0u) {
        int state = tcp_connection_state(conn);
        if (state == TCP_STATE_CLOSE_WAIT) return 0;
        return state == TCP_STATE_ESTABLISHED ? SOCKET_WOULD_BLOCK : -1;
      }
      int r = tcp_recv(conn, buf, len);
      if (r > 0) sock_stats.bytes_received += (uint64_t)r;
      return r;
    }
    uint32_t eff_ms = socket_clamp_timeout_ms(s->timeout_ms);
    uint64_t start_us = x64_timebase_now_us ? x64_timebase_now_us() : 0ULL;
    uint64_t timeout_us = (uint64_t)eff_ms * 1000ULL;
    uint64_t elapsed_us = 0ULL;
    uint64_t next_reack_us = 250000ULL;
    uint32_t empty_polls = 0u;
    for (;;) {
      int polled = 0;
      if (tcp_available(conn) == 0u) {
        (void)net_stack_poll();
        polled = 1;
      }
      if (tcp_available(conn) > 0u) {
        int r = tcp_recv(conn, buf, len);
        if (r >= 0) {
          if (r > 0) sock_stats.bytes_received += (uint64_t)r;
          return r;
        }
      }
      int state = tcp_connection_state(conn);
      if (state == TCP_STATE_CLOSED || state == TCP_STATE_CLOSE_WAIT ||
          state == TCP_STATE_TIME_WAIT) {
        return 0;
      }
      if (!polled) {
        (void)net_stack_poll();
        if (tcp_available(conn) > 0u) continue;
      }
      if (empty_polls == 0u) tcp_flush_acks();
      uint64_t now_us = x64_timebase_now_us ? x64_timebase_now_us() : 0ULL;
      if (x64_timebase_now_us && now_us > start_us) {
        elapsed_us = now_us - start_us;
      }
      if (state == TCP_STATE_ESTABLISHED && elapsed_us >= next_reack_us) {
        (void)tcp_send_window_ack(conn);
        next_reack_us = elapsed_us + 250000ULL;
      }
      if (elapsed_us >= timeout_us) break;
      uint64_t step_us = socket_backoff_us(empty_polls++);
      socket_wait_step(step_us);
      if (!x64_timebase_now_us || now_us <= start_us) elapsed_us += step_us;
    }
    s->error = -1;
    return -1;
  }

  if (s->type == SOCK_DGRAM) {
    if (s->recv_len == 0 || !s->recv_buf) return 0;
    uint32_t avail = s->recv_len;
    if (avail > len) avail = (uint32_t)len;
    uint8_t *dst = (uint8_t *)buf;
    for (uint32_t i = 0; i < avail; i++) {
      dst[i] = s->recv_buf[(s->recv_tail + i) % s->recv_cap];
    }
    s->recv_tail = (s->recv_tail + avail) % s->recv_cap;
    s->recv_len -= avail;
    sock_stats.bytes_received += avail;
    return (int)avail;
  }
  return -1;
}

int socket_sendto(int fd, const void *buf, size_t len, int flags,
                  const struct sockaddr_in *addr) {
  struct socket *s = socket_get(fd);
  if (!s || !addr) return -1;
  struct sockaddr_in saved = s->remote_addr;
  s->remote_addr = *addr;
  if (s->state == SOCK_STATE_CREATED || s->state == SOCK_STATE_BOUND)
    s->state = SOCK_STATE_CONNECTED;
  int r = socket_send(fd, buf, len, flags);
  s->remote_addr = saved;
  return r;
}

int socket_recvfrom(int fd, void *buf, size_t len, int flags,
                    struct sockaddr_in *addr) {
  int r = socket_recv(fd, buf, len, flags);
  if (r > 0 && addr) {
    struct socket *s = socket_get(fd);
    if (s) *addr = s->remote_addr;
  }
  return r;
}

int socket_ref(int fd) {
  struct socket *s = socket_get(fd);
  if (!s || g_sock_refs[fd] == 0u || g_sock_refs[fd] == 0xFFFFFFFFu) return -1;
  g_sock_refs[fd]++;
  return 0;
}

int socket_close(int fd) {
  struct socket *s = socket_get(fd);
  if (!s) return -1;
  if (g_sock_refs[fd] > 1u) {
    g_sock_refs[fd]--;
    return 0;
  }
  g_sock_refs[fd] = 0u;

  if (s->type == SOCK_STREAM && s->protocol_data) {
    tcp_close(socket_tcp_id(s));
  }

  if (s->recv_buf) { kfree(s->recv_buf); s->recv_buf = NULL; }
  if (s->send_buf) { kfree(s->send_buf); s->send_buf = NULL; }
  s->recv_cap = 0;
  s->send_cap = 0;
  s->state = SOCK_STATE_UNUSED;
  if (sock_stats.active_sockets > 0) sock_stats.active_sockets--;
  return 0;
}

int socket_setsockopt(int fd, int level, int optname, const void *optval,
                      uint32_t optlen) {
  struct socket *s = socket_get(fd);
  if (!s || !optval) return -1;
  (void)level;
  if ((optname == SO_RCVTIMEO || optname == SO_SNDTIMEO) &&
      optlen >= sizeof(uint32_t)) {
    uint32_t req_ms = *(const uint32_t *)optval;
    s->timeout_ms = req_ms > SOCKET_MAX_TIMEOUT_MS ? SOCKET_MAX_TIMEOUT_MS : req_ms;
    return 0;
  }
  return -1;
}

int socket_getsockopt(int fd, int level, int optname, void *optval,
                      uint32_t *optlen) {
  struct socket *s = socket_get(fd);
  if (!s || !optval || !optlen) return -1;
  (void)level;
  if (optname == SO_ERROR && *optlen >= sizeof(int)) {
    *(int *)optval = s->error;
    *optlen = sizeof(int);
    return 0;
  }
  return -1;
}

int socket_shutdown(int fd, int how) {
  struct socket *s = socket_get(fd);
  if (!s) return -1;
  (void)how;
  s->state = SOCK_STATE_CLOSING;
  return 0;
}

void socket_stats_get(struct socket_stats *out) {
  if (out) *out = sock_stats;
}

uint32_t socket_poll_events(int fd) {
  struct socket *s = socket_get(fd);
  uint32_t ev = 0u;
  if (!s) return 0x20u; /* CAPY_POLLNVAL */
  if (s->state == SOCK_STATE_ERROR) return 0x08u; /* CAPY_POLLERR */
  if (s->state == SOCK_STATE_CLOSED) return 0x10u; /* CAPY_POLLHUP */
  if (s->type == SOCK_STREAM && s->protocol_data) {
    int conn = socket_tcp_id(s);
    int st = tcp_connection_state(conn);
    if (s->state == SOCK_STATE_LISTENING) {
      return tcp_accept_ready(conn) ? 0x01u : 0u;
    }
    if (s->state == SOCK_STATE_CONNECTING) {
      if (st == TCP_STATE_ESTABLISHED) ev |= 0x04u; /* POLLOUT */
      else if (st == TCP_STATE_CLOSED || st == TCP_STATE_TIME_WAIT) ev |= 0x08u | 0x10u;
      return ev;
    }
    if (tcp_available(conn) > 0u) ev |= 0x01u; /* POLLIN */
    if (st == TCP_STATE_ESTABLISHED) ev |= 0x04u; /* POLLOUT */
    if (st == TCP_STATE_CLOSE_WAIT) ev |= 0x01u | 0x10u;
    if (st == TCP_STATE_CLOSED || st == TCP_STATE_TIME_WAIT) ev |= 0x10u;
    return ev;
  }
  if (s->recv_len > 0u) ev |= 0x01u;
  if (s->state == SOCK_STATE_CONNECTED || s->state == SOCK_STATE_BOUND ||
      s->state == SOCK_STATE_CREATED) {
    ev |= 0x04u;
  }
  return ev;
}

int socket_poll_ready(int fd, int events, uint32_t timeout_ms) {
  struct socket *s = socket_get(fd);
  if (!s) return -1;
  (void)events;
  uint32_t eff_ms = timeout_ms > SOCKET_MAX_TIMEOUT_MS ? SOCKET_MAX_TIMEOUT_MS : timeout_ms;
  uint64_t start_us = x64_timebase_now_us ? x64_timebase_now_us() : 0ULL;
  uint64_t timeout_us = (uint64_t)eff_ms * 1000ULL;
  uint64_t elapsed_us = 0ULL;
  uint32_t empty_polls = 0u;
  for (;;) {
    (void)net_stack_poll();
    if (s->type == SOCK_STREAM && s->protocol_data) {
      int conn = socket_tcp_id(s);
      int state = tcp_connection_state(conn);
      if (tcp_available(conn) > 0 || state == TCP_STATE_CLOSED ||
          state == TCP_STATE_CLOSE_WAIT || state == TCP_STATE_TIME_WAIT) {
        return 1;
      }
    } else if (s->recv_len > 0) {
      return 1;
    }
    uint64_t now_us = x64_timebase_now_us ? x64_timebase_now_us() : 0ULL;
    if (x64_timebase_now_us && now_us > start_us) {
      elapsed_us = now_us - start_us;
    }
    if (elapsed_us >= timeout_us) break;
    uint64_t step_us = socket_backoff_us(empty_polls++);
    socket_wait_step(step_us);
    if (!x64_timebase_now_us || now_us <= start_us) elapsed_us += step_us;
  }
  return 0;
}

int socket_tcp_is_idle_established(int fd) {
  struct socket *s = socket_get(fd);
  if (!s || s->type != SOCK_STREAM || s->state != SOCK_STATE_CONNECTED ||
      !s->protocol_data) {
    return 0;
  }
  (void)net_stack_poll();
  return tcp_is_healthy_idle(socket_tcp_id(s));
}

void socket_receive_packet(uint8_t protocol, uint32_t src_ip,
                           uint16_t src_port, uint16_t dst_port,
                           const uint8_t *data, size_t len) {
  for (int i = 0; i < SOCKET_MAX; i++) {
    struct socket *s = &socket_table[i];
    if (s->state == SOCK_STATE_UNUSED) continue;
    if (s->local_addr.sin_port != dst_port) continue;
    if (s->protocol == protocol || s->protocol == 0) {
      s->remote_addr.sin_addr = src_ip;
      s->remote_addr.sin_port = src_port;
      if (!s->recv_buf || s->recv_cap == 0) return;
      for (size_t j = 0; j < len && s->recv_len < s->recv_cap; j++) {
        s->recv_buf[s->recv_head] = data[j];
        s->recv_head = (s->recv_head + 1) % s->recv_cap;
        s->recv_len++;
      }
      return;
    }
  }
}

/*
 * tests/net/test_socket_quotas.c — P12b-2a host ASan/UBSan test for per-owner
 * socket quotas and global system reserve in src/net/services/socket.c.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "net/socket.h"
#include "net/stack.h"
#include "net/tcp.h"

/* Minimal freestanding stubs needed by socket.c */
void *kalloc(size_t sz) { return calloc(1u, sz ? sz : 1u); }
void kfree(void *p) { free(p); }
int csprng_get_bytes(uint8_t *buf, size_t len) { memset(buf, 0x3C, len); return 0; }
uint64_t x64_timebase_now_us(void) { return 1000u; }
int net_stack_status(struct net_stack_status *out) { memset(out, 0, sizeof(*out)); return 0; }
int net_stack_poll(void) { return 0; }
void net_stack_delay_us(uint64_t us) { (void)us; }
int net_stack_send_ipv4(uint8_t proto, uint32_t ip, const uint8_t *d, size_t l) {
  (void)proto; (void)ip; (void)d; (void)l; return -1;
}
int tcp_listen(uint32_t ip, uint16_t port, int fd) { (void)ip; (void)port; (void)fd; return 1; }
int tcp_accept_ready(int id) { (void)id; return 0; }
int tcp_accept(int id, uint32_t *ip, uint16_t *p) { (void)id; (void)ip; (void)p; return -1; }
int tcp_open(uint32_t lip, uint16_t lp, uint32_t rip, uint16_t rp, int fd) {
  (void)lip; (void)lp; (void)rip; (void)rp; (void)fd; return -1;
}
size_t tcp_available(int id) { (void)id; return 0u; }
int tcp_connection_state(int id) { (void)id; return TCP_STATE_CLOSED; }
int tcp_send(int id, const void *d, size_t l) { (void)id; (void)d; (void)l; return -1; }
int tcp_recv(int id, void *d, size_t l) { (void)id; (void)d; (void)l; return 0; }
int tcp_close(int id) { (void)id; return 0; }
int tcp_is_healthy_idle(int id) { (void)id; return 0; }
void tcp_flush_acks(void) {}
int tcp_send_window_ack(int id) { (void)id; return 0; }
int tcp_retransmit_syn(int id) { (void)id; return 0; }
int net_stack_send_udp(uint32_t ip, uint16_t sp, uint16_t dp, const uint8_t *d, size_t l) {
  (void)ip; (void)sp; (void)dp; (void)d; (void)l; return -1;
}
int net_stack_resolve_arp(uint32_t ip, uint8_t mac[6]) { (void)ip; (void)mac; return -1; }

int main(void) {
  int f = 0;
  int owner1[SOCKET_MAX_PER_OWNER];
  int owner2[SOCKET_MAX_PER_OWNER];
  int owner3[8];
  int sys_fds[SOCKET_SYSTEM_RESERVE];

  socket_system_init();

  /* 1. Owner 1 fills its quota exactly and gets blocked on slot 25. */
  for (uint32_t i = 0u; i < SOCKET_MAX_PER_OWNER; ++i) {
    owner1[i] = socket_create_owned(AF_INET, SOCK_STREAM, IPPROTO_TCP, 1001u);
    if (owner1[i] < 0) f++;
  }
  if (socket_create_owned(AF_INET, SOCK_STREAM, IPPROTO_TCP, 1001u) >= 0) f++;
  if (socket_count_owned(1001u) != SOCKET_MAX_PER_OWNER) f++;

  /* 2. Owner 2 is isolated and still gets its own full quota. */
  for (uint32_t i = 0u; i < SOCKET_MAX_PER_OWNER; ++i) {
    owner2[i] = socket_create_owned(AF_INET, SOCK_STREAM, IPPROTO_TCP, 1002u);
    if (owner2[i] < 0) f++;
  }

  /* 3. Owner 3 gets remaining non-reserved slots (64 - 8 - 48 = 8), then blocked. */
  for (int i = 0; i < 8; ++i) {
    owner3[i] = socket_create_owned(AF_INET, SOCK_STREAM, IPPROTO_TCP, 1003u);
    if (owner3[i] < 0) f++;
  }
  if (socket_create_owned(AF_INET, SOCK_STREAM, IPPROTO_TCP, 1003u) >= 0) f++;

  /* 4. Kernel/system (owner 0) still gets all SOCKET_SYSTEM_RESERVE slots! */
  for (uint32_t i = 0u; i < SOCKET_SYSTEM_RESERVE; ++i) {
    sys_fds[i] = socket_create_owned(AF_INET, SOCK_STREAM, IPPROTO_TCP, 0u);
    if (sys_fds[i] < 0) f++;
  }
  if (socket_create_owned(AF_INET, SOCK_STREAM, IPPROTO_TCP, 0u) >= 0) f++;

  /* 5. Clean teardown releases every buffer and resets counts. */
  for (uint32_t i = 0u; i < SOCKET_MAX_PER_OWNER; ++i) {
    if (socket_close(owner1[i]) != 0) f++;
    if (socket_close(owner2[i]) != 0) f++;
  }
  for (int i = 0; i < 8; ++i) if (socket_close(owner3[i]) != 0) f++;
  for (uint32_t i = 0u; i < SOCKET_SYSTEM_RESERVE; ++i) if (socket_close(sys_fds[i]) != 0) f++;
  if (socket_count_owned(1001u) != 0u || socket_count_owned(0u) != 0u) f++;

  printf("[test_socket_quotas] failures=%d\n", f);
  return f ? 1 : 0;
}

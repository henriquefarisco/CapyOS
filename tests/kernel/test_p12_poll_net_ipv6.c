/* T12 (P12, Etapa 16B) — Simultaneous poll over pipe+timer+socket, FD reuse
 * generation mismatch (POLLNVAL), cancel token, 64 sockets + 32 concurrent TCP
 * checks, IPv6 literal/URL parsing, DNS AAAA parser, and dual-stack fallback. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kernel/container.h"
#include "kernel/pipe.h"
#include "kernel/process.h"
#include "kernel/scheduler.h"
#include "kernel/syscall_native_abi.h"
#include "kernel/syscall_net.h"
#include "kernel/syscall_poll.h"
#include "kernel/task.h"
#include "memory/pmm.h"
#include "memory/vmm.h"
#include "net/ipv6_addr.h"
#include "net/socket.h"
#include "net/tcp.h"

extern void stub_vmm_set_active_address_space(const struct vmm_address_space *as);
extern void process_set_current(struct process *p);

void arch_sched_apply_kernel_stack(struct task *next) { (void)next; }
void x64_task_save_fpu(struct task *t) { (void)t; }
void x64_task_restore_fpu(struct task *t) { (void)t; }
int scheduler_fairness_smoke_try_latch_global(int src, int dst) {
  (void)src; (void)dst; return 0;
}
void scheduler_fairness_smoke_emit_marker(void) {}
void context_switch(struct task_context *old_ctx, struct task_context *new_ctx) {
  (void)old_ctx; (void)new_ctx;
}
int elf_validate(const uint8_t *data, size_t size) {
  (void)data; (void)size; return -1;
}
int elf_load_into_process(struct process *proc, const uint8_t *data, size_t size) {
  (void)proc; (void)data; (void)size; return -1;
}

static uint64_t g_fake_us = 0u;
static uint32_t g_sleeps = 0u;
static uint32_t g_mock_sock_ev = 0u;

static uint64_t mock_now_us(void) { return g_fake_us; }
static void mock_sleep_us(uint64_t us) { g_fake_us += us; g_sleeps++; }
static uint32_t mock_sock_events(int kfd) {
  return (kfd == 7) ? g_mock_sock_ev : 0u;
}

int main(void) {
  int f = 0;
  struct pmm_region reg = { .base = 0x00400000ULL, .length = 64ULL * 1024ULL * 1024ULL, .type = 1u };
  struct process *p;
  int pfds[2] = { -1, -1 };
  int u_r, u_w, u_s;
  uint32_t gen_r, gen_s;
  struct capy_pollfd pfd[3];
  volatile uint32_t cancel = 0u;
  char msg[] = "ping";

  stub_vmm_set_active_address_space(NULL);
  process_set_current(NULL);
  pmm_init(&reg, 1u);
  pmm_frame_refcount_init();
  task_system_init();
  scheduler_init(SCHED_POLICY_PRIORITY);
  process_system_init();
  container_init();
  pipe_system_init();
  poll_set_hooks(mock_sock_events, mock_now_us, mock_sleep_us);

  /* 1. Verify scaled limits: >= 64 sockets and >= 32 (64) TCP connections. */
  if (SOCKET_MAX < 64) f++;
  if (TCP_MAX_CONNECTIONS < 32 || TCP_MAX_CONNECTIONS < 64) f++;

  p = process_create_root("p12-poll", 1000, 1000);
  if (!p) return 1;
  if (pipe_create(pfds) != 0) return 1;

  u_r = process_fd_alloc(p);
  p->fds[u_r].type = FD_TYPE_PIPE;
  p->fds[u_r].flags = FD_PIPE_FLAG_READ;
  p->fds[u_r].private_data = (void *)(intptr_t)pfds[0];
  gen_r = p->fds[u_r].fd_gen;

  u_w = process_fd_alloc(p);
  p->fds[u_w].type = FD_TYPE_PIPE;
  p->fds[u_w].flags = FD_PIPE_FLAG_WRITE;
  p->fds[u_w].private_data = (void *)(intptr_t)(pfds[1] - 256);

  u_s = process_fd_alloc(p);
  p->fds[u_s].type = FD_TYPE_SOCKET;
  p->fds[u_s].private_data = (void *)(intptr_t)7;
  gen_s = p->fds[u_s].fd_gen;

  /* 2. Empty pipe + silent socket times out using backoff sleeps (no busy spin). */
  pfd[0] = (struct capy_pollfd){ .fd = u_r, .events = CAPY_POLLIN, .expected_gen = gen_r };
  pfd[1] = (struct capy_pollfd){ .fd = u_s, .events = CAPY_POLLIN | CAPY_POLLOUT, .expected_gen = gen_s };
  g_fake_us = 0u;
  g_sleeps = 0u;
  g_mock_sock_ev = 0u;
  if (poll_fds_wait(p, pfd, 2u, 5, &cancel) != 0) f++;
  if (g_sleeps == 0u || g_sleeps > 32u) f++; /* bounded sleeping, not 5000 spins */

  /* 3. Cancel token interrupts wait immediately. */
  cancel = 1u;
  if (poll_fds_wait(p, pfd, 2u, 100, &cancel) != CAPY_ERR_CANCELED) f++;
  cancel = 0u;

  /* 4. Simultaneous pipe write + socket readiness detected cleanly. */
  if (pipe_write(pfds[0], msg, 4u) != 4) f++;
  g_mock_sock_ev = CAPY_POLLIN;
  if (poll_fds_wait(p, pfd, 2u, 10, &cancel) != 2) f++;
  if ((pfd[0].revents & CAPY_POLLIN) == 0u) f++;
  if ((pfd[1].revents & CAPY_POLLIN) == 0u) f++;

  /* 5. Reusing closed FD bumps fd_gen -> stale waiter sees CAPY_POLLNVAL! */
  process_fd_free(p, u_s);
  {
    int u_s2 = process_fd_alloc(p);
    p->fds[u_s2].type = FD_TYPE_SOCKET;
    p->fds[u_s2].private_data = (void *)(intptr_t)7;
    if (u_s2 == u_s && p->fds[u_s2].fd_gen == gen_s) f++;
    pfd[1].fd = u_s2;
    pfd[1].expected_gen = gen_s; /* stale generation! */
    if (poll_fds_wait(p, &pfd[1], 1u, 0, NULL) != 1 ||
        (pfd[1].revents & CAPY_POLLNVAL) == 0u) f++;
  }

  /* 6. IPv6 literals, bracketed URL authorities, DNS AAAA, and dual-stack fallback. */
  {
    struct capy_in6_addr a, b;
    char txt[64];
    uint16_t port = 0u;
    uint32_t ttl = 0u;
    /* ::1 loopback */
    if (capy_inet_pton6("::1", &a) != 0 || a.s6_addr[15] != 1u || a.s6_addr[0] != 0u) f++;
    if (capy_inet_ntop6(&a, txt, sizeof(txt)) < 0 || strcmp(txt, "::1") != 0) f++;
    /* 2001:db8::1 */
    if (capy_parse_ipv6_url_host("[2001:db8::1]:8443", &b, &port) != 0 || port != 8443u) f++;
    if (capy_inet_ntop6(&b, txt, sizeof(txt)) < 0 || strcmp(txt, "2001:db8::1") != 0) f++;
    /* Embedded IPv4 */
    if (capy_inet_pton6("::ffff:192.0.2.1", &b) != 0 ||
        b.s6_addr[12] != 192u || b.s6_addr[13] != 0u || b.s6_addr[14] != 2u || b.s6_addr[15] != 1u) f++;
    /* Reject malformed literals */
    if (capy_inet_pton6(":::1", &b) == 0) f++;
    if (capy_inet_pton6("2001:db8::1::2", &b) == 0) f++;
    if (capy_inet_pton6("2001:db8:1", &b) == 0) f++;
    if (capy_parse_ipv6_url_host("[::1]:99999", &b, &port) == 0) f++;
    if (capy_parse_ipv6_url_host("::1", &b, &port) == 0) f++;

    /* Synthetic DNS AAAA response for id=0x1234, TTL=120, addr=2001:db8::42 */
    static const uint8_t dns_aaaa[] = {
      0x12, 0x34, 0x81, 0x80, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00,
      0x01, 'a', 0x00, 0x00, 0x1C, 0x00, 0x01,
      0xC0, 0x0C, 0x00, 0x1C, 0x00, 0x01, 0x00, 0x00, 0x00, 0x78, 0x00, 0x10,
      0x20, 0x01, 0x0D, 0xB8, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x42
    };
    if (net_dns_parse_first_aaaa(dns_aaaa, sizeof(dns_aaaa), 0x1234u, &b, &ttl) != 0 ||
        ttl != 120u || b.s6_addr[15] != 0x42u) f++;
    if (net_dns_parse_first_aaaa(dns_aaaa, sizeof(dns_aaaa) - 1u, 0x1234u, &b, &ttl) == 0) f++;
    if (net_dns_parse_first_aaaa(dns_aaaa, sizeof(dns_aaaa), 0x9999u, &b, &ttl) == 0) f++;

    /* Dual-stack fallback */
    if (capy_dualstack_pick(1, 1, 1, 1) != AF_INET6) f++;
    if (capy_dualstack_pick(1, 0, 1, 1) != 2) f++;
    if (capy_dualstack_pick(0, 0, 1, 1) != 2) f++;
    if (capy_dualstack_pick(1, 0, 1, 0) != 0) f++;
  }

  /* 7. Pipe refcounting for dup/dup2: closing 1 write ref does NOT trigger EOF. */
  {
    int rp[2] = { -1, -1 };
    char b[4];
    if (pipe_create(rp) != 0) f++;
    else {
      if (pipe_ref_write(rp[0]) != 0) f++;
      if (pipe_close_write(rp[0]) != 0) f++;
      if ((pipe_poll_events(rp[0]) & PIPE_POLLHUP) != 0u) f++; /* still 1 writer */
      if (pipe_read(rp[0], b, sizeof(b)) != -1) f++; /* would block, NOT EOF (0) */
      if (pipe_close_write(rp[0]) != 0) f++;
      if ((pipe_poll_events(rp[0]) & PIPE_POLLHUP) == 0u) f++; /* now EOF! */
      if (pipe_read(rp[0], b, sizeof(b)) != 0) f++;
      (void)pipe_close_read(rp[0]);
    }
  }

  /* 8. process_fork() refcounts pipe FDs so child exit keeps parent open. */
  {
    int fp[2] = { -1, -1 };
    if (pipe_create(fp) == 0) {
      int rfd = process_fd_alloc(p);
      int wfd = process_fd_alloc(p);
      struct process *ch;
      char b[4];
      p->fds[rfd].type = FD_TYPE_PIPE;
      p->fds[rfd].flags = FD_PIPE_FLAG_READ;
      p->fds[rfd].private_data = (void *)(intptr_t)fp[0];
      p->fds[wfd].type = FD_TYPE_PIPE;
      p->fds[wfd].flags = FD_PIPE_FLAG_WRITE;
      p->fds[wfd].private_data = (void *)(intptr_t)fp[0];
      ch = process_fork(p);
      if (!ch) f++;
      else {
        process_destroy(ch);
        if ((pipe_poll_events(fp[0]) & PIPE_POLLHUP) != 0u) f++;
        if (pipe_read(fp[0], b, sizeof(b)) != -1) f++; /* still open writer */
      }
      process_fd_free(p, wfd);
      if ((pipe_poll_events(fp[0]) & PIPE_POLLHUP) == 0u) f++; /* now EOF */
      process_fd_free(p, rfd);
    } else f++;
  }

  /* 9. Wave 14: stalled socket wait terminates bounded without starvation. */
  {
    int u_st = process_fd_alloc(p);
    struct capy_pollfd sp;
    p->fds[u_st].type = FD_TYPE_SOCKET;
    p->fds[u_st].private_data = (void *)(intptr_t)7;
    sp = (struct capy_pollfd){ .fd = u_st, .events = CAPY_POLLIN,
                               .expected_gen = p->fds[u_st].fd_gen };
    g_fake_us = 0u;
    g_sleeps = 0u;
    g_mock_sock_ev = 0u;
    if (poll_fds_wait(p, &sp, 1u, 100, NULL) != 0) f++;
    if (g_sleeps == 0u || g_sleeps > 160u || g_fake_us < 100000ULL) f++;
    process_fd_free(p, u_st);
  }

  /* 10. Wave 16: capy_sockaddr_in6 ABI layout & IPv6 DNS flag contract. */
  if (sizeof(struct capy_sockaddr_in6) != 28u) f++;
  if (CAPY_AF_INET6 != AF_INET6 || CAPY_DNS_FLAG_AAAA != 1) f++;

  process_destroy(p);
  poll_set_hooks(NULL, NULL, NULL);
  printf("[test_p12_poll_net_ipv6] failures=%d\n", f);
  return f ? 1 : 0;
}

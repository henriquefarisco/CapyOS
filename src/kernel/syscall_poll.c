/* P12 (Etapa 16B): level-triggered SYS_POLL over pipes, sockets, and VFS FDs
 * with FD-generation checking, monotonic timeout, cancellation token, and
 * sleep backoff (no 100% CPU busy-spin while idle). */
#include "kernel/syscall_poll.h"

#include "kernel/pipe.h"
#include "kernel/process.h"
#include "kernel/syscall.h"
#include "kernel/syscall_native_abi.h"
#include "kernel/syscall_numbers.h"
#include "memory/vmm.h"

#include <stddef.h>
#include <stdint.h>

extern uint32_t socket_poll_events(int fd) __attribute__((weak));
extern uint64_t x64_timebase_now_us(void) __attribute__((weak));
extern void net_stack_delay_us(uint64_t us) __attribute__((weak));
extern int net_stack_poll(void) __attribute__((weak));
extern void task_yield(void) __attribute__((weak));

static poll_socket_events_fn g_sock_events_fn = NULL;
static poll_now_us_fn g_now_us_fn = NULL;
static poll_sleep_us_fn g_sleep_us_fn = NULL;

void poll_set_hooks(poll_socket_events_fn sock_fn,
                    poll_now_us_fn now_fn,
                    poll_sleep_us_fn sleep_fn) {
  g_sock_events_fn = sock_fn;
  g_now_us_fn = now_fn;
  g_sleep_us_fn = sleep_fn;
}

static uint64_t poll_get_now_us(uint64_t fallback) {
  if (g_now_us_fn) return g_now_us_fn();
  if (x64_timebase_now_us) return x64_timebase_now_us();
  return fallback;
}

static void poll_backoff_sleep(uint64_t us) {
  if (g_sleep_us_fn) {
    g_sleep_us_fn(us);
    return;
  }
  if (task_yield) task_yield();
  if (net_stack_delay_us) {
    net_stack_delay_us(us);
  }
}

static uint32_t poll_one_fd(struct process *proc, const struct capy_pollfd *pf) {
  struct file_descriptor *slot;
  uint32_t ev = 0u;
  if (!pf || pf->fd < 0 || pf->fd >= PROCESS_FD_MAX) return CAPY_POLLNVAL;
  slot = &proc->fds[pf->fd];
  if (slot->type == FD_TYPE_FREE) return CAPY_POLLNVAL;
  if (pf->expected_gen != 0u && slot->fd_gen != pf->expected_gen) {
    return CAPY_POLLNVAL;
  }
  if (slot->type == FD_TYPE_PIPE) {
    int pipe_id = (int)(intptr_t)slot->private_data;
    int query_fd = (slot->flags & FD_PIPE_FLAG_WRITE) ? (pipe_id + 256) : pipe_id;
    uint32_t pv = pipe_poll_events(query_fd);
    if (pv & PIPE_POLLIN) ev |= CAPY_POLLIN;
    if (pv & PIPE_POLLOUT) ev |= CAPY_POLLOUT;
    if (pv & PIPE_POLLERR) ev |= CAPY_POLLERR;
    if (pv & PIPE_POLLHUP) ev |= CAPY_POLLHUP;
  } else if (slot->type == FD_TYPE_SOCKET) {
    int kfd = (int)(intptr_t)slot->private_data;
    if (g_sock_events_fn) ev = g_sock_events_fn(kfd);
    else if (socket_poll_events) ev = socket_poll_events(kfd);
    else ev = CAPY_POLLERR;
  } else if (slot->type == FD_TYPE_VFS) {
    ev = CAPY_POLLIN | CAPY_POLLOUT;
  } else {
    return CAPY_POLLNVAL;
  }
  return ev & ((uint32_t)pf->events | CAPY_POLLERR | CAPY_POLLHUP | CAPY_POLLNVAL);
}

int poll_fds_wait(struct process *proc, struct capy_pollfd *fds, size_t nfds,
                  int32_t timeout_ms, const volatile uint32_t *cancel_flag) {
  uint64_t start_us;
  uint64_t elapsed_us = 0u;
  uint64_t timeout_us = (timeout_ms > 0) ? ((uint64_t)timeout_ms * 1000ULL) : 0ULL;
  uint32_t empty = 0u;
  int has_sock = 0;

  if (!proc) return CAPY_ERR_INVAL;
  if (nfds > CAPY_POLL_MAX_FDS) return CAPY_ERR_BADSIZE;
  if (nfds > 0u && !fds) return CAPY_ERR_INVAL;

  for (size_t i = 0u; i < nfds; ++i) {
    fds[i].revents = 0u;
    if (fds[i].fd >= 0 && fds[i].fd < PROCESS_FD_MAX &&
        proc->fds[fds[i].fd].type == FD_TYPE_SOCKET) {
      has_sock = 1;
    }
  }
  start_us = poll_get_now_us(0ULL);

  for (;;) {
    int ready = 0;
    if (cancel_flag && __atomic_load_n(cancel_flag, __ATOMIC_ACQUIRE) != 0u) {
      return CAPY_ERR_CANCELED;
    }
    if (has_sock && !g_sock_events_fn && net_stack_poll) {
      (void)net_stack_poll();
    }
    for (size_t i = 0u; i < nfds; ++i) {
      uint32_t re = poll_one_fd(proc, &fds[i]);
      fds[i].revents = (uint16_t)re;
      if (re != 0u) ready++;
    }
    if (ready > 0 || timeout_ms == 0) return ready;

    uint64_t now_us = poll_get_now_us(start_us + elapsed_us);
    elapsed_us = (now_us >= start_us) ? (now_us - start_us) : elapsed_us;
    if (timeout_ms > 0 && elapsed_us >= timeout_us) return 0;

    uint64_t step_us = (empty < 8u) ? 50ULL : ((empty < 24u) ? 250ULL : 1000ULL);
    empty++;
    if (timeout_ms > 0 && elapsed_us + step_us > timeout_us) {
      step_us = timeout_us - elapsed_us;
    }
    if (step_us == 0u) step_us = 1u;
    poll_backoff_sleep(step_us);
    if (!g_now_us_fn && !x64_timebase_now_us) elapsed_us += step_us;
  }
}

#if !defined(UNIT_TEST)
static int64_t sys_poll_impl(struct syscall_frame *f) {
  struct process *p = process_current();
  struct capy_pollfd local[CAPY_POLL_MAX_FDS];
  size_t nfds;
  int32_t timeout_ms;
  int rc;
  size_t bytes;

  if (!f || !p || !p->address_space) return CAPY_ERR_INVAL;
  nfds = (size_t)f->rsi;
  timeout_ms = (int32_t)f->rdx;
  if (nfds > CAPY_POLL_MAX_FDS) return CAPY_ERR_BADSIZE;
  bytes = nfds * sizeof(struct capy_pollfd);
  if (nfds > 0u) {
    if (!vmm_user_range_accessible(p->address_space, f->rdi, bytes, 1)) {
      return CAPY_ERR_FAULT;
    }
    if (!vmm_prepare_user_write(f->rdi, bytes)) return CAPY_ERR_FAULT;
    const struct capy_pollfd *u = (const struct capy_pollfd *)(uintptr_t)f->rdi;
    for (size_t i = 0u; i < nfds; ++i) local[i] = u[i];
  }
  rc = poll_fds_wait(p, nfds > 0u ? local : NULL, nfds, timeout_ms, NULL);
  if (rc >= 0 && nfds > 0u) {
    struct capy_pollfd *u = (struct capy_pollfd *)(uintptr_t)f->rdi;
    for (size_t i = 0u; i < nfds; ++i) u[i].revents = local[i].revents;
  }
  return (int64_t)rc;
}

void syscall_poll_register(void) {
  syscall_register(SYS_POLL, sys_poll_impl);
}
#else
void syscall_poll_register(void) {}
#endif

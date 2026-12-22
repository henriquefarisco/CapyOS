#ifndef KERNEL_SYSCALL_POLL_H
#define KERNEL_SYSCALL_POLL_H

#include <stddef.h>
#include <stdint.h>

#define CAPY_POLLIN   0x0001u
#define CAPY_POLLOUT  0x0004u
#define CAPY_POLLERR  0x0008u
#define CAPY_POLLHUP  0x0010u
#define CAPY_POLLNVAL 0x0020u

#define CAPY_POLL_MAX_FDS 128u

struct capy_pollfd {
  int32_t fd;
  uint16_t events;
  uint16_t revents;
  uint32_t expected_gen;
  uint32_t reserved;
};

struct process;

typedef uint32_t (*poll_socket_events_fn)(int kernel_fd);
typedef uint64_t (*poll_now_us_fn)(void);
typedef void (*poll_sleep_us_fn)(uint64_t us);

/* Optional backend overrides for host unit tests. Passing NULL restores defaults. */
void poll_set_hooks(poll_socket_events_fn sock_fn,
                    poll_now_us_fn now_fn,
                    poll_sleep_us_fn sleep_fn);

/* Level-triggered poll over process FDs (pipe, socket, VFS) with FD-generation
 * validation, monotonic deadline, and optional cancel flag (never busy-spins).
 * Returns count of ready fds (>= 0), CAPY_ERR_CANCELED, or negative error. */
int poll_fds_wait(struct process *proc, struct capy_pollfd *fds, size_t nfds,
                  int32_t timeout_ms, const volatile uint32_t *cancel_flag);

/* Registers SYS_POLL (68). */
void syscall_poll_register(void);

#endif /* KERNEL_SYSCALL_POLL_H */

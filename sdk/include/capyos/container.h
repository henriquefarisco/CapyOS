#ifndef CAPYOS_SDK_CONTAINER_H
#define CAPYOS_SDK_CONTAINER_H

#include <stdint.h>

#ifndef KERNEL_SYSCALL_NATIVE_ABI_H
#define CAPY_CONTAINER_INFO_ABI_VERSION 1u
#define CAPY_CONTAINER_NAME_ABI_MAX 32u

struct capy_container_info_abi {
  uint32_t abi_version;
  uint32_t id;
  uint32_t owner_pid;
  uint32_t tier;
  uint32_t state;
  uint32_t capabilities;
  uint64_t rss_pages;
  uint64_t max_ram_pages;
  uint64_t cpu_ticks_bsp;
  uint64_t cpu_ticks_ap;
  uint32_t cpu_quota_ticks;
  uint32_t cpu_window_ticks;
  uint32_t open_fds;
  uint32_t max_fds;
  uint32_t open_windows;
  uint32_t max_windows;
  char name[CAPY_CONTAINER_NAME_ABI_MAX];
};
#endif /* KERNEL_SYSCALL_NATIVE_ABI_H */

#ifdef __cplusplus
extern "C" {
#endif

int capy_container_self(struct capy_container_info_abi *out);
int capy_kill(unsigned int pid, int signal);
int capy_fork(void);
int capy_exec(const char *path, const char **argv);
int capy_wait(unsigned int pid, int *status);

#ifdef __cplusplus
}
#endif

#endif /* CAPYOS_SDK_CONTAINER_H */

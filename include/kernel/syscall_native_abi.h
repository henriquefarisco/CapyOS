#ifndef KERNEL_SYSCALL_NATIVE_ABI_H
#define KERNEL_SYSCALL_NATIVE_ABI_H

/* Shared ring-3 <-> kernel ABI for native VFS, monotonic clock, audio, and
 * container telemetry syscalls (Etapa 16). Pure <stdint.h> data types only. */

#include <stdint.h>

#define CAPY_O_RDONLY  0x01u
#define CAPY_O_WRONLY  0x02u
#define CAPY_O_RDWR    0x03u
#define CAPY_O_CREAT   0x04u
#define CAPY_O_TRUNC   0x08u
#define CAPY_O_APPEND  0x10u

#define CAPY_SEEK_SET 0
#define CAPY_SEEK_CUR 1
#define CAPY_SEEK_END 2

#define CAPY_CONTAINER_INFO_ABI_VERSION 1u
#define CAPY_CONTAINER_NAME_ABI_MAX 32u

struct capy_stat {
  uint64_t size;
  uint32_t ino;
  uint32_t uid;
  uint32_t gid;
  uint16_t mode;
  uint16_t perm;
  uint32_t reserved;
};

struct capy_audio_status_abi {
  uint8_t initialized;
  uint8_t playing;
  uint8_t low_latency;
  uint8_t available;
  uint16_t master_volume;
  uint16_t reserved0;
  uint32_t active_app_id;
  uint32_t sample_rate;
  uint32_t channels;
  uint32_t underruns;
  uint32_t reserved1;
  uint64_t played_frames;
  uint64_t source_frames;
  uint64_t playback_id;
};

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

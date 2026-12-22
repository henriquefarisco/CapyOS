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

/* P01 (Etapa 16B): additive native capability query, structured negative error
 * codes, generation-tagged handle, and versioned request header. Legacy
 * syscalls 0..55 continue returning -1 on error for ABI v1 compatibility. */
#define CAPY_ERR_GENERIC   (-1)
#define CAPY_ERR_NOMEM     (-12)
#define CAPY_ERR_ACCESS    (-13)
#define CAPY_ERR_FAULT     (-14)
#define CAPY_ERR_AGAIN     (-11)
#define CAPY_ERR_INVAL     (-22)
#define CAPY_ERR_NOSYS     (-38)
#define CAPY_ERR_BADSIZE   (-75)
#define CAPY_ERR_FLAGS     (-95)
#define CAPY_ERR_TIMEDOUT  (-110)
#define CAPY_ERR_STALE     (-116)
#define CAPY_ERR_CANCELED  (-125)

#define CAPY_CAPS_ABI_VERSION 1u

/* Active capability bits (only set when the kernel backend is truly wired). */
#define CAPY_CAP_VFS_STAT_LSEEK      (1ULL << 0)
#define CAPY_CAP_GFX_SURFACE_V1      (1ULL << 1)
#define CAPY_CAP_NET_IPV4_V1         (1ULL << 2)
#define CAPY_CAP_AUDIO_PCM_V1        (1ULL << 3)
#define CAPY_CAP_CONTAINER_V1        (1ULL << 4)
#define CAPY_CAP_CLOCK_MONO_US       (1ULL << 5)
/* Reserved bits for subsequent Etapa 16B slices (must remain 0 until accepted). */
#define CAPY_CAP_MPROTECT_WX         (1ULL << 6)
#define CAPY_CAP_ELF_STREAM_EXEC     (1ULL << 7)
#define CAPY_CAP_THREADS_FUTEX       (1ULL << 8)
#define CAPY_CAP_SHM_IPC             (1ULL << 9)
#define CAPY_CAP_NET_POLL_IPV6       (1ULL << 10)
#define CAPY_CAP_GFX_CLIPBOARD_IME   (1ULL << 11)
#define CAPY_CAP_GFX_SHARED_SURFACE  (1ULL << 12)
#define CAPY_CAP_AUDIO_STREAM_PCM    (1ULL << 13)

struct capy_gen_handle {
  uint32_t id;
  uint32_t generation;
};

struct capy_req_header {
  uint32_t abi_version;
  uint32_t struct_size;
  uint32_t flags;
  uint32_t reserved;
  uint64_t deadline_us;
  uint64_t cancel_token;
};

struct capy_caps_info_abi {
  uint32_t abi_version;
  uint32_t struct_size;
  uint32_t flags;
  uint32_t syscall_count;
  uint64_t caps_lo;
  uint64_t caps_hi;
  uint64_t max_user_low;
  uint64_t reserved[3];
};

static inline int capy_has_cap(const struct capy_caps_info_abi *caps,
                               uint64_t cap_bit) {
  if (!caps || caps->abi_version != CAPY_CAPS_ABI_VERSION) return 0;
  if (caps->struct_size < (uint32_t)sizeof(*caps)) return 0;
  return (caps->caps_lo & cap_bit) == cap_bit ? 1 : 0;
}

#endif /* KERNEL_SYSCALL_NATIVE_ABI_H */

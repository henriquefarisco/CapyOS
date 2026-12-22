#ifndef CAPYOS_SDK_ABI_H
#define CAPYOS_SDK_ABI_H

#include <stdint.h>

#define CAPYOS_SDK_ABI_NAME "capyos-base"
#define CAPYOS_SDK_ABI_VERSION 3u
#define CAPYOS_SDK_ABI_TOKEN "capyos-base-v3"
#define CAPYOS_SDK_VERSION "0.1.0-alpha"
#define CAPYOS_SDK_NATIVE_ABI_VERSION 1u

#ifndef KERNEL_SYSCALL_NATIVE_ABI_H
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

#define CAPY_CAP_VFS_STAT_LSEEK      (1ULL << 0)
#define CAPY_CAP_GFX_SURFACE_V1      (1ULL << 1)
#define CAPY_CAP_NET_IPV4_V1         (1ULL << 2)
#define CAPY_CAP_AUDIO_PCM_V1        (1ULL << 3)
#define CAPY_CAP_CONTAINER_V1        (1ULL << 4)
#define CAPY_CAP_CLOCK_MONO_US       (1ULL << 5)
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

#ifdef __cplusplus
extern "C" {
#endif

int capy_query_caps(struct capy_caps_info_abi *out);

#ifdef __cplusplus
}
#endif

struct capyos_sdk_abi_info {
  uint32_t struct_size;
  uint32_t abi_version;
  const char *abi_name;
  const char *abi_token;
};

#endif

#ifndef KERNEL_SYSCALL_NATIVE_H
#define KERNEL_SYSCALL_NATIVE_H

#include <stdint.h>

#include "kernel/syscall.h"
#include "kernel/syscall_native_abi.h"

struct syscall_native_ops {
  uint64_t (*clock_monotonic_us)(void);
  int (*audio_tone)(uint32_t freq_hz, uint32_t duration_ms, uint32_t gain_q15,
                    uint32_t app_id);
  int (*audio_status)(struct capy_audio_status_abi *out);
  int (*container_self)(uint32_t pid, uint32_t container_id,
                        struct capy_container_info_abi *out);
  int (*audio_pcm_play)(uint32_t app_id, const uint8_t *wav_data,
                        size_t wav_len);
  int (*query_caps)(struct capy_caps_info_abi *out);
};

void syscall_native_install_ops(const struct syscall_native_ops *ops);
const struct syscall_native_ops *syscall_native_get_ops(void);
void syscall_native_install_default_ops(void);
void syscall_native_register_handlers(void);

int64_t sys_native_stat(struct syscall_frame *f);
int64_t sys_native_fstat(struct syscall_frame *f);
int64_t sys_native_lseek(struct syscall_frame *f);
int64_t sys_clock_monotonic_us(struct syscall_frame *f);
int64_t sys_audio_tone(struct syscall_frame *f);
int64_t sys_audio_status(struct syscall_frame *f);
int64_t sys_container_self(struct syscall_frame *f);
int64_t sys_audio_pcm_play(struct syscall_frame *f);
int64_t sys_query_caps(struct syscall_frame *f);

#endif /* KERNEL_SYSCALL_NATIVE_H */

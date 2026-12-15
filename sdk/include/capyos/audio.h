#ifndef CAPYOS_SDK_AUDIO_H
#define CAPYOS_SDK_AUDIO_H

#include <stdint.h>

#ifndef KERNEL_SYSCALL_NATIVE_ABI_H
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
#endif /* KERNEL_SYSCALL_NATIVE_ABI_H */

#ifdef __cplusplus
extern "C" {
#endif

int capy_audio_tone(uint32_t freq_hz, uint32_t duration_ms, uint32_t gain_q15,
                    uint32_t app_id);
int capy_audio_status(struct capy_audio_status_abi *out);

#ifdef __cplusplus
}
#endif

#endif /* CAPYOS_SDK_AUDIO_H */

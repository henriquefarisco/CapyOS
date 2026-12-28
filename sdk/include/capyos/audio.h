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

#ifndef KERNEL_MEDIA_STREAM_ABI_H
#define CAPY_AUDIO_STREAM_ABI_VERSION      1u
#define CAPY_AUDIO_STREAM_MAX_WRITE_FRAMES 16384u
#define CAPY_AUDIO_STREAM_OP_OPEN          1u
#define CAPY_AUDIO_STREAM_OP_WRITE         2u
#define CAPY_AUDIO_STREAM_OP_PAUSE         3u
#define CAPY_AUDIO_STREAM_OP_MUTE          4u
#define CAPY_AUDIO_STREAM_OP_FLUSH         5u
#define CAPY_AUDIO_STREAM_OP_STATUS        6u
#define CAPY_AUDIO_STREAM_OP_CLOSE         7u
#define CAPY_AUDIO_STREAM_FLAG_PAUSED      0x01u
#define CAPY_AUDIO_STREAM_FLAG_MUTED       0x02u

struct capy_audio_stream_status {
  uint64_t frames_written;
  uint64_t frames_read;
  uint64_t underruns;
  uint64_t overruns;
  uint32_t buffered_frames;
  uint32_t sample_rate;
  uint8_t paused;
  uint8_t muted;
  uint8_t active;
  uint8_t pad;
};

struct capy_audio_stream_req {
  uint32_t abi_version;
  uint32_t struct_size;
  uint32_t op;
  uint32_t flags;
  int32_t stream_id;
  uint32_t sample_rate;
  uint32_t channels;
  uint32_t frames;
  uint64_t pcm_ptr;
  uint64_t status_ptr;
};
#endif /* KERNEL_MEDIA_STREAM_ABI_H */

#ifdef __cplusplus
extern "C" {
#endif

int capy_audio_tone(uint32_t freq_hz, uint32_t duration_ms, uint32_t gain_q15,
                    uint32_t app_id);
int capy_audio_status(struct capy_audio_status_abi *out);
int64_t capy_audio_stream(const struct capy_audio_stream_req *req);

#ifdef __cplusplus
}
#endif

#endif /* CAPYOS_SDK_AUDIO_H */

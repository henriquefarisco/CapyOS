#ifndef KERNEL_MEDIA_STREAM_ABI_H
#define KERNEL_MEDIA_STREAM_ABI_H

#include <stddef.h>
#include <stdint.h>

/* P18a (Etapa 16B): shared window surface ownership state machine.
 * Transitions: FREE -> WRITING -> READY -> DISPLAYING -> FREE.
 * Recycling/writing while DISPLAYING is forbidden (zero tearing/UAF). */
enum capy_surface_state {
  CAPY_SURF_FREE = 0,
  CAPY_SURF_WRITING = 1,
  CAPY_SURF_READY = 2,
  CAPY_SURF_DISPLAYING = 3
};

struct capy_surface_slot {
  uint32_t width;
  uint32_t height;
  uint32_t stride;
  uint32_t generation;
  uint32_t state;
  uint32_t damage_x;
  uint32_t damage_y;
  uint32_t damage_w;
  uint32_t damage_h;
  uint64_t frames_presented;
};

int capy_surf_begin_write(struct capy_surface_slot *s, uint32_t w, uint32_t h,
                          uint32_t stride);
int capy_surf_commit_ready(struct capy_surface_slot *s,
                           uint32_t dx, uint32_t dy, uint32_t dw, uint32_t dh);
int capy_surf_acquire_display(struct capy_surface_slot *s, uint32_t expected_gen);
int capy_surf_release_display(struct capy_surface_slot *s, uint32_t expected_gen);
int capy_surf_resize_reset(struct capy_surface_slot *s, uint32_t w, uint32_t h,
                           uint32_t stride);

/* P18b (Etapa 16B): per-client continuous PCM audio stream (no 2 MiB / 11 s
 * monolithic buffer cap). Supports pause, mute, flush, underrun/overrun counts,
 * and sample-clock timestamp tracking across > 120 s of continuous audio. */
#define CAPY_AUDIO_STREAM_MAX_CLIENTS 8u
#define CAPY_AUDIO_STREAM_RING_FRAMES 16384u /* ~341 ms @ 48 kHz stereo int16 */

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

void capy_astream_init(void);
int capy_astream_open(uint32_t owner_pid, uint32_t sample_rate,
                      uint32_t channels);
int capy_astream_write(int stream_id, uint32_t owner_pid,
                       const int16_t *pcm, uint32_t frames);
int capy_astream_read_mix(int stream_id, int16_t *out_pcm, uint32_t frames);
int capy_astream_set_paused(int stream_id, uint32_t owner_pid, int paused);
int capy_astream_set_muted(int stream_id, uint32_t owner_pid, int muted);
int capy_astream_flush(int stream_id, uint32_t owner_pid);
int capy_astream_close(int stream_id, uint32_t owner_pid);
int capy_astream_status(int stream_id, struct capy_audio_stream_status *out);
int capy_astream_status_owned(int stream_id, uint32_t owner_pid,
                              struct capy_audio_stream_status *out);
/* IRQ-safe saturating additive mix of all active unpaused client rings into
 * `output` (stereo interleaved S16LE, `frames` stereo frames). Muted streams
 * advance their ring silently. Returns number of active streams mixed. */
int capy_astream_mix_all_additive(int16_t *output, uint32_t frames);

/* P18b-c (Etapa 16B): versioned continuous PCM stream syscall ABI
 * (SYS_AUDIO_STREAM = 69). Preserves SYS_AUDIO_PCM_PLAY (55) unchanged. */
#define CAPY_AUDIO_STREAM_ABI_VERSION      1u
#define CAPY_AUDIO_STREAM_MAX_WRITE_FRAMES 16384u
#define CAPY_AUDIO_STREAM_TIER01_RESERVE   2u
#define CAPY_AUDIO_STREAM_MAX_TIER2_PROC   4u
#define CAPY_AUDIO_STREAM_MAX_TIER3_PROC   2u

#define CAPY_AUDIO_STREAM_OP_OPEN   1u
#define CAPY_AUDIO_STREAM_OP_WRITE  2u
#define CAPY_AUDIO_STREAM_OP_PAUSE  3u
#define CAPY_AUDIO_STREAM_OP_MUTE   4u
#define CAPY_AUDIO_STREAM_OP_FLUSH  5u
#define CAPY_AUDIO_STREAM_OP_STATUS 6u
#define CAPY_AUDIO_STREAM_OP_CLOSE  7u

#define CAPY_AUDIO_STREAM_FLAG_PAUSED 0x01u
#define CAPY_AUDIO_STREAM_FLAG_MUTED  0x02u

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

int capy_astream_open_for_tier(uint32_t owner_pid, uint32_t container_id,
                               uint32_t qos_tier, uint32_t sample_rate,
                               uint32_t channels);
uint32_t capy_astream_active_count(void);
int capy_astream_has_buffered(void);
uint32_t capy_astream_close_owner(uint32_t owner_pid);
void audio_stream_on_process_exit(uint32_t pid);

struct syscall_frame;
int64_t sys_audio_stream(struct syscall_frame *f);
void syscall_audio_stream_register(void);

#endif /* KERNEL_MEDIA_STREAM_ABI_H */

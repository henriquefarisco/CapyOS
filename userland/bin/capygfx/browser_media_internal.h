/* Internal shared state between browser_media.c and browser_media_stream.c. */
#ifndef CAPYOS_CAPYGFX_BROWSER_MEDIA_INTERNAL_H
#define CAPYOS_CAPYGFX_BROWSER_MEDIA_INTERNAL_H

#include "browser_media.h"
#include "browser_navigation.h"

#ifdef CAPYOS_HAVE_CAPYCODECS_IMAGE
#include "browser_image.h"
#endif
#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
#include "browser_video.h"
#endif
#ifdef CAPYOS_HAVE_CAPYCODECS_AAC
#include "aac_decode.h"
#endif

#if defined(__STDC_HOSTED__) && (__STDC_HOSTED__ == 1)
#define MEDIA_HOST_BUILD 1
#else
#define MEDIA_HOST_BUILD 0
#endif

#define MEDIA_IMAGE_MAX 128u
#define MEDIA_IMAGE_BYTES_MAX (4u * 1024u * 1024u)
#define MEDIA_VIDEO_MAX 4u
#define MEDIA_VIDEO_BYTES_MAX (32u * 1024u * 1024u)
#define MEDIA_VIDEO_CHUNK_BYTES (4u * 1024u * 1024u)
#define MEDIA_AUDIO_BYTES_MAX (8u * 1024u * 1024u)
#define MEDIA_WAV_BYTES_MAX (8u * 1024u * 1024u)
#define MEDIA_PCM_RING_FRAMES 16384u /* ~341 ms @ 48 kHz stereo S16LE (64 KiB) */
#define MEDIA_RANGE_MAX_RETRIES 3u
#define MEDIA_ETAG_MAX 96u
#define MEDIA_CSS_URL_MAX 24u
#define CAPY_BROWSER_AUDIO_APP_ID 0x42524F57u

#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
struct media_video_slot {
  char url[BROWSER_NAVIGATION_URL_MAX];
  char audio_url[BROWSER_NAVIGATION_URL_MAX];
  char etag[MEDIA_ETAG_MAX];
  int etag_strong;
  uint32_t range_retries;
  uint32_t range_resumes;
  uint32_t range_restarts;
  uint32_t range_errors;
  uint8_t *raw_bytes; /* lazy 32 MiB capy_mmap/malloc */
  size_t len;
  size_t total_size;
  size_t next_offset;
  int supports_range;
  int range_done;
  int is_mse;
  uint8_t *audio_raw; /* lazy 8 MiB capy_mmap/malloc */
  size_t audio_len;
  uint8_t *wav_buf;   /* lazy 8 MiB capy_mmap/malloc */
  size_t wav_len;
  /* Continuous PCM ring buffer (no 2 MiB / 11 s monolithic cap). */
  int16_t *pcm_ring;  /* lazy MEDIA_PCM_RING_FRAMES * 2 int16 */
  uint32_t pcm_head;
  uint32_t pcm_tail;
  uint32_t pcm_buffered;
  uint32_t pcm_sample_rate;
  uint32_t pcm_channels;
  uint32_t pcm_read_offset; /* byte cursor inside decoded PCM stream */
  uint64_t pcm_frames_written;
  uint64_t pcm_frames_consumed;
  uint64_t pcm_underruns;
  uint64_t pcm_overruns;
  uint64_t play_origin_ms;
  uint64_t audio_clock_ms;
  uint64_t video_clock_ms;
  int64_t last_av_drift_ms;
  uint64_t frames_presented;
  uint64_t frames_dropped;
  uint32_t seek_keyframe;
  int audio_state;    /* 0 empty, 1 decoded WAV/PCM ready, -1 failed */
  int state;          /* 0 empty, 1 ready, -1 failed/miss, -2 quota */
  uint32_t fps_num;
  uint32_t fps_den;
  uint32_t frame_count;
  uint32_t cur_frame_idx;
  uint32_t frame_delay_ms;
  uint64_t last_step_ms;
  uint32_t duration_sec;
  uint32_t elapsed_sec;
  int playing;
  int muted;
  struct capyos_video_session *session;
  struct capyos_video_frame cur_frame;
  int has_cur_frame;
};
extern struct media_video_slot g_media_videos[MEDIA_VIDEO_MAX];
#endif

char media_lower(char c);
size_t media_strlen(const char *s);
int media_eq(const char *a, const char *b);
int media_prefix_ci(const char *s, const char *pfx);
void media_copy(char *dst, size_t cap, const char *src, size_t len);
const char *media_header(const struct http_response *r, const char *nm);
int media_type_is(const char *ct, const char *want);
int media_is_image_ct(const char *ct);
int media_is_video_ct(const char *ct);
int media_is_audio_ct(const char *ct);
uint32_t media_clamp_delay_ms(uint32_t ms);
void *media_lazy_alloc(size_t bytes);

/* Streaming / playback helpers in browser_media_stream.c. */
void media_audio_stop_hw(void);
void media_audio_sync_slot(const void *slot_ptr);
void media_video_slot_reset(void *slot_ptr);
#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
struct media_video_slot *media_vid_slot(const char *url);
int media_fetch_video_url(const struct browser_media_env *env,
                          const char *src, size_t slen, uint32_t media_flags);
int media_fetch_audio_url(const struct browser_media_env *env,
                          struct media_video_slot *slot);
int media_step_stream_slots(const struct browser_media_env *env);
int media_has_stream_pending(void);
#endif

#endif /* CAPYOS_CAPYGFX_BROWSER_MEDIA_INTERNAL_H */

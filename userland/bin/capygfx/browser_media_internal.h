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

#define MEDIA_IMAGE_MAX 24u
#define MEDIA_IMAGE_BYTES_MAX (256u * 1024u)
#define MEDIA_VIDEO_MAX 2u
#define MEDIA_VIDEO_BYTES_MAX (4u * 1024u * 1024u)
#define MEDIA_AUDIO_BYTES_MAX (2u * 1024u * 1024u)
#define MEDIA_WAV_BYTES_MAX (2u * 1024u * 1024u)
#define MEDIA_CSS_URL_MAX 4u
#define MEDIA_SB_CELL_MAX_W 320u
#define MEDIA_SB_CELL_MAX_H 240u
#define CAPY_BROWSER_AUDIO_APP_ID 0x42524F57u

#define MEDIA_YT_ANDROID_UA \
  "com.google.android.youtube/20.10.38 (Linux; U; Android 14) gzip"
#define MEDIA_YT_IOS_UA \
  "com.google.ios.youtube/20.10.4 (iPhone16,2; U; CPU iOS 18_3_2 like Mac OS X;)"

#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
struct media_video_slot {
  char url[BROWSER_NAVIGATION_URL_MAX];
  char sprite_url[BROWSER_NAVIGATION_URL_MAX];
  char audio_url[BROWSER_NAVIGATION_URL_MAX];
  uint8_t *raw_bytes; /* lazy 4 MiB capy_mmap/malloc */
  size_t len;
  uint8_t *audio_raw; /* lazy 2 MiB capy_mmap/malloc */
  size_t audio_len;
  uint8_t *wav_buf;   /* lazy 2 MiB capy_mmap/malloc */
  size_t wav_len;
  int audio_state;    /* 0 empty, 1 decoded WAV ready, -1 failed */
  int state;          /* 0 empty, 1 ready, -1 failed/miss */
  int is_storyboard;
  uint32_t sb_cols;
  uint32_t sb_rows;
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
int media_contains_ci(const char *s, const char *needle);
void media_copy(char *dst, size_t cap, const char *src, size_t len);
const char *media_header(const struct http_response *r, const char *nm);
int media_type_is(const char *ct, const char *want);
int media_is_image_ct(const char *ct);
int media_is_video_ct(const char *ct);
int media_is_audio_ct(const char *ct);
uint32_t media_parse_u32_param(const char *s, const char *key);
uint32_t media_clamp_delay_ms(uint32_t ms);
void *media_lazy_alloc(size_t bytes);

/* Streaming / playback helpers in browser_media_stream.c. */
void media_audio_stop_hw(void);
void media_audio_sync_slot(const void *slot_ptr);
void media_video_slot_reset(void *slot_ptr);
#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
struct media_video_slot *media_vid_slot(const char *url);
int media_parse_storyboard_uri(const char *uri, struct media_video_slot *slot);
int media_fetch_video_url(const struct browser_media_env *env,
                          const char *src, size_t slen);
int media_fetch_audio_url(const struct browser_media_env *env,
                          struct media_video_slot *slot);
#endif

#endif /* CAPYOS_CAPYGFX_BROWSER_MEDIA_INTERNAL_H */

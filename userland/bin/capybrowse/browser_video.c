/*
 * userland/bin/capybrowse/browser_video.c — CapyOS video decode adapter over
 * CapyCodecs `capy-codec-video` v1. See browser_video.h.
 */
#include "browser_video.h"

#include "capy_image.h"
#include "capy_video.h"

#define CAPYOS_VIDEO_ARENA (8u * 1024u * 1024u)
#define CAPYOS_VIDEO_MAX_W 1280u
#define CAPYOS_VIDEO_MAX_H 720u
#define CAPYOS_VIDEO_MAX_FRAMES 3600u

static uint8_t g_vid_arena[CAPYOS_VIDEO_ARENA];
static size_t g_vid_used;

static void *vid_alloc(size_t size, void *user_data) {
  size_t aligned;
  void *p;
  (void)user_data;
  if (size == 0u) return 0;
  aligned = (size + 15u) & ~(size_t)15u;
  if (aligned < size || aligned > CAPYOS_VIDEO_ARENA - g_vid_used) return 0;
  p = g_vid_arena + g_vid_used;
  g_vid_used += aligned;
  return p;
}

static void vid_free(void *ptr, void *user_data) {
  (void)ptr;
  (void)user_data;
}

static void vid_fill_limits(struct capy_video_limits *lim) {
  capy_video_default_limits(lim);
  lim->max_width = CAPYOS_VIDEO_MAX_W;
  lim->max_height = CAPYOS_VIDEO_MAX_H;
  lim->max_frames = CAPYOS_VIDEO_MAX_FRAMES;
  lim->max_output_bytes = CAPYOS_VIDEO_ARENA;
  lim->max_temporary_bytes = CAPYOS_VIDEO_ARENA;
}

const char *capyos_video_format_name(uint32_t format) {
  return capy_video_format_name((enum capy_video_format)format);
}

int capyos_video_probe(const uint8_t *bytes, size_t len,
                       struct capyos_video_info *out) {
  struct capy_video_limits lim;
  struct capy_video_info info;
  if (out) {
    out->format = 0u;
    out->width = 0u;
    out->height = 0u;
    out->frame_count = 0u;
    out->fps_num = 0u;
    out->fps_den = 0u;
  }
  if (!bytes || len == 0u || !out) return -1;
  vid_fill_limits(&lim);
  if (capy_video_probe_memory(bytes, len, &lim, &info) != CAPY_VIDEO_OK)
    return -1;
  out->format = (uint32_t)info.format;
  out->width = info.width;
  out->height = info.height;
  out->frame_count = info.frame_count;
  out->fps_num = info.fps_num;
  out->fps_den = info.fps_den;
  return 0;
}

int capyos_video_decode_frame(const uint8_t *bytes, size_t len,
                              uint32_t frame_index,
                              struct capyos_video_frame *out) {
  struct capy_image_allocator alloc;
  struct capy_video_limits lim;
  struct capy_video_frame vf;
  if (out) {
    out->width = 0u;
    out->height = 0u;
    out->frame_index = 0u;
    out->frame_count = 0u;
    out->delay_ms = 0u;
    out->pixels = 0;
  }
  if (!bytes || len == 0u || !out) return -1;
  g_vid_used = 0u;
  alloc.alloc = vid_alloc;
  alloc.free = vid_free;
  alloc.user_data = 0;
  vid_fill_limits(&lim);
  if (capy_video_decode_frame(bytes, len, frame_index, &alloc, &lim, &vf) !=
      CAPY_VIDEO_OK) {
    return -1;
  }
  out->width = vf.width;
  out->height = vf.height;
  out->frame_index = vf.index;
  out->frame_count = 0u;
  out->delay_ms = vf.delay_ms;
  out->pixels = vf.pixels;
  return 0;
}

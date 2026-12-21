/*
 * userland/bin/capybrowse/browser_video.c — CapyOS video decode adapter over
 * CapyCodecs `capy-codec-video` v1. See browser_video.h.
 */
#include "browser_video.h"

#include "capy_image.h"
#include "capy_video.h"

#if defined(__STDC_HOSTED__) && (__STDC_HOSTED__ == 1)
#include <stdlib.h>
#define VID_HOST_BUILD 1
#else
#include <capylibc/capylibc.h>
#define VID_HOST_BUILD 0
#endif

#define CAPYOS_VIDEO_ARENA (16u * 1024u * 1024u)
#define CAPYOS_VIDEO_MAX_W 1280u
#define CAPYOS_VIDEO_MAX_H 720u
#define CAPYOS_VIDEO_MAX_FRAMES 3600u
#define VID_BLK_MAGIC 0x56494442u

#if !VID_HOST_BUILD
struct vid_blk {
  size_t size;
  uint32_t free;
  uint32_t magic;
  struct vid_blk *next;
  size_t pad;
};

static uint8_t *g_vid_arena;
static struct vid_blk *g_vid_head;

static int vid_arena_init(void) {
  if (g_vid_arena && g_vid_head) return 0;
  void *p = capy_mmap(NULL, CAPYOS_VIDEO_ARENA,
                      CAPY_PROT_READ | CAPY_PROT_WRITE, 0u);
  if (!p || p == (void *)-1) return -1;
  g_vid_arena = (uint8_t *)p;
  g_vid_head = (struct vid_blk *)g_vid_arena;
  g_vid_head->size = CAPYOS_VIDEO_ARENA - sizeof(struct vid_blk);
  g_vid_head->free = 1u;
  g_vid_head->magic = VID_BLK_MAGIC;
  g_vid_head->next = NULL;
  g_vid_head->pad = 0u;
  return 0;
}

static void vid_coalesce(void) {
  struct vid_blk *b = g_vid_head;
  while (b && b->next) {
    uint8_t *end = (uint8_t *)(b + 1) + b->size;
    if (b->free && b->next->free && end == (uint8_t *)b->next) {
      b->size += sizeof(struct vid_blk) + b->next->size;
      b->next = b->next->next;
    } else {
      b = b->next;
    }
  }
}
#endif

static void *vid_alloc(size_t size, void *user_data) {
  (void)user_data;
  if (size == 0u || size > CAPYOS_VIDEO_ARENA) return NULL;
#if VID_HOST_BUILD
  return malloc(size);
#else
  size_t aligned;
  struct vid_blk *b;
  if (vid_arena_init() != 0) return NULL;
  aligned = (size + 15u) & ~(size_t)15u;
  if (aligned < size) return NULL;
  b = g_vid_head;
  while (b) {
    if (b->magic != VID_BLK_MAGIC) return NULL;
    if (b->free && b->size >= aligned) {
      if (b->size >= aligned + sizeof(struct vid_blk) + 32u) {
        struct vid_blk *nb =
            (struct vid_blk *)((uint8_t *)(b + 1) + aligned);
        nb->size = b->size - aligned - sizeof(struct vid_blk);
        nb->free = 1u;
        nb->magic = VID_BLK_MAGIC;
        nb->next = b->next;
        nb->pad = 0u;
        b->size = aligned;
        b->next = nb;
      }
      b->free = 0u;
      return (void *)(b + 1);
    }
    b = b->next;
  }
  return NULL;
#endif
}

static void vid_free(void *ptr, void *user_data) {
  (void)user_data;
  if (!ptr) return;
#if VID_HOST_BUILD
  free(ptr);
#else
  {
    struct vid_blk *b = ((struct vid_blk *)ptr) - 1;
    if (!g_vid_arena || (uint8_t *)b < g_vid_arena ||
        (uint8_t *)b >= g_vid_arena + CAPYOS_VIDEO_ARENA ||
        b->magic != VID_BLK_MAGIC) {
      return;
    }
    b->free = 1u;
    vid_coalesce();
  }
#endif
}

static void vid_fill_alloc(struct capy_image_allocator *alloc) {
  alloc->alloc = vid_alloc;
  alloc->free = vid_free;
  alloc->user_data = NULL;
}

static void vid_fill_limits(struct capy_video_limits *lim) {
  capy_video_default_limits(lim);
  lim->max_width = CAPYOS_VIDEO_MAX_W;
  lim->max_height = CAPYOS_VIDEO_MAX_H;
  lim->max_frames = CAPYOS_VIDEO_MAX_FRAMES;
  lim->max_output_bytes = CAPYOS_VIDEO_ARENA;
  lim->max_temporary_bytes = CAPYOS_VIDEO_ARENA;
}

static void vid_zero_frame(struct capyos_video_frame *out) {
  if (!out) return;
  out->width = 0u;
  out->height = 0u;
  out->frame_index = 0u;
  out->frame_count = 0u;
  out->delay_ms = 0u;
  out->pixels = NULL;
}

static void vid_copy_info(struct capyos_video_info *dst,
                          const struct capy_video_info *src) {
  dst->format = (uint32_t)src->format;
  dst->width = src->width;
  dst->height = src->height;
  dst->frame_count = src->frame_count;
  dst->fps_num = src->fps_num;
  dst->fps_den = src->fps_den;
}

static struct capy_video_frame g_single_frame;
static int g_has_single_frame;

struct capyos_video_session {
  struct capy_video_session *inner;
  struct capy_video_frame cur;
  int has_cur;
  uint32_t frame_count;
};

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
  vid_copy_info(out, &info);
  return 0;
}

int capyos_video_decode_frame(const uint8_t *bytes, size_t len,
                              uint32_t frame_index,
                              struct capyos_video_frame *out) {
  struct capy_image_allocator alloc;
  struct capy_video_limits lim;
  vid_zero_frame(out);
  if (!bytes || len == 0u || !out) return -1;
  if (g_has_single_frame) {
    capy_video_frame_free(&g_single_frame);
    g_has_single_frame = 0;
  }
  vid_fill_alloc(&alloc);
  vid_fill_limits(&lim);
  if (capy_video_decode_frame(bytes, len, frame_index, &alloc, &lim,
                              &g_single_frame) != CAPY_VIDEO_OK) {
    return -1;
  }
  g_has_single_frame = 1;
  out->width = g_single_frame.width;
  out->height = g_single_frame.height;
  out->frame_index = g_single_frame.index;
  out->frame_count = 0u;
  out->delay_ms = g_single_frame.delay_ms;
  out->pixels = g_single_frame.pixels;
  return 0;
}

int capyos_video_session_open(const uint8_t *bytes, size_t len,
                              struct capyos_video_info *out_info,
                              struct capyos_video_session **out_session) {
  struct capy_image_allocator alloc;
  struct capy_video_limits lim;
  struct capy_video_info info;
  struct capyos_video_session *s;
  if (out_session) *out_session = NULL;
  if (!bytes || len == 0u || !out_session) return -1;
  s = (struct capyos_video_session *)vid_alloc(sizeof(*s), NULL);
  if (!s) return -1;
  s->inner = NULL;
  s->has_cur = 0;
  s->frame_count = 0u;
  vid_fill_alloc(&alloc);
  vid_fill_limits(&lim);
  if (capy_video_session_open(bytes, len, &alloc, &lim, &info, &s->inner) !=
      CAPY_VIDEO_OK) {
    vid_free(s, NULL);
    return -1;
  }
  s->frame_count = info.frame_count;
  if (out_info) vid_copy_info(out_info, &info);
  *out_session = s;
  return 0;
}

int capyos_video_session_next_frame(struct capyos_video_session *session,
                                    struct capyos_video_frame *out_frame) {
  struct capy_video_frame next_vf;
  vid_zero_frame(out_frame);
  if (!session || !session->inner || !out_frame) return -1;
  if (session->has_cur) {
    capy_video_frame_free(&session->cur);
    session->has_cur = 0;
  }
  if (capy_video_session_next_frame(session->inner, &next_vf) != CAPY_VIDEO_OK)
    return -1;
  session->cur = next_vf;
  session->has_cur = 1;
  out_frame->width = next_vf.width;
  out_frame->height = next_vf.height;
  out_frame->frame_index = next_vf.index;
  out_frame->frame_count = session->frame_count;
  out_frame->delay_ms = next_vf.delay_ms;
  out_frame->pixels = next_vf.pixels;
  return 0;
}

int capyos_video_session_seek(struct capyos_video_session *session,
                              uint32_t target_frame) {
  if (!session || !session->inner) return -1;
  if (capy_video_session_seek(session->inner, target_frame) != CAPY_VIDEO_OK)
    return -1;
  return 0;
}

void capyos_video_session_close(struct capyos_video_session *session) {
  if (!session) return;
  if (session->has_cur) {
    capy_video_frame_free(&session->cur);
    session->has_cur = 0;
  }
  if (session->inner) {
    capy_video_session_close(session->inner);
    session->inner = NULL;
  }
  vid_free(session, NULL);
}

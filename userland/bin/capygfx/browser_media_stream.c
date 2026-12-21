/* Streaming H.264/MP4 video sessions, storyboards, AAC audio & player UI. */
#include "browser_media_internal.h"

#if !MEDIA_HOST_BUILD
#include <capylibc/capylibc.h>
#endif

#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
#ifdef CAPYOS_HAVE_CAPYCODECS_IMAGE
static uint32_t g_sb_frame[MEDIA_SB_CELL_MAX_W * MEDIA_SB_CELL_MAX_H];
#endif
#ifdef CAPYOS_HAVE_CAPYCODECS_AAC
static struct capy_aac_dec *g_aac_dec;
#endif

struct media_stream_sink {
  uint8_t *dst;
  size_t cap;
  size_t len;
};

static int media_stream_write(const uint8_t *chunk, size_t len,
                              size_t total_received, size_t content_length,
                              void *ctx) {
  struct media_stream_sink *sk = (struct media_stream_sink *)ctx;
  size_t i, room;
  (void)total_received;
  (void)content_length;
  if (!sk || !sk->dst || !chunk || len == 0u) return 0;
  if (sk->len >= sk->cap) return 0;
  room = sk->cap - sk->len;
  if (len < room) room = len;
  for (i = 0u; i < room; ++i) sk->dst[sk->len + i] = chunk[i];
  sk->len += room;
  return 0;
}

void media_audio_stop_hw(void) {
#if !MEDIA_HOST_BUILD
  (void)capy_audio_play_wav(NULL, 0u, CAPY_BROWSER_AUDIO_APP_ID);
#endif
}

void media_audio_sync_slot(const void *slot_ptr) {
#if !MEDIA_HOST_BUILD
  const struct media_video_slot *s = (const struct media_video_slot *)slot_ptr;
  if (!s) return;
  if (s->playing && !s->muted && s->audio_state == 1 && s->wav_buf &&
      s->wav_len > 44u) {
    (void)capy_audio_play_wav(s->wav_buf, s->wav_len,
                              CAPY_BROWSER_AUDIO_APP_ID);
  } else {
    media_audio_stop_hw();
  }
#else
  (void)slot_ptr;
#endif
}

static void media_update_elapsed(struct media_video_slot *s) {
  if (s->fps_num > 0u && s->fps_den > 0u) {
    s->elapsed_sec =
        (uint32_t)(((uint64_t)s->cur_frame_idx * (uint64_t)s->fps_den) /
                   (uint64_t)s->fps_num);
  } else {
    s->elapsed_sec = (uint32_t)(((uint64_t)s->cur_frame_idx *
                                 (uint64_t)s->frame_delay_ms) / 1000u);
  }
}

struct media_video_slot *media_vid_slot(const char *url) {
  size_t i;
  struct media_video_slot *empty = NULL;
  for (i = 0u; i < MEDIA_VIDEO_MAX; ++i) {
    if (g_media_videos[i].url[0] != '\0' && media_eq(g_media_videos[i].url, url))
      return &g_media_videos[i];
    if (!empty && g_media_videos[i].url[0] == '\0') empty = &g_media_videos[i];
  }
  return empty;
}

void media_video_slot_reset(void *slot_ptr) {
  struct media_video_slot *s = (struct media_video_slot *)slot_ptr;
  if (!s) return;
  if (s->session) {
    capyos_video_session_close(s->session);
    s->session = NULL;
  }
  s->url[0] = '\0';
  s->sprite_url[0] = '\0';
  s->audio_url[0] = '\0';
  s->len = 0u;
  s->audio_len = 0u;
  s->wav_len = 0u;
  s->audio_state = 0;
  s->state = 0;
  s->is_storyboard = 0;
  s->sb_cols = 0u;
  s->sb_rows = 0u;
  s->fps_num = 0u;
  s->fps_den = 0u;
  s->frame_count = 0u;
  s->cur_frame_idx = 0u;
  s->frame_delay_ms = 66u;
  s->last_step_ms = 0u;
  s->duration_sec = 0u;
  s->elapsed_sec = 0u;
  s->playing = 0;
  s->muted = 0;
  s->has_cur_frame = 0;
}

int media_parse_storyboard_uri(const char *uri, struct media_video_slot *slot) {
  size_t i = 0u, ulen;
  const char *u = NULL;
  uint32_t cols, rows, count, ms;
  if (!uri || !slot || !media_prefix_ci(uri, "data:capy-storyboard;")) return 0;
  cols = media_parse_u32_param(uri, "cols=");
  rows = media_parse_u32_param(uri, "rows=");
  count = media_parse_u32_param(uri, "count=");
  ms = media_parse_u32_param(uri, "ms=");
  while (uri[i]) {
    if (uri[i] == ';' && media_prefix_ci(uri + i + 1u, "url=")) {
      u = uri + i + 5u;
      break;
    }
    i++;
  }
  if (!u || !u[0] || cols == 0u || rows == 0u || cols > 16u || rows > 16u)
    return 0;
  ulen = media_strlen(u);
  if (ulen == 0u || ulen >= sizeof(slot->sprite_url)) return 0;
  if (count == 0u || count > cols * rows) count = cols * rows;
  if (ms == 0u) ms = 2000u;
  media_copy(slot->sprite_url, sizeof(slot->sprite_url), u, ulen);
  slot->is_storyboard = 1;
  slot->sb_cols = cols;
  slot->sb_rows = rows;
  slot->frame_count = count;
  slot->frame_delay_ms = media_clamp_delay_ms(ms);
  slot->duration_sec = (uint32_t)(((uint64_t)count * (uint64_t)ms) / 1000u);
  return 1;
}

static int media_stream_with_yt_fallback(const struct browser_media_env *env,
                                         const char *url, uint8_t *dst,
                                         size_t cap, const char *range_hdr,
                                         size_t *out_len) {
  int is_gv = media_contains_ci(url, "googlevideo.com");
  struct browser_fetch_header hdrs[1];
  int hcnt = 0;
  struct media_stream_sink sk;
  int rc;
  *out_len = 0u;
  if (is_gv && range_hdr && range_hdr[0]) {
    hdrs[0].name = "Range";
    hdrs[0].value = range_hdr;
    hcnt = 1;
  }
  sk.dst = dst;
  sk.cap = cap;
  sk.len = 0u;
  rc = browser_fetch_stream(env->fetch, url, hcnt ? hdrs : NULL, hcnt,
                            is_gv ? MEDIA_YT_ANDROID_UA : NULL,
                            media_stream_write, &sk, env->scratch_resp);
  if ((rc < 0 || env->scratch_resp->status_code == 403 ||
       env->scratch_resp->status_code < 200 ||
       env->scratch_resp->status_code >= 300 || sk.len == 0u) &&
      is_gv) {
    sk.len = 0u;
    rc = browser_fetch_stream(env->fetch, url, hcnt ? hdrs : NULL, hcnt,
                              MEDIA_YT_IOS_UA, media_stream_write, &sk,
                              env->scratch_resp);
  }
  if (rc < 0 || env->scratch_resp->status_code < 200 ||
      env->scratch_resp->status_code >= 300 || sk.len == 0u)
    return 0;
  *out_len = sk.len;
  return 1;
}

int media_fetch_video_url(const struct browser_media_env *env,
                          const char *src, size_t slen) {
  char url[BROWSER_NAVIGATION_URL_MAX];
  struct media_video_slot *slot;
  const char *fetch_url, *ct;
  struct capyos_video_info info;
  if (!src || slen == 0u || slen >= sizeof(url)) return 0;
  media_copy(url, sizeof(url), src, slen);
  slot = media_vid_slot(url);
  if (!slot || (slot->url[0] != '\0' && slot->state != 0)) return 0;
  media_copy(slot->url, sizeof(slot->url), url, slen);
  if (!slot->is_storyboard && media_prefix_ci(url, "data:capy-storyboard;")) {
    if (!media_parse_storyboard_uri(url, slot)) {
      slot->state = -1;
      return 0;
    }
  }
  fetch_url = slot->is_storyboard ? slot->sprite_url : url;
  if (!browser_fetch_subresource_allowed(env->page_secure, fetch_url)) {
    slot->state = -1;
    return 0;
  }
  slot->state = -1;
  if (!slot->raw_bytes)
    slot->raw_bytes = (uint8_t *)media_lazy_alloc(MEDIA_VIDEO_BYTES_MAX);
  if (!slot->raw_bytes) return 0;
  if (!media_stream_with_yt_fallback(env, fetch_url, slot->raw_bytes,
                                     MEDIA_VIDEO_BYTES_MAX,
                                     "bytes=0-4194303", &slot->len))
    return 0;
  ct = media_header(env->scratch_resp, "Content-Type");
  if (!page_budget_add_bytes(env->budget, slot->len)) return 0;

  if (slot->is_storyboard) {
#ifdef CAPYOS_HAVE_CAPYCODECS_IMAGE
    struct capyos_image img;
    if (!media_is_image_ct(ct)) return 0;
    if (capyos_image_decode(slot->raw_bytes, slot->len, &img) != 0 ||
        img.width < slot->sb_cols || img.height < slot->sb_rows)
      return 0;
    slot->cur_frame_idx = 0u;
    slot->elapsed_sec = 0u;
    slot->last_step_ms = env->now_ms;
    slot->state = 1;
    return 1;
#else
    return 0;
#endif
  }

  if (!media_is_video_ct(ct)) return 0;
  if (slot->session) {
    capyos_video_session_close(slot->session);
    slot->session = NULL;
  }
  if (capyos_video_session_open(slot->raw_bytes, slot->len, &info,
                                &slot->session) != 0)
    return 0;
  slot->frame_count = info.frame_count > 0u ? info.frame_count : 1u;
  slot->fps_num = info.fps_num;
  slot->fps_den = info.fps_den;
  if (info.fps_num > 0u && info.fps_den > 0u) {
    uint64_t ms = ((uint64_t)info.fps_den * 1000u) / (uint64_t)info.fps_num;
    slot->frame_delay_ms = media_clamp_delay_ms((uint32_t)ms);
    slot->duration_sec =
        (uint32_t)(((uint64_t)slot->frame_count * (uint64_t)info.fps_den) /
                   (uint64_t)info.fps_num);
  } else {
    slot->frame_delay_ms = 66u;
    slot->duration_sec =
        (uint32_t)(((uint64_t)slot->frame_count * 66u) / 1000u);
  }
  slot->has_cur_frame = 0;
  if (capyos_video_session_next_frame(slot->session, &slot->cur_frame) != 0) {
    capyos_video_session_close(slot->session);
    slot->session = NULL;
    return 0;
  }
  slot->has_cur_frame = 1;
  slot->cur_frame_idx = slot->cur_frame.frame_index;
  if (slot->cur_frame.delay_ms >= 20u)
    slot->frame_delay_ms = media_clamp_delay_ms(slot->cur_frame.delay_ms);
  slot->elapsed_sec = 0u;
  slot->last_step_ms = env->now_ms;
  slot->state = 1;
  return 1;
}

int media_fetch_audio_url(const struct browser_media_env *env,
                          struct media_video_slot *slot) {
#ifdef CAPYOS_HAVE_CAPYCODECS_AAC
  const char *ct;
  if (!slot || slot->state != 1 || slot->audio_state != 0 ||
      !slot->audio_url[0])
    return 0;
  slot->audio_state = -1;
  if (!browser_fetch_subresource_allowed(env->page_secure, slot->audio_url))
    return 0;
  if (!slot->audio_raw)
    slot->audio_raw = (uint8_t *)media_lazy_alloc(MEDIA_AUDIO_BYTES_MAX);
  if (!slot->wav_buf)
    slot->wav_buf = (uint8_t *)media_lazy_alloc(MEDIA_WAV_BYTES_MAX);
  if (!g_aac_dec)
    g_aac_dec = (struct capy_aac_dec *)media_lazy_alloc(sizeof(*g_aac_dec));
  if (!slot->audio_raw || !slot->wav_buf || !g_aac_dec) return 0;
  if (!media_stream_with_yt_fallback(env, slot->audio_url, slot->audio_raw,
                                     MEDIA_AUDIO_BYTES_MAX,
                                     "bytes=0-2097151", &slot->audio_len))
    return 0;
  ct = media_header(env->scratch_resp, "Content-Type");
  if (!media_is_audio_ct(ct)) return 0;
  if (capy_aac_decode_mp4_to_wav(g_aac_dec, slot->audio_raw, slot->audio_len,
                                 slot->wav_buf, MEDIA_WAV_BYTES_MAX,
                                 &slot->wav_len, 25u) != CAPY_AAC_OK ||
      slot->wav_len <= 44u) {
    return 0;
  }
  slot->audio_state = 1;
  if (slot->playing && !slot->muted) media_audio_sync_slot(slot);
  return 1;
#else
  (void)env;
  (void)slot;
  return 0;
#endif
}

#ifdef CAPYOS_HAVE_CAPYCODECS_IMAGE
static int media_resolve_storyboard_cell(struct media_video_slot *slot,
                                         const uint32_t **pixels,
                                         uint32_t *width, uint32_t *height) {
  struct capyos_image img;
  uint32_t cw, ch, col, row, ox, oy, dw, dh, y, x;
  if (capyos_image_decode(slot->raw_bytes, slot->len, &img) != 0 ||
      slot->sb_cols == 0u || slot->sb_rows == 0u) {
    slot->state = -1;
    return 0;
  }
  cw = img.width / slot->sb_cols;
  ch = img.height / slot->sb_rows;
  if (cw == 0u || ch == 0u) {
    slot->state = -1;
    return 0;
  }
  col = slot->cur_frame_idx % slot->sb_cols;
  row = (slot->cur_frame_idx / slot->sb_cols) % slot->sb_rows;
  ox = col * cw;
  oy = row * ch;
  dw = cw <= MEDIA_SB_CELL_MAX_W ? cw : MEDIA_SB_CELL_MAX_W;
  dh = ch <= MEDIA_SB_CELL_MAX_H ? ch : MEDIA_SB_CELL_MAX_H;
  for (y = 0u; y < dh; ++y) {
    uint32_t sy = oy + (uint32_t)(((uint64_t)y * (uint64_t)ch) / (uint64_t)dh);
    const uint32_t *srow = img.pixels + (size_t)sy * (size_t)img.width;
    uint32_t *drow = g_sb_frame + (size_t)y * (size_t)dw;
    for (x = 0u; x < dw; ++x) {
      uint32_t sx = ox + (uint32_t)(((uint64_t)x * (uint64_t)cw) / (uint64_t)dw);
      drow[x] = srow[sx];
    }
  }
  *pixels = g_sb_frame;
  *width = dw;
  *height = dh;
  return 1;
}
#endif
#endif /* CAPYOS_HAVE_CAPYCODECS_VIDEO */

int browser_media_register_storyboard(const char *key_url,
                                      const char *sprite_url, uint32_t cols,
                                      uint32_t rows, uint32_t count,
                                      uint32_t interval_ms) {
#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
  struct media_video_slot *vs;
  size_t klen, slen;
  if (!key_url || !sprite_url || cols == 0u || rows == 0u || cols > 16u ||
      rows > 16u)
    return -1;
  klen = media_strlen(key_url);
  slen = media_strlen(sprite_url);
  if (klen == 0u || klen >= BROWSER_NAVIGATION_URL_MAX || slen == 0u ||
      slen >= BROWSER_NAVIGATION_URL_MAX)
    return -1;
  vs = media_vid_slot(key_url);
  if (!vs) return -1;
  media_copy(vs->url, sizeof(vs->url), key_url, klen);
  media_copy(vs->sprite_url, sizeof(vs->sprite_url), sprite_url, slen);
  vs->is_storyboard = 1;
  vs->sb_cols = cols;
  vs->sb_rows = rows;
  if (count == 0u || count > cols * rows) count = cols * rows;
  vs->frame_count = count;
  vs->cur_frame_idx = 0u;
  vs->frame_delay_ms = media_clamp_delay_ms(interval_ms > 0u ? interval_ms : 2000u);
  vs->duration_sec = (uint32_t)(((uint64_t)count * vs->frame_delay_ms) / 1000u);
  vs->state = 0;
  return 0;
#else
  (void)key_url; (void)sprite_url; (void)cols; (void)rows; (void)count;
  (void)interval_ms;
  return -1;
#endif
}

int browser_media_resolve_video(void *ctx, const char *src, size_t src_len,
                                size_t dom_node, uint32_t media_flags,
                                const uint32_t **pixels, uint32_t *width,
                                uint32_t *height, int *playing,
                                uint32_t *frame_idx, uint32_t *frame_count) {
#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
  char url[BROWSER_NAVIGATION_URL_MAX];
  struct media_video_slot *slot;
  (void)ctx; (void)dom_node; (void)media_flags;
  if (!src || src_len == 0u || src_len >= sizeof(url) ||
      !pixels || !width || !height)
    return 0;
  media_copy(url, sizeof(url), src, src_len);
  slot = media_vid_slot(url);
  if (!slot || slot->state != 1) return 0;
  if (slot->is_storyboard) {
#ifdef CAPYOS_HAVE_CAPYCODECS_IMAGE
    if (!media_resolve_storyboard_cell(slot, pixels, width, height)) return 0;
#else
    slot->state = -1;
    return 0;
#endif
  } else {
    if (!slot->has_cur_frame || !slot->cur_frame.pixels) return 0;
    *pixels = slot->cur_frame.pixels;
    *width = slot->cur_frame.width;
    *height = slot->cur_frame.height;
  }
  if (playing) *playing = slot->playing;
  if (frame_idx) *frame_idx = slot->cur_frame_idx;
  if (frame_count) *frame_count = slot->frame_count;
  return 1;
#else
  (void)ctx; (void)src; (void)src_len; (void)dom_node; (void)media_flags;
  (void)pixels; (void)width; (void)height; (void)playing; (void)frame_idx;
  (void)frame_count;
  return 0;
#endif
}

void browser_media_get_video_stats(int *muted, uint32_t *elapsed_sec,
                                   uint32_t *duration_sec) {
  if (muted) *muted = 0;
  if (elapsed_sec) *elapsed_sec = 0u;
  if (duration_sec) *duration_sec = 0u;
#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
  {
    size_t i;
    for (i = 0u; i < MEDIA_VIDEO_MAX; ++i) {
      if (g_media_videos[i].state == 1) {
        if (muted) *muted = g_media_videos[i].muted;
        if (elapsed_sec) *elapsed_sec = g_media_videos[i].elapsed_sec;
        if (duration_sec) *duration_sec = g_media_videos[i].duration_sec;
        return;
      }
    }
  }
#endif
}

int browser_media_step_playback(uint64_t now_ms) {
#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
  size_t i;
  int advanced = 0;
  for (i = 0u; i < MEDIA_VIDEO_MAX; ++i) {
    struct media_video_slot *s = &g_media_videos[i];
    if (s->state != 1 || !s->playing || s->frame_count <= 1u) continue;
    if (now_ms < s->last_step_ms) {
      s->last_step_ms = now_ms;
      continue;
    }
    if ((now_ms - s->last_step_ms) < (uint64_t)s->frame_delay_ms) continue;
    if (s->is_storyboard) {
      s->cur_frame_idx = (s->cur_frame_idx + 1u) % s->frame_count;
      s->last_step_ms = now_ms;
      media_update_elapsed(s);
      advanced = 1;
    } else if (s->session) {
      struct capyos_video_frame vf;
      if (capyos_video_session_next_frame(s->session, &vf) != 0) {
        if (capyos_video_session_seek(s->session, 0u) != 0 ||
            capyos_video_session_next_frame(s->session, &vf) != 0) {
          s->playing = 0;
          media_audio_stop_hw();
          continue;
        }
        if (!s->muted && s->audio_state == 1) media_audio_sync_slot(s);
      }
      s->cur_frame = vf;
      s->has_cur_frame = 1;
      s->cur_frame_idx = vf.frame_index;
      if (vf.delay_ms >= 20u)
        s->frame_delay_ms = media_clamp_delay_ms(vf.delay_ms);
      s->last_step_ms = now_ms;
      media_update_elapsed(s);
      advanced = 1;
    }
  }
  return advanced;
#else
  (void)now_ms;
  return 0;
#endif
}

int browser_media_click_video(const struct capy_dl *dl, int32_t mouse_x,
                              int32_t mouse_y, int32_t page_y,
                              int32_t scroll_y, uint32_t cell_w,
                              uint32_t cell_h) {
#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
  size_t i;
  if (!dl || cell_w == 0u || cell_h == 0u) return 0;
  for (i = 0u; i < dl->node_count; ++i) {
    const struct capy_dl_node *nd = &dl->nodes[i];
    int64_t x0, y0, w, h;
    if (nd->kind != CAPY_DL_VIDEO || nd->url_len == 0u ||
        nd->url_off > dl->string_len ||
        nd->url_len > dl->string_len - nd->url_off)
      continue;
    x0 = (int64_t)nd->x * (int64_t)cell_w;
    y0 = (int64_t)page_y + (int64_t)nd->y * (int64_t)cell_h - (int64_t)scroll_y;
    w = (int64_t)(nd->width > 0 ? nd->width : 32) * (int64_t)cell_w;
    h = (int64_t)(nd->height > 0 ? nd->height : 12) * (int64_t)cell_h;
    if ((int64_t)mouse_x >= x0 && (int64_t)mouse_x < x0 + w &&
        (int64_t)mouse_y >= y0 && (int64_t)mouse_y < y0 + h) {
      char url[BROWSER_NAVIGATION_URL_MAX];
      struct media_video_slot *vs;
      if (nd->url_len >= sizeof(url)) return 0;
      media_copy(url, sizeof(url), dl->strings + nd->url_off, nd->url_len);
      vs = media_vid_slot(url);
      if (!vs) return 0;
      vs->playing = !vs->playing;
      media_audio_sync_slot(vs);
      return 1;
    }
  }
#else
  (void)dl; (void)mouse_x; (void)mouse_y; (void)page_y; (void)scroll_y;
  (void)cell_w; (void)cell_h;
#endif
  return 0;
}

int browser_media_click_video_px(const struct capy_dl_px *dl,
                                 const struct capy_dl_px_node *nd,
                                 int32_t px, int32_t py, uint64_t now_ms) {
#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
  char url[BROWSER_NAVIGATION_URL_MAX];
  struct media_video_slot *vs;
  int32_t bar_h, by, track_x, track_w;
  if (!dl || !nd || nd->kind != CAPY_DL_PX_VIDEO || nd->url_len == 0u ||
      nd->url_len >= sizeof(url) || nd->url_off > dl->string_len ||
      nd->url_len > dl->string_len - nd->url_off)
    return 0;
  media_copy(url, sizeof(url), dl->strings + nd->url_off, nd->url_len);
  vs = media_vid_slot(url);
  if (!vs) return 0;
  bar_h = (nd->h >= 40) ? 36 : 0;
  by = nd->y + (nd->h - bar_h);
  track_x = nd->x + 78;
  track_w = nd->w - 190;
  if (bar_h > 0 && py >= by) {
    if (px >= nd->x + nd->w - 102) {
      vs->muted = !vs->muted;
      media_audio_sync_slot(vs);
      return 1;
    }
    if (track_w > 20 && px >= track_x && px < track_x + track_w &&
        vs->frame_count > 1u) {
      uint32_t target = (uint32_t)((((int64_t)(px - track_x)) *
                                    (int64_t)vs->frame_count) / track_w);
      if (target >= vs->frame_count) target = vs->frame_count - 1u;
      if (!vs->is_storyboard && vs->session) {
        struct capyos_video_frame vf;
        if (capyos_video_session_seek(vs->session, target) == 0 &&
            capyos_video_session_next_frame(vs->session, &vf) == 0) {
          vs->cur_frame = vf;
          vs->has_cur_frame = 1;
          vs->cur_frame_idx = vf.frame_index;
        }
      } else {
        vs->cur_frame_idx = target;
      }
      vs->last_step_ms = now_ms;
      media_update_elapsed(vs);
      return 1;
    }
  }
  vs->playing = !vs->playing;
  vs->last_step_ms = now_ms;
  media_audio_sync_slot(vs);
  return 1;
#else
  (void)dl; (void)nd; (void)px; (void)py; (void)now_ms;
  return 0;
#endif
}

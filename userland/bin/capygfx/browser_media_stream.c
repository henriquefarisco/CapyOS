/* Streaming H.264/MP4 video sessions, AAC audio & player UI. */
#include "browser_media_internal.h"

#if !MEDIA_HOST_BUILD
#include <capylibc/capylibc.h>
#endif

static browser_media_mse_get_fn g_mse_get_fn;

void browser_media_set_mse_provider(browser_media_mse_get_fn fn) {
  g_mse_get_fn = fn;
}

#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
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
  s->audio_url[0] = '\0';
  s->len = 0u;
  s->total_size = 0u;
  s->next_offset = 0u;
  s->supports_range = 0;
  s->range_done = 0;
  s->is_mse = 0;
  s->audio_len = 0u;
  s->wav_len = 0u;
  s->audio_state = 0;
  s->state = 0;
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

static int media_stream_fetch_range(const struct browser_media_env *env,
                                    const char *url, uint8_t *dst, size_t cap,
                                    const char *range_hdr, size_t *out_len) {
  char cur[BROWSER_NAVIGATION_URL_MAX];
  char next[BROWSER_NAVIGATION_URL_MAX];
  int hop;
  *out_len = 0u;
  if (!env || !url || !url[0] || !dst || cap == 0u) return 0;
  media_copy(cur, sizeof(cur), url, media_strlen(url));
  for (hop = 0; hop <= 5; ++hop) {
    struct browser_fetch_header hdrs[1];
    int hcnt = 0;
    struct media_stream_sink sk;
    int rc, st;
    if (!browser_fetch_subresource_allowed_ex(env->fetch, env->page_secure,
                                              HTTP_CSP_MEDIA_SRC, cur))
      return 0;
    if (range_hdr && range_hdr[0]) {
      hdrs[0].name = "Range";
      hdrs[0].value = range_hdr;
      hcnt = 1;
    }
    sk.dst = dst;
    sk.cap = cap;
    sk.len = 0u;
    rc = browser_fetch_stream(env->fetch, cur, hcnt ? hdrs : NULL, hcnt, NULL,
                              media_stream_write, &sk, env->scratch_resp);
    if ((rc < 0 || env->scratch_resp->status_code == 416 ||
         env->scratch_resp->status_code == 501) &&
        hcnt > 0) {
      sk.len = 0u;
      rc = browser_fetch_stream(env->fetch, cur, NULL, 0, NULL,
                                media_stream_write, &sk, env->scratch_resp);
    }
    if (rc < 0) return 0;
    st = env->scratch_resp->status_code;
    if (st == 301 || st == 302 || st == 303 || st == 307 || st == 308) {
      const char *loc = env->scratch_resp->location[0]
                            ? env->scratch_resp->location
                            : media_header(env->scratch_resp, "Location");
      if (!loc || !loc[0] || hop == 5) return 0;
      if (browser_navigation_resolve_redirect(cur, loc, next, sizeof(next)) < 0)
        return 0;
      if (media_prefix_ci(cur, "https://") && !media_prefix_ci(next, "https://"))
        return 0;
      media_copy(cur, sizeof(cur), next, media_strlen(next));
      continue;
    }
    if (st < 200 || st >= 300 || sk.len == 0u) return 0;
    *out_len = sk.len;
    return 1;
  }
  return 0;
}

static int media_parse_content_range(const char *hdr, size_t *total_out) {
  const char *p = hdr;
  size_t total = 0u;
  int any = 0;
  if (total_out) *total_out = 0u;
  if (!hdr) return 0;
  while (*p && *p != '/') p++;
  if (*p != '/') return 0;
  p++;
  if (*p == '*') return 0;
  while (*p >= '0' && *p <= '9') {
    total = total * 10u + (size_t)(*p - '0');
    any = 1;
    p++;
  }
  if (!any) return 0;
  if (total_out) *total_out = total;
  return 1;
}

static void media_format_range_span(size_t start, size_t end, char *out,
                                    size_t cap) {
  static const char pfx[] = "bytes=";
  size_t pos = 0u, i = 0u;
  char digits[24];
  int n = 0;
  if (!out || cap == 0u) return;
  while (pfx[i] && pos + 1u < cap) out[pos++] = pfx[i++];
  if (start == 0u) digits[n++] = '0';
  else while (start > 0u && n < (int)sizeof(digits)) {
    digits[n++] = (char)('0' + (start % 10u));
    start /= 10u;
  }
  while (n > 0 && pos + 1u < cap) out[pos++] = digits[--n];
  if (pos + 1u < cap) out[pos++] = '-';
  if (end == 0u) digits[n++] = '0';
  else while (end > 0u && n < (int)sizeof(digits)) {
    digits[n++] = (char)('0' + (end % 10u));
    end /= 10u;
  }
  while (n > 0 && pos + 1u < cap) out[pos++] = digits[--n];
  out[pos] = '\0';
}

static void media_format_range_hdr(size_t max_bytes, char *out, size_t cap) {
  media_format_range_span(0u, max_bytes > 0u ? (max_bytes - 1u) : 0u, out, cap);
}

static int media_open_slot_session(struct media_video_slot *slot,
                                   uint64_t now_ms, uint32_t seek_to) {
  struct capyos_video_info info;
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
  if (seek_to > 0u && seek_to < slot->frame_count)
    (void)capyos_video_session_seek(slot->session, seek_to);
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
  media_update_elapsed(slot);
  slot->last_step_ms = now_ms;
  slot->state = 1;
  return 1;
}

int media_fetch_video_url(const struct browser_media_env *env,
                          const char *src, size_t slen) {
  char url[BROWSER_NAVIGATION_URL_MAX];
  char range_hdr[48];
  struct media_video_slot *slot;
  const char *ct;
  if (!src || slen == 0u || slen >= sizeof(url)) return 0;
  media_copy(url, sizeof(url), src, slen);
  slot = media_vid_slot(url);
  if (!slot || (slot->url[0] != '\0' && slot->state != 0)) return 0;
  media_copy(slot->url, sizeof(slot->url), url, slen);

  /* Generic MediaSource buffer: blob:capy-mse/<id> (zero network request). */
  if (media_prefix_ci(url, "blob:capy-mse/")) {
    const uint8_t *mse_bytes = NULL;
    size_t mse_len = 0u, i;
    char mime[64];
    slot->is_mse = 1;
    slot->range_done = 1;
    slot->state = -1;
    if (!g_mse_get_fn ||
        !g_mse_get_fn(url, &mse_bytes, &mse_len, mime, sizeof(mime)) ||
        !mse_bytes || mse_len == 0u)
      return 0;
    if (!slot->raw_bytes)
      slot->raw_bytes = (uint8_t *)media_lazy_alloc(MEDIA_VIDEO_BYTES_MAX);
    if (!slot->raw_bytes) return 0;
    if (mse_len > MEDIA_VIDEO_BYTES_MAX) mse_len = MEDIA_VIDEO_BYTES_MAX;
    for (i = 0u; i < mse_len; ++i) slot->raw_bytes[i] = mse_bytes[i];
    slot->len = mse_len;
    slot->total_size = mse_len;
    slot->next_offset = mse_len;
    if (!media_open_slot_session(slot, env->now_ms, 0u)) return 0;
    slot->audio_state = 0;
    return 1;
  }

  if (!browser_fetch_subresource_allowed(env->page_secure, url)) {
    slot->state = -1;
    return 0;
  }
  slot->state = -1;
  if (!slot->raw_bytes)
    slot->raw_bytes = (uint8_t *)media_lazy_alloc(MEDIA_VIDEO_BYTES_MAX);
  if (!slot->raw_bytes) return 0;
  media_format_range_hdr(MEDIA_VIDEO_CHUNK_BYTES, range_hdr, sizeof(range_hdr));
  if (!media_stream_fetch_range(env, url, slot->raw_bytes,
                                MEDIA_VIDEO_BYTES_MAX, range_hdr,
                                &slot->len))
    return 0;
  ct = media_header(env->scratch_resp, "Content-Type");
  if (!page_budget_add_bytes(env->budget, slot->len)) return 0;
  if (!media_is_video_ct(ct)) return 0;
  slot->next_offset = slot->len;
  {
    const char *cr = media_header(env->scratch_resp, "Content-Range");
    size_t total = 0u;
    if (env->scratch_resp->status_code == 206 && cr &&
        media_parse_content_range(cr, &total) && total > slot->len) {
      slot->supports_range = 1;
      slot->total_size = total;
      slot->range_done = 0;
    } else {
      slot->supports_range = 0;
      slot->total_size = slot->len;
      slot->range_done = 1;
    }
  }
  if (!media_open_slot_session(slot, env->now_ms, 0u)) return 0;
  slot->elapsed_sec = 0u;
  return 1;
}

int media_has_stream_pending(void) {
  size_t i;
  for (i = 0u; i < MEDIA_VIDEO_MAX; ++i) {
    struct media_video_slot *s = &g_media_videos[i];
    if (s->state != 1) continue;
    if (s->supports_range && !s->range_done &&
        s->next_offset < s->total_size && s->len < MEDIA_VIDEO_BYTES_MAX)
      return 1;
    if (s->is_mse && g_mse_get_fn) {
      const uint8_t *b = NULL;
      size_t blen = 0u;
      if (g_mse_get_fn(s->url, &b, &blen, NULL, 0u) && blen > s->len &&
          s->len < MEDIA_VIDEO_BYTES_MAX)
        return 1;
    }
  }
  return 0;
}

int media_step_stream_slots(const struct browser_media_env *env) {
  size_t i;
  for (i = 0u; i < MEDIA_VIDEO_MAX; ++i) {
    struct media_video_slot *s = &g_media_videos[i];
    if (s->state != 1 || !s->raw_bytes) continue;
    if (s->is_mse && g_mse_get_fn) {
      const uint8_t *b = NULL;
      size_t blen = 0u, k;
      if (g_mse_get_fn(s->url, &b, &blen, NULL, 0u) && b && blen > s->len &&
          s->len < MEDIA_VIDEO_BYTES_MAX) {
        size_t cap = blen < MEDIA_VIDEO_BYTES_MAX ? blen : MEDIA_VIDEO_BYTES_MAX;
        uint32_t cur = s->cur_frame_idx;
        for (k = s->len; k < cap; ++k) s->raw_bytes[k] = b[k];
        s->len = cap;
        s->total_size = cap;
        s->next_offset = cap;
        (void)media_open_slot_session(s, env->now_ms, cur);
        if (s->audio_state == -1 && s->audio_url[0] == '\0') s->audio_state = 0;
        return 1;
      }
    }
    if (s->supports_range && !s->range_done &&
        s->next_offset < s->total_size && s->len < MEDIA_VIDEO_BYTES_MAX) {
      char range_hdr[48];
      size_t room = MEDIA_VIDEO_BYTES_MAX - s->len;
      size_t chunk = MEDIA_VIDEO_CHUNK_BYTES;
      size_t got = 0u;
      if (chunk > room) chunk = room;
      if (s->next_offset + chunk > s->total_size)
        chunk = s->total_size - s->next_offset;
      media_format_range_span(s->next_offset, s->next_offset + chunk - 1u,
                              range_hdr, sizeof(range_hdr));
      if (media_stream_fetch_range(env, s->url, s->raw_bytes + s->len, room,
                                   range_hdr, &got) &&
          got > 0u) {
        uint32_t cur = s->cur_frame_idx;
        s->len += got;
        s->next_offset += got;
        if (s->next_offset >= s->total_size || s->len >= MEDIA_VIDEO_BYTES_MAX)
          s->range_done = 1;
        (void)media_open_slot_session(s, env->now_ms, cur);
        if (s->audio_state == -1 && s->audio_url[0] == '\0') s->audio_state = 0;
        return 1;
      }
      s->range_done = 1;
    }
  }
  return 0;
}

int media_fetch_audio_url(const struct browser_media_env *env,
                          struct media_video_slot *slot) {
#ifdef CAPYOS_HAVE_CAPYCODECS_AAC
  const char *ct;
  const uint8_t *src_bytes;
  size_t src_len;
  if (!slot || slot->state != 1 || slot->audio_state != 0) return 0;
  slot->audio_state = -1;
  if (!slot->wav_buf)
    slot->wav_buf = (uint8_t *)media_lazy_alloc(MEDIA_WAV_BYTES_MAX);
  if (!g_aac_dec)
    g_aac_dec = (struct capy_aac_dec *)media_lazy_alloc(sizeof(*g_aac_dec));
  if (!slot->wav_buf || !g_aac_dec) return 0;

  if (slot->audio_url[0] != '\0') {
    char range_hdr[48];
    if (!browser_fetch_subresource_allowed(env->page_secure, slot->audio_url))
      return 0;
    if (!slot->audio_raw)
      slot->audio_raw = (uint8_t *)media_lazy_alloc(MEDIA_AUDIO_BYTES_MAX);
    if (!slot->audio_raw) return 0;
    media_format_range_hdr(MEDIA_AUDIO_BYTES_MAX, range_hdr, sizeof(range_hdr));
    if (!media_stream_fetch_range(env, slot->audio_url, slot->audio_raw,
                                  MEDIA_AUDIO_BYTES_MAX, range_hdr,
                                  &slot->audio_len))
      return 0;
    ct = media_header(env->scratch_resp, "Content-Type");
    if (!media_is_audio_ct(ct)) return 0;
    src_bytes = slot->audio_raw;
    src_len = slot->audio_len;
  } else {
    /* Muxed MP4: extract embedded AAC-LC audio track directly. */
    if (!slot->raw_bytes || slot->len < 64u) return 0;
    src_bytes = slot->raw_bytes;
    src_len = slot->len;
  }
  if (capy_aac_decode_mp4_to_wav(g_aac_dec, src_bytes, src_len,
                                 slot->wav_buf, MEDIA_WAV_BYTES_MAX,
                                 &slot->wav_len, 120u) != CAPY_AAC_OK ||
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

#endif /* CAPYOS_HAVE_CAPYCODECS_VIDEO */

int browser_media_resolve_video(void *ctx, const char *src, size_t src_len,
                                size_t dom_node, uint32_t media_flags,
                                const uint32_t **pixels, uint32_t *width,
                                uint32_t *height, int *playing,
                                uint32_t *frame_idx, uint32_t *frame_count) {
static browser_media_mse_get_fn g_mse_get_fn;

void browser_media_set_mse_provider(browser_media_mse_get_fn fn) {
  g_mse_get_fn = fn;
}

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
  if (!slot->has_cur_frame || !slot->cur_frame.pixels) return 0;
  *pixels = slot->cur_frame.pixels;
  *width = slot->cur_frame.width;
  *height = slot->cur_frame.height;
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
static browser_media_mse_get_fn g_mse_get_fn;

void browser_media_set_mse_provider(browser_media_mse_get_fn fn) {
  g_mse_get_fn = fn;
}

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
static browser_media_mse_get_fn g_mse_get_fn;

void browser_media_set_mse_provider(browser_media_mse_get_fn fn) {
  g_mse_get_fn = fn;
}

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
    if (s->session) {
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
static browser_media_mse_get_fn g_mse_get_fn;

void browser_media_set_mse_provider(browser_media_mse_get_fn fn) {
  g_mse_get_fn = fn;
}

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
static browser_media_mse_get_fn g_mse_get_fn;

void browser_media_set_mse_provider(browser_media_mse_get_fn fn) {
  g_mse_get_fn = fn;
}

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
      if (vs->session) {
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

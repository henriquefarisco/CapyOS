/* Streaming H.264/MP4 video sessions, continuous PCM ring, A/V sync & Range 206. */
#include "browser_media_internal.h"
#if defined(CAPYOS_HAVE_CAPYCODECS_FLAC) || defined(CAPYOS_HAVE_CAPYCODECS_WEBM_VORBIS)
#include "browser_media_audio.h"
#endif

#if !MEDIA_HOST_BUILD
#include <capylibc/capylibc.h>
#endif

static browser_media_mse_get_fn g_mse_get_fn;
static browser_media_pcm_sink_fn g_pcm_sink_fn;
static void *g_pcm_sink_ctx;

void browser_media_set_mse_provider(browser_media_mse_get_fn fn) {
  g_mse_get_fn = fn;
}

void browser_media_set_pcm_sink(browser_media_pcm_sink_fn fn, void *ctx) {
  g_pcm_sink_fn = fn;
  g_pcm_sink_ctx = ctx;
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
  (void)total_received; (void)content_length;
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

/* ---- Continuous PCM Ring Buffer (zero 2 MiB / 11 s cap) ----------------- */

static void media_pcm_ensure(struct media_video_slot *s) {
  if (!s) return;
  if (!s->pcm_ring) {
    s->pcm_ring = (int16_t *)media_lazy_alloc(
        (size_t)MEDIA_PCM_RING_FRAMES * 2u * sizeof(int16_t));
  }
  if (s->pcm_sample_rate == 0u) s->pcm_sample_rate = 48000u;
  if (s->pcm_channels == 0u) s->pcm_channels = 2u;
}

static void media_pcm_flush(struct media_video_slot *s) {
  if (!s) return;
  s->pcm_head = 0u;
  s->pcm_tail = 0u;
  s->pcm_buffered = 0u;
}

static uint32_t media_pcm_write(struct media_video_slot *s, const int16_t *pcm,
                                uint32_t frames) {
  uint32_t i, ch, wrote = 0u;
  if (!s || !pcm || frames == 0u) return 0u;
  media_pcm_ensure(s);
  if (!s->pcm_ring) return 0u;
  ch = (s->pcm_channels == 1u) ? 1u : 2u;
  for (i = 0u; i < frames; ++i) {
    if (s->pcm_buffered >= MEDIA_PCM_RING_FRAMES) {
      s->pcm_overruns += (uint64_t)(frames - i);
      break;
    }
    s->pcm_ring[s->pcm_tail * 2u] = pcm[i * ch];
    s->pcm_ring[s->pcm_tail * 2u + 1u] = (ch == 2u) ? pcm[i * ch + 1u] : pcm[i];
    s->pcm_tail = (s->pcm_tail + 1u) % MEDIA_PCM_RING_FRAMES;
    s->pcm_buffered++;
    s->pcm_frames_written++;
    wrote++;
  }
  return wrote;
}

static uint32_t media_pcm_drain_to_sink(struct media_video_slot *s,
                                        uint32_t max_frames) {
  int16_t chunk[256u * 2u];
  uint32_t drained = 0u;
  if (!s || !s->playing || !s->pcm_ring) return 0u;
  while (drained < max_frames) {
    uint32_t want = max_frames - drained;
    uint32_t i, take;
    if (want > 256u) want = 256u;
    take = want;
    if (take > s->pcm_buffered) {
      s->pcm_underruns += (uint64_t)(take - s->pcm_buffered);
      take = s->pcm_buffered;
    }
    for (i = 0u; i < take; ++i) {
      if (s->muted) {
        chunk[i * 2u] = 0;
        chunk[i * 2u + 1u] = 0;
      } else {
        chunk[i * 2u] = s->pcm_ring[s->pcm_head * 2u];
        chunk[i * 2u + 1u] = s->pcm_ring[s->pcm_head * 2u + 1u];
      }
      s->pcm_head = (s->pcm_head + 1u) % MEDIA_PCM_RING_FRAMES;
      s->pcm_buffered--;
      s->pcm_frames_consumed++;
    }
    for (; i < want; ++i) { chunk[i * 2u] = 0; chunk[i * 2u + 1u] = 0; }
    if (g_pcm_sink_fn) {
      (void)g_pcm_sink_fn(chunk, want, s->pcm_sample_rate, 2u, s->muted, 0,
                          g_pcm_sink_ctx);
    }
    drained += want;
    if (take == 0u) break;
  }
  if (s->pcm_sample_rate > 0u)
    s->audio_clock_ms = (s->pcm_frames_consumed * 1000u) / s->pcm_sample_rate;
  return drained;
}

/* Feed next decoded WAV PCM slice into the ring buffer continuously. */
static void media_feed_pcm_from_wav(struct media_video_slot *s,
                                    uint32_t frames_needed) {
  uint32_t bytes_per_frame, data_off = 44u, avail, frames, off, i;
  int16_t tmp[512];
  if (!s || !s->wav_buf || s->wav_len <= 44u) return;
  if (s->pcm_sample_rate == 0u) {
    s->pcm_sample_rate = (uint32_t)s->wav_buf[24] |
                         ((uint32_t)s->wav_buf[25] << 8u) |
                         ((uint32_t)s->wav_buf[26] << 16u) |
                         ((uint32_t)s->wav_buf[27] << 24u);
    if (s->pcm_sample_rate == 0u) s->pcm_sample_rate = 48000u;
  }
  if (s->pcm_channels == 0u) {
    uint16_t ch = (uint16_t)s->wav_buf[22] | ((uint16_t)s->wav_buf[23] << 8u);
    s->pcm_channels = (ch == 1u) ? 1u : 2u;
  }
  bytes_per_frame = s->pcm_channels * 2u;
  if (s->pcm_read_offset < data_off) s->pcm_read_offset = data_off;
  if (s->pcm_read_offset >= s->wav_len) return;
  avail = (uint32_t)(s->wav_len - s->pcm_read_offset) / bytes_per_frame;
  frames = (frames_needed < avail) ? frames_needed : avail;
  while (frames > 0u && s->pcm_buffered < MEDIA_PCM_RING_FRAMES) {
    uint32_t batch = frames > (512u / s->pcm_channels) ? (512u / s->pcm_channels) : frames;
    uint32_t room = MEDIA_PCM_RING_FRAMES - s->pcm_buffered;
    if (batch > room) batch = room;
    off = s->pcm_read_offset;
    for (i = 0u; i < batch * s->pcm_channels; ++i) {
      uint16_t lo = s->wav_buf[off + i * 2u];
      uint16_t hi = s->wav_buf[off + i * 2u + 1u];
      tmp[i] = (int16_t)(lo | (hi << 8u));
    }
    if (media_pcm_write(s, tmp, batch) == 0u) break;
    s->pcm_read_offset += batch * bytes_per_frame;
    frames -= batch;
  }
}

void media_audio_sync_slot(const void *slot_ptr) {
#if !MEDIA_HOST_BUILD
  const struct media_video_slot *s = (const struct media_video_slot *)slot_ptr;
  if (!s) return;
  if (g_pcm_sink_fn) {
    /* Continuous PCM ring sink active — notify mute/pause; fall back if < 0. */
    if (g_pcm_sink_fn(NULL, 0u, s->pcm_sample_rate ? s->pcm_sample_rate : 48000u,
                      2u, s->muted, !s->playing, g_pcm_sink_ctx) >= 0)
      return;
  }
  /* Legacy fallback capped safely below kernel 2 MiB WAV limit. */
  if (s->playing && !s->muted && s->audio_state == 1 && s->wav_buf &&
      s->wav_len > 44u && s->wav_len <= (1536u * 1024u)) {
    (void)capy_audio_play_wav(s->wav_buf, s->wav_len,
                              CAPY_BROWSER_AUDIO_APP_ID);
  } else {
    media_audio_stop_hw();
  }
#else
  (void)slot_ptr;
#endif
}

static uint64_t media_frame_pts_ms(const struct media_video_slot *s, uint32_t idx) {
  if (s->fps_num > 0u && s->fps_den > 0u)
    return ((uint64_t)idx * (uint64_t)s->fps_den * 1000u) / (uint64_t)s->fps_num;
  return (uint64_t)idx * (uint64_t)(s->frame_delay_ms ? s->frame_delay_ms : 66u);
}

static void media_update_elapsed(struct media_video_slot *s) {
  s->video_clock_ms = media_frame_pts_ms(s, s->cur_frame_idx);
  s->elapsed_sec = (uint32_t)(s->video_clock_ms / 1000u);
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
  if (s->session) { capyos_video_session_close(s->session); s->session = NULL; }
  s->url[0] = '\0'; s->audio_url[0] = '\0'; s->etag[0] = '\0';
  s->etag_strong = 0; s->range_retries = 0u; s->range_resumes = 0u;
  s->range_restarts = 0u; s->range_errors = 0u;
  s->len = 0u; s->total_size = 0u; s->next_offset = 0u;
  s->supports_range = 0; s->range_done = 0; s->is_mse = 0;
  s->audio_len = 0u; s->wav_len = 0u; s->audio_state = 0; s->state = 0;
  s->pcm_head = 0u; s->pcm_tail = 0u; s->pcm_buffered = 0u;
  s->pcm_sample_rate = 48000u; s->pcm_channels = 2u; s->pcm_read_offset = 0u;
  s->pcm_frames_written = 0u; s->pcm_frames_consumed = 0u;
  s->pcm_underruns = 0u; s->pcm_overruns = 0u;
  s->play_origin_ms = 0u; s->audio_clock_ms = 0u; s->video_clock_ms = 0u;
  s->last_av_drift_ms = 0; s->frames_presented = 0u; s->frames_dropped = 0u;
  s->seek_keyframe = 0u;
  s->fps_num = 0u; s->fps_den = 0u; s->frame_count = 0u; s->cur_frame_idx = 0u;
  s->frame_delay_ms = 66u; s->last_step_ms = 0u; s->duration_sec = 0u;
  s->elapsed_sec = 0u; s->playing = 0; s->muted = 0; s->has_cur_frame = 0;
}

static void media_save_etag(struct media_video_slot *s, const char *etag) {
  if (!s) return;
  if (!etag || !etag[0]) { s->etag[0] = '\0'; s->etag_strong = 0; return; }
  if (etag[0] == 'W' && etag[1] == '/') {
    s->etag_strong = 0;
    s->etag[0] = '\0';
    return; /* weak ETag cannot guard byte-range resume per RFC 9110 */
  }
  media_copy(s->etag, sizeof(s->etag), etag, media_strlen(etag));
  s->etag_strong = 1;
}

static int media_parse_content_range_ex(const char *hdr, size_t *start_out,
                                        size_t *end_out, size_t *total_out) {
  const char *p = hdr;
  size_t s = 0u, e = 0u, t = 0u;
  int any = 0;
  if (start_out) *start_out = 0u;
  if (end_out) *end_out = 0u;
  if (total_out) *total_out = 0u;
  if (!hdr) return 0;
  while (*p && !(*p >= '0' && *p <= '9')) p++;
  if (!*p) return 0;
  while (*p >= '0' && *p <= '9') { s = s * 10u + (size_t)(*p++ - '0'); any = 1; }
  if (!any || *p++ != '-') return 0;
  any = 0;
  while (*p >= '0' && *p <= '9') { e = e * 10u + (size_t)(*p++ - '0'); any = 1; }
  if (!any || *p++ != '/') return 0;
  if (*p == '*') return 0;
  any = 0;
  while (*p >= '0' && *p <= '9') { t = t * 10u + (size_t)(*p++ - '0'); any = 1; }
  if (!any || e < s || t <= e) return 0;
  if (start_out) *start_out = s;
  if (end_out) *end_out = e;
  if (total_out) *total_out = t;
  return 1;
}

static int media_stream_fetch_range(const struct browser_media_env *env,
                                    const char *url, uint8_t *dst, size_t cap,
                                    const char *range_hdr, const char *if_range,
                                    size_t *out_len) {
  char cur[BROWSER_NAVIGATION_URL_MAX];
  char next[BROWSER_NAVIGATION_URL_MAX];
  int hop;
  *out_len = 0u;
  if (!env || !url || !url[0] || !dst || cap == 0u) return 0;
  media_copy(cur, sizeof(cur), url, media_strlen(url));
  for (hop = 0; hop <= 5; ++hop) {
    struct browser_fetch_header hdrs[2];
    int hcnt = 0, rc, st;
    struct media_stream_sink sk;
    if (!browser_fetch_subresource_allowed_ex(env->fetch, env->page_secure,
                                              HTTP_CSP_MEDIA_SRC, cur))
      return 0;
    if (range_hdr && range_hdr[0]) {
      hdrs[hcnt].name = "Range";
      hdrs[hcnt].value = range_hdr;
      hcnt++;
      if (if_range && if_range[0]) {
        hdrs[hcnt].name = "If-Range";
        hdrs[hcnt].value = if_range;
        hcnt++;
      }
    }
    sk.dst = dst; sk.cap = cap; sk.len = 0u;
    rc = browser_fetch_stream(env->fetch, cur, hcnt ? hdrs : NULL, hcnt, NULL,
                              media_stream_write, &sk, env->scratch_resp);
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
    if (st == 416) { *out_len = 0u; return -416; }
    if (st < 200 || st >= 300 || sk.len == 0u) return 0;
    *out_len = sk.len;
    return st;
  }
  return 0;
}

static void media_fmt_u(size_t v, char *out, size_t cap, size_t *pos) {
  char digits[24];
  int n = 0;
  if (v == 0u) digits[n++] = '0';
  else while (v > 0u && n < (int)sizeof(digits)) {
    digits[n++] = (char)('0' + (v % 10u));
    v /= 10u;
  }
  while (n > 0 && *pos + 1u < cap) out[(*pos)++] = digits[--n];
}

static void media_format_range_span(size_t start, size_t end, char *out,
                                    size_t cap) {
  static const char pfx[] = "bytes=";
  size_t pos = 0u, i = 0u;
  if (!out || cap == 0u) return;
  while (pfx[i] && pos + 1u < cap) out[pos++] = pfx[i++];
  media_fmt_u(start, out, cap, &pos);
  if (pos + 1u < cap) out[pos++] = '-';
  media_fmt_u(end, out, cap, &pos);
  out[pos] = '\0';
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
  slot->seek_keyframe = slot->cur_frame_idx;
  if (slot->cur_frame.delay_ms >= 20u)
    slot->frame_delay_ms = media_clamp_delay_ms(slot->cur_frame.delay_ms);
  media_update_elapsed(slot);
  slot->play_origin_ms = now_ms - slot->video_clock_ms;
  slot->last_step_ms = now_ms;
  slot->state = 1;
  return 1;
}

int media_fetch_video_url(const struct browser_media_env *env,
                          const char *src, size_t slen, uint32_t media_flags) {
  char url[BROWSER_NAVIGATION_URL_MAX];
  char range_hdr[48];
  struct media_video_slot *slot;
  const char *ct, *etag;
  int st;
  if (!src || slen == 0u || slen >= sizeof(url)) return 0;
  media_copy(url, sizeof(url), src, slen);
  slot = media_vid_slot(url);
  if (!slot || (slot->url[0] != '\0' && slot->state != 0)) return 0;
  if (slot->url[0] == '\0') {
    slot->playing = (media_flags & CAPY_DL_MEDIA_AUTOPLAY) ? 1 : 0;
    slot->muted = (media_flags & CAPY_DL_MEDIA_MUTED) ? 1 : 0;
  }
  media_copy(slot->url, sizeof(slot->url), url, slen);

  if (media_prefix_ci(url, "blob:capy-mse/")) {
    const uint8_t *mse_bytes = NULL;
    size_t mse_len = 0u, i;
    char mime[64];
    slot->is_mse = 1; slot->range_done = 1; slot->state = 0;
    if (!g_mse_get_fn ||
        !g_mse_get_fn(url, &mse_bytes, &mse_len, mime, sizeof(mime)) ||
        !mse_bytes || mse_len == 0u)
      return 0;
    slot->state = -1;
    if (!slot->raw_bytes)
      slot->raw_bytes = (uint8_t *)media_lazy_alloc(MEDIA_VIDEO_BYTES_MAX);
    if (!slot->raw_bytes) return 0;
    if (mse_len > MEDIA_VIDEO_BYTES_MAX) {
      slot->state = -2; /* explicit quota error — never silently truncate */
      return 0;
    }
    for (i = 0u; i < mse_len; ++i) slot->raw_bytes[i] = mse_bytes[i];
    slot->len = mse_len; slot->total_size = mse_len; slot->next_offset = mse_len;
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
  media_format_range_span(0u, MEDIA_VIDEO_CHUNK_BYTES - 1u, range_hdr, sizeof(range_hdr));
  st = media_stream_fetch_range(env, url, slot->raw_bytes,
                                MEDIA_VIDEO_BYTES_MAX, range_hdr, NULL, &slot->len);
  if (st <= 0) {
    slot->range_errors++;
    return 0;
  }
  ct = media_header(env->scratch_resp, "Content-Type");
  if (!page_budget_add_bytes(env->budget, slot->len)) {
    slot->state = -2;
    return 0;
  }
  if (!media_is_video_ct(ct)) return 0;
  etag = media_header(env->scratch_resp, "ETag");
  media_save_etag(slot, etag);
  slot->next_offset = slot->len;
  {
    const char *cr = media_header(env->scratch_resp, "Content-Range");
    size_t rstart = 0u, rend = 0u, total = 0u;
    if (st == 206 && cr &&
        media_parse_content_range_ex(cr, &rstart, &rend, &total) &&
        rstart == 0u && total > slot->len) {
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
      if (g_mse_get_fn(s->url, &b, &blen, NULL, 0u) && b && blen > s->len) {
        if (blen > MEDIA_VIDEO_BYTES_MAX) { s->state = -2; return 0; }
        uint32_t cur = s->cur_frame_idx;
        for (k = s->len; k < blen; ++k) s->raw_bytes[k] = b[k];
        s->len = blen; s->total_size = blen; s->next_offset = blen;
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
      size_t got = 0u, rstart = 0u, rend = 0u, rtotal = 0u;
      int st;
      if (chunk > room) chunk = room;
      if (s->next_offset + chunk > s->total_size)
        chunk = s->total_size - s->next_offset;
      media_format_range_span(s->next_offset, s->next_offset + chunk - 1u,
                              range_hdr, sizeof(range_hdr));
      st = media_stream_fetch_range(env, s->url, s->raw_bytes + s->len, room,
                                    range_hdr, s->etag_strong ? s->etag : NULL,
                                    &got);
      if (st == 206 && got > 0u) {
        const char *cr = media_header(env->scratch_resp, "Content-Range");
        if (cr && media_parse_content_range_ex(cr, &rstart, &rend, &rtotal) &&
            rstart == s->next_offset && rtotal == s->total_size) {
          uint32_t cur = s->cur_frame_idx;
          s->len += got; s->next_offset += got;
          s->range_retries = 0u; s->range_resumes++;
          if (s->next_offset >= s->total_size || s->len >= MEDIA_VIDEO_BYTES_MAX)
            s->range_done = 1;
          (void)media_open_slot_session(s, env->now_ms, cur);
          if (s->audio_state == -1 && s->audio_url[0] == '\0') s->audio_state = 0;
          return 1;
        }
        /* Validator/range mismatch: reject partial append and fail cleanly. */
        s->range_errors++;
        s->range_done = 1;
        return 0;
      }
      if (st == 200) {
        /* Server ignored If-Range/Range and restarted stream from 0. */
        size_t full_got = 0u;
        s->range_restarts++;
        s->len = 0u; s->next_offset = 0u;
        if (media_stream_fetch_range(env, s->url, s->raw_bytes,
                                     MEDIA_VIDEO_BYTES_MAX, NULL, NULL,
                                     &full_got) == 200 && full_got > 0u) {
          s->len = full_got; s->total_size = full_got;
          s->next_offset = full_got; s->range_done = 1;
          (void)media_open_slot_session(s, env->now_ms, 0u);
          return 1;
        }
        s->range_errors++; s->range_done = 1;
        return 0;
      }
      if (st == -416) {
        s->range_errors++; s->range_done = 1;
        return 0;
      }
      s->range_retries++;
      if (s->range_retries >= MEDIA_RANGE_MAX_RETRIES) {
        s->range_errors++; s->range_done = 1;
      }
    }
  }
  return 0;
}

int media_fetch_audio_url(const struct browser_media_env *env, struct media_video_slot *slot) {
#if defined(CAPYOS_HAVE_CAPYCODECS_AAC) || defined(CAPYOS_HAVE_CAPYCODECS_FLAC) || defined(CAPYOS_HAVE_CAPYCODECS_WEBM_VORBIS)
  const uint8_t *src_bytes; size_t src_len; int decoded = 0;
  if (!slot || slot->state != 1 || slot->audio_state != 0) return 0;
  slot->audio_state = -1;
  if (!slot->wav_buf) slot->wav_buf = (uint8_t *)media_lazy_alloc(MEDIA_WAV_BYTES_MAX);
  if (!slot->wav_buf) return 0;
  if (slot->audio_url[0] != '\0') {
    char range_hdr[48];
    if (!browser_fetch_subresource_allowed(env->page_secure, slot->audio_url)) return 0;
    if (!slot->audio_raw) slot->audio_raw = (uint8_t *)media_lazy_alloc(MEDIA_AUDIO_BYTES_MAX);
    if (!slot->audio_raw) return 0;
    media_format_range_span(0u, MEDIA_AUDIO_BYTES_MAX - 1u, range_hdr, sizeof(range_hdr));
    if (media_stream_fetch_range(env, slot->audio_url, slot->audio_raw, MEDIA_AUDIO_BYTES_MAX,
                                 range_hdr, NULL, &slot->audio_len) <= 0) return 0;
    if (!media_is_audio_ct(media_header(env->scratch_resp, "Content-Type"))) return 0;
    src_bytes = slot->audio_raw; src_len = slot->audio_len;
  } else {
    if (!slot->raw_bytes || slot->len < 64u) return 0;
    src_bytes = slot->raw_bytes; src_len = slot->len;
  }
#if defined(CAPYOS_HAVE_CAPYCODECS_FLAC) || defined(CAPYOS_HAVE_CAPYCODECS_WEBM_VORBIS)
  decoded = browser_media_audio_decode_to_wav(src_bytes, src_len, slot->wav_buf,
                                              MEDIA_WAV_BYTES_MAX, &slot->wav_len);
  if (decoded < 0) return 0;
#endif
#ifdef CAPYOS_HAVE_CAPYCODECS_AAC
  if (decoded == 0) {
    if (!g_aac_dec) g_aac_dec = (struct capy_aac_dec *)media_lazy_alloc(sizeof(*g_aac_dec));
    if (!g_aac_dec || capy_aac_decode_mp4_to_wav(g_aac_dec, src_bytes, src_len, slot->wav_buf,
                                                 MEDIA_WAV_BYTES_MAX, &slot->wav_len, 120u) != CAPY_AAC_OK) return 0;
    decoded = 1;
  }
#endif
  if (decoded <= 0 || slot->wav_len <= 44u) return 0;
  slot->pcm_read_offset = 44u; slot->pcm_sample_rate = 0u; slot->pcm_channels = 0u;
  media_pcm_flush(slot); media_feed_pcm_from_wav(slot, MEDIA_PCM_RING_FRAMES / 2u);
  slot->audio_state = 1;
  if (slot->playing && !slot->muted) media_audio_sync_slot(slot);
  return 1;
#else
  (void)env; (void)slot; return 0;
#endif
}
#endif /* CAPYOS_HAVE_CAPYCODECS_VIDEO */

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
  if (!slot || slot->state != 1 || !slot->has_cur_frame || !slot->cur_frame.pixels)
    return 0;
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
#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
  for (size_t i = 0u; i < MEDIA_VIDEO_MAX; ++i) {
    if (g_media_videos[i].state == 1) {
      if (muted) *muted = g_media_videos[i].muted;
      if (elapsed_sec) *elapsed_sec = g_media_videos[i].elapsed_sec;
      if (duration_sec) *duration_sec = g_media_videos[i].duration_sec;
      return;
    }
  }
#endif
}

void browser_media_get_av_metrics(struct browser_media_av_metrics *out) {
  if (!out) return;
  out->audio_clock_ms = 0u; out->video_clock_ms = 0u; out->av_drift_ms = 0;
  out->frames_presented = 0u; out->frames_dropped = 0u;
  out->underruns = 0u; out->overruns = 0u;
  out->pcm_frames_written = 0u; out->pcm_frames_consumed = 0u;
  out->pcm_bytes_total = 0u; out->seek_keyframe = 0u;
  out->range_resumes = 0u; out->range_restarts = 0u; out->range_errors = 0u;
  out->active = 0;
#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
  for (size_t i = 0u; i < MEDIA_VIDEO_MAX; ++i) {
    const struct media_video_slot *s = &g_media_videos[i];
    if (s->state == 1) {
      out->audio_clock_ms = s->audio_clock_ms;
      out->video_clock_ms = s->video_clock_ms;
      out->av_drift_ms = s->last_av_drift_ms;
      out->frames_presented = s->frames_presented;
      out->frames_dropped = s->frames_dropped;
      out->underruns = s->pcm_underruns;
      out->overruns = s->pcm_overruns;
      out->pcm_frames_written = s->pcm_frames_written;
      out->pcm_frames_consumed = s->pcm_frames_consumed;
      out->pcm_bytes_total = s->pcm_frames_consumed * 4u;
      out->seek_keyframe = s->seek_keyframe;
      out->range_resumes = s->range_resumes;
      out->range_restarts = s->range_restarts;
      out->range_errors = s->range_errors;
      out->active = 1;
      return;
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
    uint64_t master_ms, dt_ms;
    int catchup = 0;
    if (s->state != 1 || !s->playing) continue;
    if (now_ms < s->last_step_ms) { s->last_step_ms = now_ms; continue; }
    dt_ms = now_ms - s->last_step_ms;

    /* Pump continuous PCM ring buffer without 2 MiB / 11 s cap. */
    if (s->audio_state == 1 && s->pcm_sample_rate > 0u && dt_ms > 0u) {
      uint32_t need = (uint32_t)((dt_ms * s->pcm_sample_rate) / 1000u);
      if (need > 0u) {
        if (s->pcm_buffered < MEDIA_PCM_RING_FRAMES / 2u)
          media_feed_pcm_from_wav(s, need + 1024u);
        (void)media_pcm_drain_to_sink(s, need);
      }
    }

    if (s->frame_count <= 1u || !s->session) continue;
    /* Master clock: audio clock when audio track active, else monotonic ms. */
    master_ms = (s->audio_state == 1 && s->pcm_frames_consumed > 0u)
                    ? s->audio_clock_ms
                    : (now_ms >= s->play_origin_ms ? (now_ms - s->play_origin_ms) : 0u);
    s->video_clock_ms = media_frame_pts_ms(s, s->cur_frame_idx);
    s->last_av_drift_ms = (int64_t)s->video_clock_ms - (int64_t)master_ms;

    /* Hold frame if early relative to master clock. */
    if (master_ms + 5u < media_frame_pts_ms(s, s->cur_frame_idx + 1u)) {
      if (dt_ms < (uint64_t)s->frame_delay_ms) continue;
    }

    while (catchup++ < 4) {
      struct capyos_video_frame vf;
      uint64_t next_pts;
      if (capyos_video_session_next_frame(s->session, &vf) != 0) {
        if (capyos_video_session_seek(s->session, 0u) != 0 ||
            capyos_video_session_next_frame(s->session, &vf) != 0) {
          s->playing = 0;
          media_audio_stop_hw();
          break;
        }
        s->pcm_read_offset = 44u;
        s->pcm_frames_consumed = 0u;
        s->audio_clock_ms = 0u;
        s->play_origin_ms = now_ms;
        media_pcm_flush(s);
        if (!s->muted && s->audio_state == 1) media_audio_sync_slot(s);
      }
      s->cur_frame = vf;
      s->has_cur_frame = 1;
      s->cur_frame_idx = vf.frame_index;
      if (vf.delay_ms >= 20u)
        s->frame_delay_ms = media_clamp_delay_ms(vf.delay_ms);
      next_pts = media_frame_pts_ms(s, s->cur_frame_idx);
      s->video_clock_ms = next_pts;
      s->last_av_drift_ms = (int64_t)next_pts - (int64_t)master_ms;
      if (master_ms > next_pts + 40u && catchup < 4) {
        s->frames_dropped++; /* drop late frame to restore A/V sync */
        continue;
      }
      s->frames_presented++;
      break;
    }
    s->last_step_ms = now_ms;
    media_update_elapsed(s);
    advanced = 1;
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
      if (vs->session) {
        struct capyos_video_frame vf;
        if (capyos_video_session_seek(vs->session, target) == 0 &&
            capyos_video_session_next_frame(vs->session, &vf) == 0) {
          vs->cur_frame = vf;
          vs->has_cur_frame = 1;
          vs->cur_frame_idx = vf.frame_index;
          vs->seek_keyframe = vf.frame_index;
        }
      } else {
        vs->cur_frame_idx = target;
        vs->seek_keyframe = target;
      }
      /* Reset PCM ring & A/V clock to landed keyframe timestamp. */
      media_pcm_flush(vs);
      media_update_elapsed(vs);
      vs->play_origin_ms = now_ms - vs->video_clock_ms;
      if (vs->pcm_sample_rate > 0u) {
        uint64_t kf_frames = (vs->video_clock_ms * vs->pcm_sample_rate) / 1000u;
        vs->pcm_frames_consumed = kf_frames;
        vs->audio_clock_ms = vs->video_clock_ms;
        vs->pcm_read_offset = 44u + (uint32_t)(kf_frames * vs->pcm_channels * 2u);
      }
      vs->last_step_ms = now_ms;
      return 1;
    }
  }
  vs->playing = !vs->playing;
  vs->play_origin_ms = now_ms - vs->video_clock_ms;
  vs->last_step_ms = now_ms;
  media_audio_sync_slot(vs);
  return 1;
#else
  (void)dl; (void)nd; (void)px; (void)py; (void)now_ms;
  return 0;
#endif
}

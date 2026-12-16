/* Production progressive rich-media cache and video playback state (.bss). */
#include "browser_media.h"

#include "browser_navigation.h"

#ifdef CAPYOS_HAVE_CAPYCODECS_IMAGE
#include "browser_image.h"
#endif
#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
#include "browser_video.h"
#endif

#define MEDIA_IMAGE_MAX 24u
#define MEDIA_IMAGE_BYTES_MAX (256u * 1024u)
#define MEDIA_VIDEO_MAX 2u
#define MEDIA_VIDEO_BYTES_MAX (4u * 1024u * 1024u)
#define MEDIA_CSS_URL_MAX 4u
#define MEDIA_SB_CELL_MAX_W 320u
#define MEDIA_SB_CELL_MAX_H 240u

#ifdef CAPYOS_HAVE_CAPYCODECS_IMAGE
struct media_image_slot {
  char url[BROWSER_NAVIGATION_URL_MAX];
  uint8_t bytes[MEDIA_IMAGE_BYTES_MAX];
  size_t len;
  int state; /* 0 empty, 1 encoded bytes ready, -1 failed/miss */
};
static struct media_image_slot g_media_images[MEDIA_IMAGE_MAX];
#endif

#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
struct media_video_slot {
  char url[BROWSER_NAVIGATION_URL_MAX];
  char sprite_url[BROWSER_NAVIGATION_URL_MAX];
  uint8_t bytes[MEDIA_VIDEO_BYTES_MAX];
  size_t len;
  int state; /* 0 empty, 1 probed ready, -1 failed/miss */
  int is_storyboard;
  uint32_t sb_cols;
  uint32_t sb_rows;
  uint32_t frame_count;
  uint32_t cur_frame;
  uint32_t frame_delay_ticks;
  long last_step_tick;
  int playing;
};
static struct media_video_slot g_media_videos[MEDIA_VIDEO_MAX];
#ifdef CAPYOS_HAVE_CAPYCODECS_IMAGE
static uint32_t g_sb_frame[MEDIA_SB_CELL_MAX_W * MEDIA_SB_CELL_MAX_H];
#endif
#endif

static int g_media_enabled;
static size_t g_prefetch_cursor;
static size_t g_poster_cursor;

static char media_lower(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static size_t media_strlen(const char *s) {
  size_t n = 0u;
  if (!s) return 0u;
  while (s[n]) n++;
  return n;
}

static int media_eq(const char *a, const char *b) {
  size_t i = 0u;
  if (!a || !b) return 0;
  while (a[i] && b[i] && a[i] == b[i]) i++;
  return a[i] == '\0' && b[i] == '\0';
}

static int media_prefix_ci(const char *s, const char *pfx) {
  size_t i = 0u;
  if (!s || !pfx) return 0;
  while (pfx[i]) {
    if (!s[i] || media_lower(s[i]) != media_lower(pfx[i])) return 0;
    i++;
  }
  return 1;
}

static void media_copy(char *dst, size_t cap, const char *src, size_t len) {
  size_t i;
  if (!dst || cap == 0u) return;
  for (i = 0u; i < len && i + 1u < cap; ++i) dst[i] = src[i];
  dst[i] = '\0';
}

static const char *media_header(const struct http_response *r, const char *nm) {
  uint32_t i;
  if (!r || !nm) return NULL;
  for (i = 0u; i < r->header_count && i < HTTP_MAX_HEADERS; ++i) {
    size_t j = 0u;
    while (r->headers[i].name[j] && nm[j] &&
           media_lower(r->headers[i].name[j]) == media_lower(nm[j])) {
      j++;
    }
    if (r->headers[i].name[j] == '\0' && nm[j] == '\0')
      return r->headers[i].value;
  }
  return NULL;
}

static int media_type_is(const char *ct, const char *want) {
  size_t i = 0u;
  if (!ct || ct[0] == '\0') return 1;
  while (want[i]) {
    if (!ct[i] || media_lower(ct[i]) != media_lower(want[i])) return 0;
    i++;
  }
  return ct[i] == '\0' || ct[i] == ';' || ct[i] == ' ' || ct[i] == '\t';
}

static int media_is_image_ct(const char *ct) {
  return media_type_is(ct, "image/png") || media_type_is(ct, "image/jpeg") ||
         media_type_is(ct, "image/jpg") || media_type_is(ct, "image/bmp") ||
         media_type_is(ct, "image/gif") || media_type_is(ct, "image/x-icon") ||
         media_type_is(ct, "image/vnd.microsoft.icon");
}

static int media_is_video_ct(const char *ct) {
  return media_type_is(ct, "video/mp4") || media_type_is(ct, "video/webm") ||
         media_type_is(ct, "video/h264") ||
         media_type_is(ct, "video/x-msvideo") || media_type_is(ct, "video/avi") ||
         media_type_is(ct, "video/x-motion-jpeg") ||
         media_type_is(ct, "image/gif") || media_type_is(ct, "video/y4m") ||
         media_type_is(ct, "application/octet-stream");
}

#ifdef CAPYOS_HAVE_CAPYCODECS_IMAGE
static struct media_image_slot *media_img_slot(const char *url) {
  size_t i;
  struct media_image_slot *empty = NULL;
  for (i = 0u; i < MEDIA_IMAGE_MAX; ++i) {
    if (g_media_images[i].state != 0 && media_eq(g_media_images[i].url, url))
      return &g_media_images[i];
    if (!empty && g_media_images[i].state == 0) empty = &g_media_images[i];
  }
  return empty;
}
#endif

#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
static struct media_video_slot *media_vid_slot(const char *url) {
  size_t i;
  struct media_video_slot *empty = NULL;
  for (i = 0u; i < MEDIA_VIDEO_MAX; ++i) {
    if (g_media_videos[i].url[0] != '\0' && media_eq(g_media_videos[i].url, url))
      return &g_media_videos[i];
    if (!empty && g_media_videos[i].url[0] == '\0') empty = &g_media_videos[i];
  }
  return empty;
}

static uint32_t media_parse_u32_param(const char *s, const char *key) {
  size_t klen = media_strlen(key);
  size_t i = 0u;
  uint32_t v = 0u;
  if (!s || klen == 0u) return 0u;
  while (s[i]) {
    if ((i == 0u || s[i - 1u] == ';') && media_prefix_ci(s + i, key)) {
      size_t p = i + klen;
      while (s[p] >= '0' && s[p] <= '9') {
        if (v < 100000000u) v = v * 10u + (uint32_t)(s[p] - '0');
        p++;
      }
      return v;
    }
    i++;
  }
  return 0u;
}

static uint32_t media_ms_to_ticks(uint32_t ms) {
  uint32_t ticks;
  if (ms < 20u) return 2u;
  ticks = (ms + 9u) / 10u;
  if (ticks < 2u) ticks = 2u;
  if (ticks > 500u) ticks = 500u;
  return ticks;
}

/* Parse "data:capy-storyboard;cols=C;rows=R;count=N;ms=M;url=https://..." */
static int media_parse_storyboard_uri(const char *uri,
                                      struct media_video_slot *slot) {
  size_t i = 0u;
  const char *u = NULL;
  uint32_t cols, rows, count, ms;
  size_t ulen;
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
  if (!u || u[0] == '\0' || cols == 0u || rows == 0u || cols > 16u ||
      rows > 16u)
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
  slot->frame_delay_ticks = media_ms_to_ticks(ms);
  return 1;
}

static void media_seed_video_states(const struct capy_dl *dl,
                                    const struct capy_dom_doc *dom) {
  size_t n;
  if (!dl) return;
  for (n = 0u; n < dl->node_count; ++n) {
    const struct capy_dl_node *nd = &dl->nodes[n];
    struct media_video_slot *vs;
    char url[BROWSER_NAVIGATION_URL_MAX];
    int want_play;
    if (nd->kind != CAPY_DL_VIDEO || nd->url_len == 0u ||
        nd->url_len >= sizeof(url) || nd->url_off > dl->string_len ||
        nd->url_len > dl->string_len - nd->url_off)
      continue;
    media_copy(url, sizeof(url), dl->strings + nd->url_off, nd->url_len);
    vs = media_vid_slot(url);
    if (!vs) continue;
    if (vs->url[0] == '\0') {
      media_copy(vs->url, sizeof(vs->url), url, nd->url_len);
    }
    want_play = (nd->media_flags & CAPY_DL_MEDIA_AUTOPLAY) ? 1 : 0;
    if (dom && nd->dom_node != CAPY_DOM_NONE && nd->dom_node < dom->node_count) {
      size_t soff = 0u, slen = 0u;
      const struct capy_dom_node *dn = &dom->nodes[nd->dom_node];
      if (capy_dom_find_attr(dom, dn, "data-capy-state", &soff, &slen)) {
        want_play = (slen == 7u && dom->strings[soff] == 'p' &&
                     dom->strings[soff + 1] == 'l')
                        ? 1
                        : 0;
      }
    }
    vs->playing = want_play;
  }
}
#endif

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
  vs->cur_frame = 0u;
  vs->frame_delay_ticks = media_ms_to_ticks(interval_ms > 0u ? interval_ms : 2000u);
  vs->state = 0;
  return 0;
#else
  (void)key_url;
  (void)sprite_url;
  (void)cols;
  (void)rows;
  (void)count;
  (void)interval_ms;
  return -1;
#endif
}

void browser_media_reset(const struct capy_dl *dl, const struct capy_dom_doc *dom,
                         int compatibility_mode) {
  size_t i;
#ifdef CAPYOS_HAVE_CAPYCODECS_IMAGE
  for (i = 0u; i < MEDIA_IMAGE_MAX; ++i) {
    g_media_images[i].url[0] = '\0';
    g_media_images[i].len = 0u;
    g_media_images[i].state = 0;
  }
#else
  (void)i;
#endif
#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
  for (i = 0u; i < MEDIA_VIDEO_MAX; ++i) {
    g_media_videos[i].url[0] = '\0';
    g_media_videos[i].sprite_url[0] = '\0';
    g_media_videos[i].len = 0u;
    g_media_videos[i].state = 0;
    g_media_videos[i].is_storyboard = 0;
    g_media_videos[i].sb_cols = 0u;
    g_media_videos[i].sb_rows = 0u;
    g_media_videos[i].frame_count = 0u;
    g_media_videos[i].cur_frame = 0u;
    g_media_videos[i].frame_delay_ticks = 6u;
    g_media_videos[i].last_step_tick = 0L;
    g_media_videos[i].playing = 0;
  }
  media_seed_video_states(dl, dom);
#else
  (void)dl;
  (void)dom;
#endif
  g_prefetch_cursor = 0u;
  g_poster_cursor = 0u;
  g_media_enabled = compatibility_mode ? 0 : 1;
}

void browser_media_fetch_css(const struct browser_media_env *env,
                             const struct browser_resources *res,
                             char *css_buf, size_t max_css, size_t *css_len,
                             int compatibility_mode) {
  size_t i;
  if (!env || !res || !css_buf || !css_len || compatibility_mode) return;
  for (i = 0u; i < res->stylesheet_count && i < MEDIA_CSS_URL_MAX; ++i) {
    const char *url = res->stylesheet_urls[i];
    const char *ct;
    int rc;
    size_t k;
    size_t room;
    if (!page_budget_check_time(env->budget, env->now_ticks)) break;
    if (!browser_fetch_subresource_allowed(env->page_secure, url)) continue;
    rc = browser_fetch_get(env->fetch, url, env->scratch_resp, env->now_ticks);
    ct = media_header(env->scratch_resp, "Content-Type");
    if (rc < 0 || env->scratch_resp->status_code < 200 ||
        env->scratch_resp->status_code >= 300 || !media_type_is(ct, "text/css") ||
        !page_budget_add_bytes(env->budget, env->scratch_resp->body_len))
      continue;
    room = max_css - *css_len;
    if (room < 2u) break;
    for (k = 0u; k < env->scratch_resp->body_len && *css_len + 1u < max_css; ++k)
      css_buf[(*css_len)++] = (char)env->scratch_resp->body[k];
    if (*css_len < max_css) css_buf[(*css_len)++] = '\n';
  }
}

static int media_fetch_image_url(const struct browser_media_env *env,
                                 const char *src, size_t slen) {
#ifdef CAPYOS_HAVE_CAPYCODECS_IMAGE
  char url[BROWSER_NAVIGATION_URL_MAX];
  struct media_image_slot *slot;
  const char *ct;
  int rc;
  size_t i;
  if (!src || slen == 0u || slen >= sizeof(url)) return 0;
  if (media_prefix_ci(src, "data:image/")) return 0;
  media_copy(url, sizeof(url), src, slen);
  if (!browser_fetch_subresource_allowed(env->page_secure, url)) return 0;
  slot = media_img_slot(url);
  if (!slot || slot->state != 0) return 0;
  media_copy(slot->url, sizeof(slot->url), url, slen);
  slot->state = -1;
  rc = browser_fetch_get(env->fetch, url, env->scratch_resp, env->now_ticks);
  ct = media_header(env->scratch_resp, "Content-Type");
  if (rc < 0 || env->scratch_resp->status_code < 200 ||
      env->scratch_resp->status_code >= 300 || !media_is_image_ct(ct) ||
      env->scratch_resp->body_len > sizeof(slot->bytes) ||
      !page_budget_add_bytes(env->budget, env->scratch_resp->body_len))
    return 0;
  for (i = 0u; i < env->scratch_resp->body_len; ++i)
    slot->bytes[i] = env->scratch_resp->body[i];
  slot->len = env->scratch_resp->body_len;
  slot->state = 1;
  return 1;
#else
  (void)env;
  (void)src;
  (void)slen;
  return 0;
#endif
}

static int media_fetch_video_url(const struct browser_media_env *env,
                                 const char *src, size_t slen) {
#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
  char url[BROWSER_NAVIGATION_URL_MAX];
  struct media_video_slot *slot;
  const char *fetch_url;
  const char *ct;
  int rc;
  size_t i;
  if (!src || slen == 0u || slen >= sizeof(url)) return 0;
  media_copy(url, sizeof(url), src, slen);
  slot = media_vid_slot(url);
  if (!slot) return 0;
  if (slot->url[0] != '\0' && slot->state != 0) return 0;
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
  rc = browser_fetch_get(env->fetch, fetch_url, env->scratch_resp, env->now_ticks);
  ct = media_header(env->scratch_resp, "Content-Type");
  if (rc < 0 || env->scratch_resp->status_code < 200 ||
      env->scratch_resp->status_code >= 300 ||
      env->scratch_resp->body_len == 0u ||
      env->scratch_resp->body_len > sizeof(slot->bytes) ||
      !page_budget_add_bytes(env->budget, env->scratch_resp->body_len))
    return 0;
  if (slot->is_storyboard) {
#ifdef CAPYOS_HAVE_CAPYCODECS_IMAGE
    struct capyos_image img;
    if (!media_is_image_ct(ct)) return 0;
    for (i = 0u; i < env->scratch_resp->body_len; ++i)
      slot->bytes[i] = env->scratch_resp->body[i];
    slot->len = env->scratch_resp->body_len;
    if (capyos_image_decode(slot->bytes, slot->len, &img) != 0 ||
        img.width < slot->sb_cols || img.height < slot->sb_rows)
      return 0;
    slot->cur_frame = 0u;
    slot->last_step_tick = env->now_ticks;
    slot->state = 1;
    return 1;
#else
    return 0;
#endif
  }
  if (!media_is_video_ct(ct)) return 0;
  for (i = 0u; i < env->scratch_resp->body_len; ++i)
    slot->bytes[i] = env->scratch_resp->body[i];
  slot->len = env->scratch_resp->body_len;
  {
    struct capyos_video_info info;
    if (capyos_video_probe(slot->bytes, slot->len, &info) != 0) return 0;
    slot->frame_count = info.frame_count > 0u ? info.frame_count : 1u;
    if (info.fps_num > 0u && info.fps_den > 0u) {
      uint64_t ms =
          ((uint64_t)info.fps_den * 1000u) / (uint64_t)info.fps_num;
      slot->frame_delay_ticks = media_ms_to_ticks((uint32_t)ms);
    }
    slot->cur_frame = 0u;
    slot->last_step_tick = env->now_ticks;
    slot->state = 1;
  }
  return 1;
#else
  (void)env;
  (void)src;
  (void)slen;
  return 0;
#endif
}

int browser_media_has_pending(const struct capy_dl *dl) {
  if (!dl || !g_media_enabled) return 0;
  return g_prefetch_cursor < dl->node_count || g_poster_cursor < dl->node_count;
}

int browser_media_prefetch_step(const struct browser_media_env *env,
                                const struct capy_dl *dl,
                                int compatibility_mode) {
  if (!env || !dl || compatibility_mode || !g_media_enabled) return 0;
  if (!page_budget_check_time(env->budget, env->now_ticks)) return 0;
  while (g_prefetch_cursor < dl->node_count) {
    const struct capy_dl_node *nd = &dl->nodes[g_prefetch_cursor++];
    if (nd->kind == CAPY_DL_IMAGE && nd->url_len > 0u &&
        nd->url_off <= dl->string_len &&
        nd->url_len <= dl->string_len - nd->url_off) {
      if (media_fetch_image_url(env, dl->strings + nd->url_off, nd->url_len))
        return 1;
    } else if (nd->kind == CAPY_DL_VIDEO && nd->url_len > 0u &&
               nd->url_off <= dl->string_len &&
               nd->url_len <= dl->string_len - nd->url_off) {
      if (media_fetch_video_url(env, dl->strings + nd->url_off, nd->url_len))
        return 1;
    }
  }
  while (g_poster_cursor < dl->node_count) {
    const struct capy_dl_node *nd = &dl->nodes[g_poster_cursor++];
    if (nd->kind == CAPY_DL_VIDEO && nd->poster_len > 0u &&
        nd->poster_off <= dl->string_len &&
        nd->poster_len <= dl->string_len - nd->poster_off) {
      if (media_fetch_image_url(env, dl->strings + nd->poster_off,
                                nd->poster_len))
        return 1;
    }
  }
  return 0;
}

int browser_media_any_image_ready(void) {
  size_t i;
#ifdef CAPYOS_HAVE_CAPYCODECS_IMAGE
  for (i = 0u; i < MEDIA_IMAGE_MAX; ++i)
    if (g_media_images[i].state == 1) return 1;
#endif
#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
  for (i = 0u; i < MEDIA_VIDEO_MAX; ++i)
    if (g_media_videos[i].state == 1) return 1;
#endif
  (void)i;
  return 0;
}

int browser_media_resolve_image(void *ctx, const char *src, size_t src_len,
                                const uint32_t **pixels, uint32_t *width,
                                uint32_t *height) {
#ifdef CAPYOS_HAVE_CAPYCODECS_IMAGE
  int page_secure = ctx ? *(const int *)ctx : 0;
  struct capyos_image image;
  char url[BROWSER_NAVIGATION_URL_MAX];
  struct media_image_slot *slot;
  if (!g_media_enabled || !src || src_len == 0u || !pixels || !width || !height)
    return 0;
  if (src_len >= 11u && media_prefix_ci(src, "data:image/")) {
    if (capyos_image_decode_data_uri(src, src_len, &image) != 0) return 0;
    *pixels = image.pixels;
    *width = image.width;
    *height = image.height;
    return 1;
  }
  if (src_len >= sizeof(url)) return 0;
  media_copy(url, sizeof(url), src, src_len);
  if (!browser_fetch_subresource_allowed(page_secure, url)) return 0;
  slot = media_img_slot(url);
  if (!slot || slot->state != 1) return 0;
  if (capyos_image_decode(slot->bytes, slot->len, &image) != 0) {
    slot->state = -1;
    return 0;
  }
  *pixels = image.pixels;
  *width = image.width;
  *height = image.height;
  return 1;
#else
  (void)ctx;
  (void)src;
  (void)src_len;
  (void)pixels;
  (void)width;
  (void)height;
  return 0;
#endif
}

#if defined(CAPYOS_HAVE_CAPYCODECS_VIDEO) && defined(CAPYOS_HAVE_CAPYCODECS_IMAGE)
static int media_resolve_storyboard_cell(struct media_video_slot *slot,
                                         const uint32_t **pixels,
                                         uint32_t *width, uint32_t *height) {
  struct capyos_image img;
  uint32_t cw, ch, col, row, ox, oy, dw, dh, y, x;
  if (capyos_image_decode(slot->bytes, slot->len, &img) != 0 ||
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
  col = slot->cur_frame % slot->sb_cols;
  row = (slot->cur_frame / slot->sb_cols) % slot->sb_rows;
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

int browser_media_resolve_video(void *ctx, const char *src, size_t src_len,
                                size_t dom_node, uint32_t media_flags,
                                const uint32_t **pixels, uint32_t *width,
                                uint32_t *height, int *playing,
                                uint32_t *frame_idx, uint32_t *frame_count) {
#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
  char url[BROWSER_NAVIGATION_URL_MAX];
  struct media_video_slot *slot;
  struct capyos_video_frame vf;
  (void)ctx;
  (void)dom_node;
  (void)media_flags;
  if (!g_media_enabled || !src || src_len == 0u || src_len >= sizeof(url) ||
      !pixels || !width || !height)
    return 0;
  media_copy(url, sizeof(url), src, src_len);
  slot = media_vid_slot(url);
  if (!slot || slot->state != 1) return 0;
  if (slot->is_storyboard) {
#ifdef CAPYOS_HAVE_CAPYCODECS_IMAGE
    if (!media_resolve_storyboard_cell(slot, pixels, width, height)) return 0;
    if (playing) *playing = slot->playing;
    if (frame_idx) *frame_idx = slot->cur_frame;
    if (frame_count) *frame_count = slot->frame_count;
    return 1;
#else
    slot->state = -1;
    return 0;
#endif
  }
  if (capyos_video_decode_frame(slot->bytes, slot->len, slot->cur_frame,
                                &vf) != 0) {
    slot->state = -1;
    return 0;
  }
  if (vf.delay_ms >= 20u) {
    slot->frame_delay_ticks = media_ms_to_ticks(vf.delay_ms);
  }
  *pixels = vf.pixels;
  *width = vf.width;
  *height = vf.height;
  if (playing) *playing = slot->playing;
  if (frame_idx) *frame_idx = slot->cur_frame;
  if (frame_count) *frame_count = slot->frame_count;
  return 1;
#else
  (void)ctx;
  (void)src;
  (void)src_len;
  (void)dom_node;
  (void)media_flags;
  (void)pixels;
  (void)width;
  (void)height;
  (void)playing;
  (void)frame_idx;
  (void)frame_count;
  return 0;
#endif
}

int browser_media_step_playback(long now_ticks) {
#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
  size_t i;
  int advanced = 0;
  if (!g_media_enabled) return 0;
  for (i = 0u; i < MEDIA_VIDEO_MAX; ++i) {
    struct media_video_slot *s = &g_media_videos[i];
    if (s->state == 1 && s->playing && s->frame_count > 1u &&
        (now_ticks - s->last_step_tick) >= (long)s->frame_delay_ticks) {
      s->cur_frame = (s->cur_frame + 1u) % s->frame_count;
      s->last_step_tick = now_ticks;
      advanced = 1;
    }
  }
  return advanced;
#else
  (void)now_ticks;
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
    int64_t x0, y0, w, h, x1, y1;
    if (nd->kind != CAPY_DL_VIDEO || nd->url_len == 0u ||
        nd->url_off > dl->string_len ||
        nd->url_len > dl->string_len - nd->url_off)
      continue;
    x0 = (int64_t)nd->x * (int64_t)cell_w;
    y0 = (int64_t)page_y + (int64_t)nd->y * (int64_t)cell_h - (int64_t)scroll_y;
    w = (int64_t)(nd->width > 0 ? nd->width : 32) * (int64_t)cell_w;
    h = (int64_t)(nd->height > 0 ? nd->height : 12) * (int64_t)cell_h;
    x1 = x0 + w;
    y1 = y0 + h;
    if ((int64_t)mouse_x >= x0 && (int64_t)mouse_x < x1 &&
        (int64_t)mouse_y >= y0 && (int64_t)mouse_y < y1) {
      char url[BROWSER_NAVIGATION_URL_MAX];
      struct media_video_slot *vs;
      int64_t bar_h = (h >= 24) ? 14 : 0;
      int64_t by = y0 + (h - bar_h);
      int64_t track_x = x0 + 56;
      int64_t track_w = w - 64;
      if (nd->url_len >= sizeof(url)) return 0;
      media_copy(url, sizeof(url), dl->strings + nd->url_off, nd->url_len);
      vs = media_vid_slot(url);
      if (!vs) return 0;
      if (bar_h > 0 && track_w > 8 && (int64_t)mouse_y >= by &&
          (int64_t)mouse_x >= track_x && (int64_t)mouse_x < track_x + track_w &&
          vs->frame_count > 1u) {
        uint32_t target = (uint32_t)((((int64_t)mouse_x - track_x) *
                                      (int64_t)vs->frame_count) /
                                     track_w);
        if (target >= vs->frame_count) target = vs->frame_count - 1u;
        vs->cur_frame = target;
        return 1;
      }
      vs->playing = !vs->playing;
      return 1;
    }
  }
#else
  (void)dl;
  (void)mouse_x;
  (void)mouse_y;
  (void)page_y;
  (void)scroll_y;
  (void)cell_w;
  (void)cell_h;
#endif
  return 0;
}

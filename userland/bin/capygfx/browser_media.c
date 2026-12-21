/* Production progressive rich-media cache (CSS, images, video/audio coord). */
#include "browser_media_internal.h"

#if MEDIA_HOST_BUILD
#include <stdlib.h>
#else
#include <capylibc/capylibc.h>
#endif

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
struct media_video_slot g_media_videos[MEDIA_VIDEO_MAX];
#endif

static int g_media_enabled;
static size_t g_poster_cursor;
static size_t g_video_cursor;
static size_t g_audio_cursor;
static size_t g_image_cursor;

char media_lower(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

size_t media_strlen(const char *s) {
  size_t n = 0u;
  if (!s) return 0u;
  while (s[n]) n++;
  return n;
}

int media_eq(const char *a, const char *b) {
  size_t i = 0u;
  if (!a || !b) return 0;
  while (a[i] && b[i] && a[i] == b[i]) i++;
  return a[i] == '\0' && b[i] == '\0';
}

int media_prefix_ci(const char *s, const char *pfx) {
  size_t i = 0u;
  if (!s || !pfx) return 0;
  while (pfx[i]) {
    if (!s[i] || media_lower(s[i]) != media_lower(pfx[i])) return 0;
    i++;
  }
  return 1;
}

int media_contains_ci(const char *s, const char *needle) {
  size_t i, j;
  if (!s || !needle || !needle[0]) return 0;
  for (i = 0u; s[i]; ++i) {
    for (j = 0u; needle[j]; ++j) {
      if (!s[i + j] || media_lower(s[i + j]) != media_lower(needle[j])) break;
    }
    if (!needle[j]) return 1;
  }
  return 0;
}

void media_copy(char *dst, size_t cap, const char *src, size_t len) {
  size_t i;
  if (!dst || cap == 0u) return;
  for (i = 0u; i < len && i + 1u < cap; ++i) dst[i] = src[i];
  dst[i] = '\0';
}

const char *media_header(const struct http_response *r, const char *nm) {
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

int media_type_is(const char *ct, const char *want) {
  size_t i = 0u;
  if (!ct || ct[0] == '\0') return 1;
  while (want[i]) {
    if (!ct[i] || media_lower(ct[i]) != media_lower(want[i])) return 0;
    i++;
  }
  return ct[i] == '\0' || ct[i] == ';' || ct[i] == ' ' || ct[i] == '\t';
}

int media_is_image_ct(const char *ct) {
  return media_type_is(ct, "image/png") || media_type_is(ct, "image/jpeg") ||
         media_type_is(ct, "image/jpg") || media_type_is(ct, "image/bmp") ||
         media_type_is(ct, "image/gif") || media_type_is(ct, "image/webp") ||
         media_type_is(ct, "image/x-icon") ||
         media_type_is(ct, "image/vnd.microsoft.icon");
}

int media_is_video_ct(const char *ct) {
  return media_type_is(ct, "video/mp4") || media_type_is(ct, "video/webm") ||
         media_type_is(ct, "video/h264") ||
         media_type_is(ct, "video/x-msvideo") || media_type_is(ct, "video/avi") ||
         media_type_is(ct, "video/x-motion-jpeg") ||
         media_type_is(ct, "image/gif") || media_type_is(ct, "video/y4m") ||
         media_type_is(ct, "application/octet-stream");
}

int media_is_audio_ct(const char *ct) {
  return media_type_is(ct, "audio/mp4") || media_type_is(ct, "audio/aac") ||
         media_type_is(ct, "audio/mpeg") || media_type_is(ct, "audio/x-m4a") ||
         media_type_is(ct, "application/octet-stream");
}

uint32_t media_parse_u32_param(const char *s, const char *key) {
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

uint32_t media_clamp_delay_ms(uint32_t ms) {
  if (ms < 16u) return 33u;
  if (ms > 5000u) return 5000u;
  return ms;
}

void *media_lazy_alloc(size_t bytes) {
  if (bytes == 0u) return NULL;
#if MEDIA_HOST_BUILD
  return calloc(1u, bytes);
#else
  void *p = capy_mmap(NULL, bytes, CAPY_PROT_READ | CAPY_PROT_WRITE, 0u);
  if (!p || p == (void *)-1) return NULL;
  return p;
#endif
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
    if (vs->url[0] == '\0')
      media_copy(vs->url, sizeof(vs->url), url, nd->url_len);
    want_play = (nd->media_flags & CAPY_DL_MEDIA_AUTOPLAY) ? 1 : 0;
    if (dom && nd->dom_node != CAPY_DOM_NONE && nd->dom_node < dom->node_count) {
      size_t soff = 0u, slen = 0u;
      const struct capy_dom_node *dn = &dom->nodes[nd->dom_node];
      if (capy_dom_find_attr(dom, dn, "data-capy-state", &soff, &slen)) {
        want_play = (slen == 7u && dom->strings[soff] == 'p' &&
                     dom->strings[soff + 1] == 'l') ? 1 : 0;
      }
      soff = 0u;
      slen = 0u;
      if (capy_dom_find_attr(dom, dn, "data-audio-src", &soff, &slen) &&
          slen > 0u && slen < sizeof(vs->audio_url) &&
          soff <= dom->string_len && slen <= dom->string_len - soff) {
        media_copy(vs->audio_url, sizeof(vs->audio_url),
                   dom->strings + soff, slen);
      }
    }
    vs->playing = want_play;
  }
}
#endif

void browser_media_reset(const struct capy_dl *dl, const struct capy_dom_doc *dom,
                         int compatibility_mode) {
  size_t i;
  media_audio_stop_hw();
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
  for (i = 0u; i < MEDIA_VIDEO_MAX; ++i)
    media_video_slot_reset(&g_media_videos[i]);
  media_seed_video_states(dl, dom);
#else
  (void)dl;
  (void)dom;
#endif
  g_poster_cursor = 0u;
  g_video_cursor = 0u;
  g_audio_cursor = 0u;
  g_image_cursor = 0u;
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
    size_t k, room;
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

int browser_media_has_pending(const struct capy_dl *dl) {
  if (!dl || !g_media_enabled) return 0;
  return g_poster_cursor < dl->node_count ||
         g_video_cursor < dl->node_count ||
         g_audio_cursor < MEDIA_VIDEO_MAX ||
         g_image_cursor < dl->node_count;
}

int browser_media_prefetch_step(const struct browser_media_env *env,
                                const struct capy_dl *dl,
                                int compatibility_mode) {
  if (!env || !dl || compatibility_mode || !g_media_enabled) return 0;
  if (!page_budget_check_time(env->budget, env->now_ticks)) return 0;

  /* Phase 0: <video> posters first for instant visual frame on YouTube. */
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

  /* Phase 1: <video> src via streaming fetch + eager frame 0 decode. */
  while (g_video_cursor < dl->node_count) {
    const struct capy_dl_node *nd = &dl->nodes[g_video_cursor++];
#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
    if (nd->kind == CAPY_DL_VIDEO && nd->url_len > 0u &&
        nd->url_off <= dl->string_len &&
        nd->url_len <= dl->string_len - nd->url_off) {
      if (media_fetch_video_url(env, dl->strings + nd->url_off, nd->url_len))
        return 1;
    }
#else
    (void)nd;
#endif
  }

  /* Phase 2: <video data-audio-src> AAC-LC MP4 -> PCM WAV playback. */
  while (g_audio_cursor < MEDIA_VIDEO_MAX) {
    size_t idx = g_audio_cursor++;
#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
    if (media_fetch_audio_url(env, &g_media_videos[idx])) return 1;
#else
    (void)idx;
#endif
  }

  /* Phase 3: remaining <img> nodes (incl. WebP, PNG, JPEG, GIF). */
  while (g_image_cursor < dl->node_count) {
    const struct capy_dl_node *nd = &dl->nodes[g_image_cursor++];
    if (nd->kind == CAPY_DL_IMAGE && nd->url_len > 0u &&
        nd->url_off <= dl->string_len &&
        nd->url_len <= dl->string_len - nd->url_off) {
      if (media_fetch_image_url(env, dl->strings + nd->url_off, nd->url_len))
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

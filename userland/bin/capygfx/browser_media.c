/* Production progressive rich-media cache (CSS, images, video/audio coord). */
#include "browser_media_internal.h"
#include "browser_media_mse.h"
#include "browser_svg.h"
#if defined(CAPYOS_HAVE_CAPYCODECS_FLAC) || \
    defined(CAPYOS_HAVE_CAPYCODECS_WEBM_VORBIS)
#include "browser_media_audio.h"
#endif
#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
#include "capy_video.h"
#endif

#if MEDIA_HOST_BUILD
#include <stdlib.h>
#else
#include <capylibc/capylibc.h>
#include <capylibc-net/capy_net_error.h>
#endif

#ifdef CAPYOS_HAVE_CAPYCODECS_IMAGE
struct media_image_slot {
  char url[BROWSER_NAVIGATION_URL_MAX];
  uint8_t *bytes; /* lazily allocated to exact image size (up to 4 MiB) */
  size_t cap;
  size_t len;
  uint32_t nat_w;
  uint32_t nat_h;
  int is_svg;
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
static size_t g_px_poster_cursor;
static size_t g_px_video_cursor;
static size_t g_px_image_cursor;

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
         media_type_is(ct, "image/vnd.microsoft.icon") ||
         media_type_is(ct, "image/svg+xml");
}

static int media_bytes_look_svg(const uint8_t *b, size_t len) {
  size_t i = 0u;
  if (!b || len < 4u) return 0;
  while (i < len && i < 64u &&
         (b[i] == ' ' || b[i] == '\t' || b[i] == '\r' || b[i] == '\n' ||
          b[i] == 0xEFu || b[i] == 0xBBu || b[i] == 0xBFu))
    i++;
  if (i + 4u <= len && b[i] == '<' &&
      ((media_lower((char)b[i + 1u]) == 's' && media_lower((char)b[i + 2u]) == 'v' &&
        media_lower((char)b[i + 3u]) == 'g') ||
       (b[i + 1u] == '?' && media_lower((char)b[i + 2u]) == 'x')))
    return 1;
  return 0;
}

int browser_media_fetch_redirects(const struct browser_media_env *env,
                                  const char *url,
                                  enum http_csp_directive directive,
                                  int max_hops, char *out_final_url,
                                  size_t out_cap) {
  char cur[BROWSER_NAVIGATION_URL_MAX];
  char next[BROWSER_NAVIGATION_URL_MAX];
  int hop;
  if (!env || !env->fetch || !env->scratch_resp || !url || !url[0]) return -1;
  if (max_hops <= 0) max_hops = 5;
  media_copy(cur, sizeof(cur), url, media_strlen(url));
  for (hop = 0; hop <= max_hops; ++hop) {
    int rc, st;
    if (!browser_fetch_subresource_allowed_ex(env->fetch, env->page_secure,
                                              directive, cur))
      return -1;
    rc = browser_fetch_get(env->fetch, cur, env->scratch_resp, env->now_ticks);
    if (rc < 0) return -1;
    st = env->scratch_resp->status_code;
    if (st == 301 || st == 302 || st == 303 || st == 307 || st == 308) {
      const char *loc = env->scratch_resp->location[0]
                            ? env->scratch_resp->location
                            : media_header(env->scratch_resp, "Location");
      if (!loc || !loc[0] || hop == max_hops) return -1;
      if (browser_navigation_resolve_redirect(cur, loc, next, sizeof(next)) < 0)
        return -1;
      if (media_prefix_ci(cur, "https://") && !media_prefix_ci(next, "https://"))
        return -1; /* fail-closed HTTPS downgrade */
      media_copy(cur, sizeof(cur), next, media_strlen(next));
      continue;
    }
    if (out_final_url && out_cap > 0u)
      media_copy(out_final_url, out_cap, cur, media_strlen(cur));
    return rc;
  }
  return -1;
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
         media_type_is(ct, "audio/flac") || media_type_is(ct, "audio/x-flac") ||
         media_type_is(ct, "audio/webm") ||
         media_type_is(ct, "application/octet-stream");
}

#ifndef CAPYOS_HAVE_CAPYCODECS_VP9
static int media_mime_mentions_vp9(const char *mime) {
  size_t i = 0u;
  if (!mime) return 0;
  while (mime[i]) {
    char c0 = media_lower(mime[i]);
    if (c0 == 'v' && media_lower(mime[i + 1u]) == 'p') {
      char c2 = mime[i + 2u];
      if (c2 == '9' || (c2 == '0' && mime[i + 3u] == '9')) {
        char prev = (i > 0u) ? mime[i - 1u] : ' ';
        char next = mime[i + (c2 == '9' ? 3u : 4u)];
        int pl = (prev == ' ' || prev == '\t' || prev == '"' || prev == ',' ||
                  prev == '=' || prev == ';');
        int nl = (next == '\0' || next == '"' || next == ',' || next == ';' ||
                  next == '.' || next == ' ' || next == '\t');
        if (pl && nl) return 1;
      }
    }
    i++;
  }
  return 0;
}
#endif

/* Honest capability advertisement: delegate to CapyCodecs single source of
 * truth (`capy_video_can_play_mime_ex`) plus guarded FLAC/WebM Vorbis bridge. */
const char *browser_media_can_play_type(const char *mime) {
  if (!mime || !mime[0]) return "";
#ifndef CAPYOS_HAVE_CAPYCODECS_VP9
  if (media_mime_mentions_vp9(mime)) return "";
#endif
#if defined(CAPYOS_HAVE_CAPYCODECS_FLAC) || \
    defined(CAPYOS_HAVE_CAPYCODECS_WEBM_VORBIS)
  {
    const char *ar = browser_media_audio_can_play_type(mime);
    if (ar) return ar;
  }
#endif
#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
  char norm[160];
  const char *q = mime;
  uint32_t extra_audio = 0u;
  int rc;
#if defined(CAPYOS_HAVE_CAPYCODECS_FLAC) || \
    defined(CAPYOS_HAVE_CAPYCODECS_WEBM_VORBIS)
  extra_audio = browser_media_extra_audio_mask();
#elif defined(CAPYOS_HAVE_CAPYCODECS_AAC)
  extra_audio |= CAPY_VIDEO_EXT_AUDIO_AAC_LC;
#endif
  if (media_type_is(mime, "video/h264") || media_type_is(mime, "audio/aac") ||
      media_type_is(mime, "audio/x-m4a")) {
    const char *semi = mime;
    const char *pfx = media_type_is(mime, "video/h264") ? "video/mp4" : "audio/mp4";
    size_t p = 0u, k;
    while (*semi && *semi != ';') semi++;
    for (k = 0u; pfx[k] && p + 1u < sizeof(norm); ++k) norm[p++] = pfx[k];
    for (k = 0u; semi[k] && p + 1u < sizeof(norm); ++k) norm[p++] = semi[k];
    norm[p] = '\0';
    q = norm;
  }
  if (media_type_is(q, "audio/mp4") &&
      !(extra_audio & CAPY_VIDEO_EXT_AUDIO_AAC_LC))
    return "";
  rc = capy_video_can_play_mime_ex(q, NULL, extra_audio);
  if (rc == 2) return "probably";
  if (rc == 1) return "maybe";
  return "";
#else
  return "";
#endif
}

int browser_media_is_type_supported(const char *mime) {
  const char *r = browser_media_can_play_type(mime);
  return (r[0] == 'p' && r[1] == 'r') ? 1 : 0; /* MSE requires verified "probably" */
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
    vs->muted = (nd->media_flags & CAPY_DL_MEDIA_MUTED) ? 1 : 0;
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
    g_media_images[i].nat_w = 0u;
    g_media_images[i].nat_h = 0u;
    g_media_images[i].is_svg = 0;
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
  g_px_poster_cursor = 0u;
  g_px_video_cursor = 0u;
  g_px_image_cursor = 0u;
  g_media_enabled = compatibility_mode ? 0 : 1;
}

void browser_media_fetch_css(const struct browser_media_env *env,
                             const struct browser_resources *res,
                             char *css_buf, size_t max_css, size_t *css_len,
                             int compatibility_mode) {
  size_t i;
  uint64_t start_ms = 0u;
  if (!env || !res || !css_buf || !css_len || compatibility_mode) return;
#if !MEDIA_HOST_BUILD
  start_ms = capy_clock_monotonic_us() / 1000u;
#endif
  for (i = 0u; i < res->stylesheet_count && i < MEDIA_CSS_URL_MAX; ++i) {
    const char *url = res->stylesheet_urls[i];
    const char *ct;
    int rc;
    size_t k, room;
    if (!page_budget_check_time(env->budget, env->now_ticks)) break;
#if !MEDIA_HOST_BUILD
    {
      uint64_t now_ms = capy_clock_monotonic_us() / 1000u;
      if (start_ms > 0u && now_ms >= start_ms && (now_ms - start_ms) >= 3000u)
        break;
    }
#else
    (void)start_ms;
#endif
    rc = browser_media_fetch_redirects(env, url, HTTP_CSP_STYLE_SRC, 5, NULL, 0u);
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
  rc = browser_media_fetch_redirects(env, url, HTTP_CSP_IMG_SRC, 5, NULL, 0u);
  ct = media_header(env->scratch_resp, "Content-Type");
  if (rc < 0 || env->scratch_resp->status_code < 200 ||
      env->scratch_resp->status_code >= 300 || !media_is_image_ct(ct) ||
      env->scratch_resp->body_len == 0u ||
      env->scratch_resp->body_len > MEDIA_IMAGE_BYTES_MAX ||
      !page_budget_add_bytes(env->budget, env->scratch_resp->body_len)) {
    {
      int d_err = rc;
#if !MEDIA_HOST_BUILD
      if (rc < 0) d_err = (int)capy_net_last_error();
#endif
      browser_media_dbg_log("[sub-err] kind=img",
                            rc >= 0 ? env->scratch_resp->status_code : -1,
                            d_err, url);
    }
    return 0;
  }
  if (!slot->bytes || slot->cap < env->scratch_resp->body_len) {
    size_t need = env->scratch_resp->body_len;
#if MEDIA_HOST_BUILD
    uint8_t *nb = (uint8_t *)realloc(slot->bytes, need);
    if (!nb) return 0;
    slot->bytes = nb;
    slot->cap = need;
#else
    size_t rounded = (need + 4095u) & ~((size_t)4095u);
    void *nb;
    if (slot->bytes && slot->cap > 0u) {
      (void)capy_munmap(slot->bytes, slot->cap);
      slot->bytes = NULL;
      slot->cap = 0u;
    }
    nb = capy_mmap(NULL, rounded, CAPY_PROT_READ | CAPY_PROT_WRITE, 0u);
    if (!nb || nb == (void *)-1) return 0;
    slot->bytes = (uint8_t *)nb;
    slot->cap = rounded;
#endif
  }
  for (i = 0u; i < env->scratch_resp->body_len; ++i)
    slot->bytes[i] = env->scratch_resp->body[i];
  slot->len = env->scratch_resp->body_len;
  slot->is_svg = media_type_is(ct, "image/svg+xml") ||
                 media_bytes_look_svg(slot->bytes, slot->len);
  slot->nat_w = 0u;
  slot->nat_h = 0u;
  if (slot->is_svg) {
    const uint32_t *spx = NULL;
    uint32_t sw = 0u, sh = 0u;
    if (browser_svg_decode_bytes(slot->bytes, slot->len, &spx, &sw, &sh)) {
      slot->nat_w = sw;
      slot->nat_h = sh;
    }
  } else {
    struct capyos_image probe;
    if (capyos_image_decode(slot->bytes, slot->len, &probe) == 0) {
      slot->nat_w = probe.width;
      slot->nat_h = probe.height;
    } else {
      browser_media_dbg_log("[sub-err] kind=img-dec", 200, -1, url);
    }
  }
  slot->state = 1;
  return 1;
#else
  (void)env;
  (void)src;
  (void)slen;
  return 0;
#endif
}

int browser_media_has_pending_px(const struct capy_dl *dl,
                                 const struct capy_dl_px *dl_px) {
  if (!g_media_enabled) return 0;
  if (dl && (g_poster_cursor < dl->node_count ||
             g_video_cursor < dl->node_count ||
             g_image_cursor < dl->node_count))
    return 1;
  if (g_audio_cursor < MEDIA_VIDEO_MAX) return 1;
  if (dl_px && (g_px_poster_cursor < dl_px->node_count ||
                g_px_video_cursor < dl_px->node_count ||
                g_px_image_cursor < dl_px->node_count))
    return 1;
#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
  if (media_has_stream_pending()) return 1;
#endif
  return 0;
}

int browser_media_has_pending(const struct capy_dl *dl) {
  return browser_media_has_pending_px(dl, NULL);
}

int browser_media_prefetch_step_px(const struct browser_media_env *env,
                                   const struct capy_dl *dl,
                                   const struct capy_dl_px *dl_px,
                                   int compatibility_mode) {
  if (!env || compatibility_mode || !g_media_enabled) return 0;
  if (!page_budget_check_time(env->budget, env->now_ticks)) return 0;

  /* Scan pixel display list first (covers srcset, <picture>, <source>, CSS bg). */
  if (dl_px) {
    while (g_px_poster_cursor < dl_px->node_count) {
      const struct capy_dl_px_node *nd = &dl_px->nodes[g_px_poster_cursor++];
      if (nd->kind == CAPY_DL_PX_VIDEO && nd->poster_len > 0u &&
          nd->poster_off <= dl_px->string_len &&
          nd->poster_len <= dl_px->string_len - nd->poster_off &&
          media_fetch_image_url(env, dl_px->strings + nd->poster_off,
                                nd->poster_len))
        return 1;
    }
    while (g_px_video_cursor < dl_px->node_count) {
      const struct capy_dl_px_node *nd = &dl_px->nodes[g_px_video_cursor++];
#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
      if (nd->kind == CAPY_DL_PX_VIDEO && nd->url_len > 0u &&
          nd->url_off <= dl_px->string_len &&
          nd->url_len <= dl_px->string_len - nd->url_off &&
          media_fetch_video_url(env, dl_px->strings + nd->url_off, nd->url_len,
                                nd->media_flags))
        return 1;
#else
      (void)nd;
#endif
    }
    while (g_px_image_cursor < dl_px->node_count) {
      const struct capy_dl_px_node *nd = &dl_px->nodes[g_px_image_cursor++];
      if (nd->kind == CAPY_DL_PX_IMAGE && nd->url_len > 0u &&
          nd->url_off <= dl_px->string_len &&
          nd->url_len <= dl_px->string_len - nd->url_off &&
          media_fetch_image_url(env, dl_px->strings + nd->url_off, nd->url_len))
        return 1;
      if (nd->kind == CAPY_DL_PX_RECT && nd->bg_image_len > 0u &&
          nd->bg_image_off <= dl_px->string_len &&
          nd->bg_image_len <= dl_px->string_len - nd->bg_image_off &&
          media_fetch_image_url(env, dl_px->strings + nd->bg_image_off,
                                nd->bg_image_len))
        return 1;
    }
  }

  if (!dl) {
    while (g_audio_cursor < MEDIA_VIDEO_MAX) {
      size_t idx = g_audio_cursor++;
#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
      if (media_fetch_audio_url(env, &g_media_videos[idx])) return 1;
#else
      (void)idx;
#endif
    }
#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
    if (media_step_stream_slots(env)) return 1;
#endif
    return 0;
  }

  /* Phase 0: <video> posters first for instant visual preview frame. */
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
      if (media_fetch_video_url(env, dl->strings + nd->url_off, nd->url_len,
                                nd->media_flags))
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
#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
  if (media_step_stream_slots(env)) return 1;
#endif
  return 0;
}

void browser_media_rescan_px(void) {
  g_px_poster_cursor = 0u;
  g_px_video_cursor = 0u;
  g_px_image_cursor = 0u;
  g_audio_cursor = 0u;
}

int browser_media_prefetch_step(const struct browser_media_env *env,
                                const struct capy_dl *dl,
                                int compatibility_mode) {
  return browser_media_prefetch_step_px(env, dl, NULL, compatibility_mode);
}

int browser_media_get_image_size(void *ctx, const char *src, size_t src_len,
                                 uint32_t *width, uint32_t *height) {
#ifdef CAPYOS_HAVE_CAPYCODECS_IMAGE
  char url[BROWSER_NAVIGATION_URL_MAX];
  struct media_image_slot *slot;
  (void)ctx;
  if (!g_media_enabled || !src || src_len == 0u || src_len >= sizeof(url) ||
      !width || !height)
    return 0;
  media_copy(url, sizeof(url), src, src_len);
  slot = media_img_slot(url);
  if (!slot || slot->state != 1 || slot->nat_w == 0u || slot->nat_h == 0u)
    return 0;
  *width = slot->nat_w;
  *height = slot->nat_h;
  return 1;
#else
  (void)ctx; (void)src; (void)src_len; (void)width; (void)height;
  return 0;
#endif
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
  if (src_len >= 18u && media_prefix_ci(src, "data:image/svg+xml")) {
    return browser_svg_decode_data_uri(src, src_len, pixels, width, height);
  }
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
  if (slot->is_svg || media_bytes_look_svg(slot->bytes, slot->len)) {
    return browser_svg_decode_bytes(slot->bytes, slot->len, pixels, width, height);
  }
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

#if !MEDIA_HOST_BUILD
static size_t dbg_app_str(char *buf, size_t cap, size_t p, const char *s) {
  size_t i = 0u;
  while (s && s[i] && p + 1u < cap) buf[p++] = s[i++];
  return p;
}
static size_t dbg_app_i32(char *buf, size_t cap, size_t p, int v) {
  char num[16];
  int n = 0;
  unsigned int u;
  if (v < 0) {
    if (p + 1u < cap) buf[p++] = '-';
    u = (unsigned int)(-(long)v);
  } else {
    u = (unsigned int)v;
  }
  if (u == 0u) num[n++] = '0';
  else while (u > 0u && n < 15) { num[n++] = (char)('0' + (u % 10u)); u /= 10u; }
  while (n > 0 && p + 1u < cap) buf[p++] = num[--n];
  return p;
}
#endif

void browser_media_dbg_log(const char *tag, int status, int err,
                           const char *url) {
#if !MEDIA_HOST_BUILD
  char buf[192];
  size_t p = 0u, i = 0u, max_u = 96u;
  p = dbg_app_str(buf, sizeof(buf), p, tag ? tag : "[dbg]");
  p = dbg_app_str(buf, sizeof(buf), p, " st=");
  p = dbg_app_i32(buf, sizeof(buf), p, status);
  p = dbg_app_str(buf, sizeof(buf), p, " err=");
  p = dbg_app_i32(buf, sizeof(buf), p, err);
  p = dbg_app_str(buf, sizeof(buf), p, " url=");
  while (url && url[i] && url[i] != '?' && url[i] != '#' && i < max_u &&
         p + 2u < sizeof(buf)) {
    buf[p++] = url[i++];
  }
  if (p + 1u < sizeof(buf)) buf[p++] = '\n';
  capy_write(1, buf, p);
#else
  (void)tag; (void)status; (void)err; (void)url;
#endif
}

int browser_media_get_js_state(const char *url, int *ready_state,
                               double *current_time, double *duration,
                               int *video_width, int *video_height,
                               int *error_code, double *buffered_start,
                               double *buffered_end, int *has_buffered) {
  if (ready_state) *ready_state = 0;
  if (current_time) *current_time = 0.0;
  if (duration) *duration = 0.0;
  if (video_width) *video_width = 0;
  if (video_height) *video_height = 0;
  if (error_code) *error_code = 0;
  if (buffered_start) *buffered_start = 0.0;
  if (buffered_end) *buffered_end = 0.0;
  if (has_buffered) *has_buffered = 0;
#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
  if (!url || !url[0]) return 0;
  for (size_t i = 0u; i < MEDIA_VIDEO_MAX; ++i) {
    const struct media_video_slot *s = &g_media_videos[i];
    if (s->url[0] == '\0' || !media_eq(s->url, url)) continue;
    if (s->state < 0) {
      if (error_code) *error_code = 4; /* MEDIA_ERR_SRC_NOT_SUPPORTED */
      return 0;
    }
    if (s->state == 0) break;
    if (ready_state) *ready_state = s->has_cur_frame ? 4 : 1;
    if (current_time) *current_time = (double)s->video_clock_ms / 1000.0;
    if (duration) *duration = (double)s->duration_sec;
    if (video_width && s->has_cur_frame) *video_width = (int)s->cur_frame.width;
    if (video_height && s->has_cur_frame) *video_height = (int)s->cur_frame.height;
    if (has_buffered && s->len > 0u) {
      double d = (double)s->duration_sec;
      double end = (s->total_size > 0u && d > 0.0)
                       ? ((double)s->len / (double)s->total_size) * d
                       : d;
      if (d > 0.0 && end > d) end = d;
      *has_buffered = 1;
      if (buffered_start) *buffered_start = 0.0;
      if (buffered_end) *buffered_end = end;
    }
    return 1;
  }
  /* MSE fallback: reflect appended SourceBuffer range immediately on updateend. */
  if (media_prefix_ci(url, "blob:capy-mse/")) {
    const struct mse_media_source *ms = mse_source_lookup_url(url);
    if (ms && !ms->revoked && ms->buffer_count > 0u) {
      const struct mse_source_buffer *sb = &ms->buffers[0];
      if (sb->used && sb->len > 0u) {
        if (ready_state) *ready_state = (sb->buffered_end_s > sb->buffered_start_s) ? 2 : 1;
        if (duration) *duration = sb->duration_sec;
        if (sb->buffered_end_s > sb->buffered_start_s) {
          if (has_buffered) *has_buffered = 1;
          if (buffered_start) *buffered_start = sb->buffered_start_s;
          if (buffered_end) *buffered_end = sb->buffered_end_s;
        }
        return 1;
      }
    }
  }
#else
  (void)url;
#endif
  return 0;
}

/* Production progressive rich-media cache (CSS, images, video, AAC audio). */
#ifndef CAPYOS_CAPYGFX_BROWSER_MEDIA_H
#define CAPYOS_CAPYGFX_BROWSER_MEDIA_H

#include <stddef.h>
#include <stdint.h>

#include "browser_fetch.h"
#include "browser_resources.h"
#include "display_list.h"
#include "dom.h"
#include "layout_px.h"
#include "page_budget.h"

struct browser_media_env {
  struct browser_fetch_ctx *fetch;
  struct page_budget *budget;
  struct http_response *scratch_resp;
  int page_secure;
  long now_ticks;   /* seconds, for HTTP cache & HSTS */
  uint64_t now_ms;  /* monotonic ms, for video playback pacing */
};

/* Reset image & video caches, stop audio, and re-enable cache-only decoding. */
void browser_media_reset(const struct capy_dl *dl, const struct capy_dom_doc *dom,
                         int compatibility_mode);

/* Fetch external <link rel="stylesheet"> CSS URLs into css_buf (up to max_css). */
void browser_media_fetch_css(const struct browser_media_env *env,
                             const struct browser_resources *res,
                             char *css_buf, size_t max_css, size_t *css_len,
                             int compatibility_mode);

/* Perform at most ONE bounded HTTP subresource fetch per call (poster, video
 * stream, AAC audio stream, or image) so the compositor loop stays responsive.
 * Returns 1 if a new asset was cached or decoded (caller should redraw). */
int browser_media_prefetch_step(const struct browser_media_env *env,
                                const struct capy_dl *dl,
                                int compatibility_mode);
int browser_media_prefetch_step_px(const struct browser_media_env *env,
                                   const struct capy_dl *dl,
                                   const struct capy_dl_px *dl_px,
                                   int compatibility_mode);

/* Return 1 if more image/video/audio entries remain un-fetched. */
int browser_media_has_pending(const struct capy_dl *dl);
int browser_media_has_pending_px(const struct capy_dl *dl,
                                 const struct capy_dl_px *dl_px);

/* Rewind px prefetch cursors without evicting already-cached assets. */
void browser_media_rescan_px(void);

/* Register generic MSE blob:capy-mse/<id> buffer lookup provider. */
typedef int (*browser_media_mse_get_fn)(const char *blob_url,
                                        const uint8_t **out_bytes,
                                        size_t *out_len, char *mime_out,
                                        size_t mime_cap);
void browser_media_set_mse_provider(browser_media_mse_get_fn fn);

/* Fetch URL following bounded HTTP 301/302/303/307/308 redirects with
 * HTTPS-downgrade rejection and CSP/SSRF checks on every hop. */
int browser_media_fetch_redirects(const struct browser_media_env *env,
                                  const char *url,
                                  enum http_csp_directive directive,
                                  int max_hops, char *out_final_url,
                                  size_t out_cap);

/* Return 1 if at least one cached image or video decoded cleanly. */
int browser_media_any_image_ready(void);

/* Lookup natural pixel dimensions of an already-cached image (0 if absent). */
int browser_media_get_image_size(void *ctx, const char *src, size_t src_len,
                                 uint32_t *width, uint32_t *height);

/* Pure cache-only image resolver for capyos_browser_render_pixels / dl_px. */
int browser_media_resolve_image(void *ctx, const char *src, size_t src_len,
                                const uint32_t **pixels, uint32_t *width,
                                uint32_t *height);

/* O(1) cache-only video frame resolver (returns cached decoded frame). */
int browser_media_resolve_video(void *ctx, const char *src, size_t src_len,
                                size_t dom_node, uint32_t media_flags,
                                const uint32_t **pixels, uint32_t *width,
                                uint32_t *height, int *playing,
                                uint32_t *frame_idx, uint32_t *frame_count);

/* Populate live player mute/elapsed/duration stats for browser_render_px. */
void browser_media_get_video_stats(int *muted, uint32_t *elapsed_sec,
                                   uint32_t *duration_sec);

/* P19b-2: Continuous PCM audio sink callback, A/V metrics, and honest codec
 * capability queries (reflecting ONLY verified compiled decoders). */
struct browser_media_av_metrics {
  uint64_t audio_clock_ms;
  uint64_t video_clock_ms;
  int64_t av_drift_ms;
  uint64_t frames_presented;
  uint64_t frames_dropped;
  uint64_t underruns;
  uint64_t overruns;
  uint64_t pcm_frames_written;
  uint64_t pcm_frames_consumed;
  uint64_t pcm_bytes_total;
  uint32_t seek_keyframe;
  uint32_t range_resumes;
  uint32_t range_restarts;
  uint32_t range_errors;
  int active;
};

typedef int (*browser_media_pcm_sink_fn)(const int16_t *pcm, uint32_t frames,
                                         uint32_t sample_rate,
                                         uint32_t channels, int muted,
                                         int paused, void *ctx);

void browser_media_set_pcm_sink(browser_media_pcm_sink_fn fn, void *ctx);
void browser_media_get_av_metrics(struct browser_media_av_metrics *out);
int browser_media_get_js_state(const char *url, int *ready_state,
                               double *current_time, double *duration,
                               int *video_width, int *video_height,
                               int *error_code, double *buffered_start,
                               double *buffered_end, int *has_buffered);
/* Emit compact sanitized debugcon diagnostic (strips ?query and #fragment). */
void browser_media_dbg_log(const char *tag, int status, int err,
                           const char *url);
const char *browser_media_can_play_type(const char *mime);
int browser_media_is_type_supported(const char *mime);

/* Advance playing video streams according to monotonic ms; returns 1 to redraw. */
int browser_media_step_playback(uint64_t now_ms);

/* Click handlers matching cell display list and modern pixel display list. */
int browser_media_click_video(const struct capy_dl *dl, int32_t mouse_x,
                              int32_t mouse_y, int32_t page_y,
                              int32_t scroll_y, uint32_t cell_w,
                              uint32_t cell_h);
int browser_media_click_video_px(const struct capy_dl_px *dl,
                                 const struct capy_dl_px_node *nd,
                                 int32_t px, int32_t py, uint64_t now_ms);

#endif /* CAPYOS_CAPYGFX_BROWSER_MEDIA_H */

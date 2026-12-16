/* Production progressive rich-media cache (CSS, images, data:image, video). */
#ifndef CAPYOS_CAPYGFX_BROWSER_MEDIA_H
#define CAPYOS_CAPYGFX_BROWSER_MEDIA_H

#include <stddef.h>
#include <stdint.h>

#include "browser_fetch.h"
#include "browser_resources.h"
#include "display_list.h"
#include "dom.h"
#include "page_budget.h"

struct browser_media_env {
  struct browser_fetch_ctx *fetch;
  struct page_budget *budget;
  struct http_response *scratch_resp;
  int page_secure;
  long now_ticks;
};

/* Reset image & video caches and re-enable cache-only pixel decoding. */
void browser_media_reset(const struct capy_dl *dl, const struct capy_dom_doc *dom,
                         int compatibility_mode);

/* Fetch external <link rel="stylesheet"> CSS URLs into css_buf (up to max_css). */
void browser_media_fetch_css(const struct browser_media_env *env,
                             const struct browser_resources *res,
                             char *css_buf, size_t max_css, size_t *css_len,
                             int compatibility_mode);

/* Perform at most ONE bounded HTTP subresource fetch per call (image, video
 * poster, or video stream) so the compositor loop stays responsive. Returns 1
 * if a new asset was cached or decoded (caller should redraw), 0 otherwise. */
int browser_media_prefetch_step(const struct browser_media_env *env,
                                const struct capy_dl *dl,
                                int compatibility_mode);

/* Return 1 if more image/video entries remain un-fetched. */
int browser_media_has_pending(const struct capy_dl *dl);

/* Return 1 if at least one cached image or video decoded cleanly. */
int browser_media_any_image_ready(void);

/* Pure cache-only image resolver for capyos_browser_render_pixels_scrolled. */
int browser_media_resolve_image(void *ctx, const char *src, size_t src_len,
                                const uint32_t **pixels, uint32_t *width,
                                uint32_t *height);

/* Pure cache-only video frame resolver for capyos_browser_render_pixels_scrolled. */
int browser_media_resolve_video(void *ctx, const char *src, size_t src_len,
                                size_t dom_node, uint32_t media_flags,
                                const uint32_t **pixels, uint32_t *width,
                                uint32_t *height, int *playing,
                                uint32_t *frame_idx, uint32_t *frame_count);

/* Advance playing video streams according to elapsed ticks; returns 1 to redraw. */
int browser_media_step_playback(long now_ticks);

/* Toggle Play/Pause or scrub the seek bar if (mouse_x, mouse_y) hits a
 * CAPY_DL_VIDEO box; returns 1 when handled. */
int browser_media_click_video(const struct capy_dl *dl, int32_t mouse_x,
                              int32_t mouse_y, int32_t page_y,
                              int32_t scroll_y, uint32_t cell_w,
                              uint32_t cell_h);

/* Pre-register a YouTube storyboard sprite-sheet video slot keyed by `key_url`
 * so `browser_media_prefetch_step` fetches `sprite_url` and plays its grid
 * cells through `browser_media_resolve_video`. Returns 0 on success, -1 if no
 * video slot is available or arguments are invalid. */
int browser_media_register_storyboard(const char *key_url,
                                      const char *sprite_url, uint32_t cols,
                                      uint32_t rows, uint32_t count,
                                      uint32_t interval_ms);

#endif /* CAPYOS_CAPYGFX_BROWSER_MEDIA_H */

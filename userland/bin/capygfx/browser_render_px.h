/*
 * userland/bin/capygfx/browser_render_px.h — Modern pixel display-list
 * rasterizer (Noto Sans AA, rounded rects, gradients, box-shadow, opacity,
 * inline <svg>, bilinear images, exact link underlines, modern <video>).
 */
#ifndef CAPYOS_CAPYGFX_BROWSER_RENDER_PX_H
#define CAPYOS_CAPYGFX_BROWSER_RENDER_PX_H

#include <stddef.h>
#include <stdint.h>

#include "browser_render_pixel.h"
#include "dom.h"
#include "layout_px.h"

typedef int (*capyos_browser_iframe_resolver)(
    void *ctx, size_t dom_node, const char **out_text, size_t *out_len,
    uint32_t *out_bg, uint32_t *out_fg, const char **out_origin,
    int *out_loaded);

struct browser_render_px_opts {
  capyos_browser_image_resolver resolve_image;
  void *image_ctx;
  capyos_browser_video_resolver resolve_video;
  void *video_ctx;
  capyos_browser_canvas_resolver resolve_canvas;
  void *canvas_ctx;
  capyos_browser_iframe_resolver resolve_iframe;
  void *iframe_ctx;
  size_t focused_input_dom_node;
  const char *focused_input_text;
  size_t focused_input_len;
  size_t focused_input_cursor;
  size_t focused_sel_start;
  size_t focused_sel_end;
  int video_muted;
  uint32_t video_elapsed_sec;
  uint32_t video_duration_sec;
  int scrollbar_hovered;
};

int browser_render_px(const struct capy_dom_doc *dom,
                      const struct capy_dl_px *dl, uint32_t *out,
                      uint32_t out_w, uint32_t out_h, int32_t scroll_y,
                      const struct browser_render_px_opts *opts);

/* Hit-test link/input/button/video at pixel (px, py) with scroll_y. */
const struct capy_dl_px_node *browser_dl_px_hit_link(
    const struct capy_dl_px *dl, int32_t px, int32_t py, int32_t scroll_y);
const struct capy_dl_px_node *browser_dl_px_hit_control(
    const struct capy_dl_px *dl, int32_t px, int32_t py, int32_t scroll_y);

#endif /* CAPYOS_CAPYGFX_BROWSER_RENDER_PX_H */

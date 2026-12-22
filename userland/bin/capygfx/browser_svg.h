/*
 * userland/bin/capygfx/browser_svg.h — Freestanding DOM-driven inline <svg>
 * rasterizer (rect/rx/ry, circle, ellipse, line, polyline, polygon, path
 * M/L/H/V/Q/C/Z) with anti-aliased SDF/coverage blending and zero malloc.
 */
#ifndef CAPYOS_CAPYGFX_BROWSER_SVG_H
#define CAPYOS_CAPYGFX_BROWSER_SVG_H

#include <stddef.h>
#include <stdint.h>

#include "dom.h"

/* Rasterize the <svg> element at `svg_node` directly onto ARGB32 buffer `out`
 * (ow x oh) within rectangle (dx, dy, dw, dh). Returns 1 if anything was drawn,
 * 0 on invalid arguments or empty SVG. */
int browser_svg_draw_dom_node(const struct capy_dom_doc *dom, size_t svg_node,
                              uint32_t *out, uint32_t ow, uint32_t oh,
                              int32_t dx, int32_t dy, int32_t dw, int32_t dh);

/* Same as browser_svg_draw_dom_node, additionally clipped to [cx0,cx1)x[cy0,cy1). */
int browser_svg_draw_dom_node_clipped(const struct capy_dom_doc *dom,
                                      size_t svg_node, uint32_t *out,
                                      uint32_t ow, uint32_t oh, int32_t dx,
                                      int32_t dy, int32_t dw, int32_t dh,
                                      int32_t cx0, int32_t cy0, int32_t cx1,
                                      int32_t cy1);

/* Rasterize raw SVG XML bytes (e.g., fetched image/svg+xml) into a shared
 * lazy ARGB32 scratch buffer. Valid until the next call. Returns 1 on success. */
int browser_svg_decode_bytes(const uint8_t *bytes, size_t len,
                             const uint32_t **px_out, uint32_t *w_out,
                             uint32_t *h_out);

/* Decode data:image/svg+xml (base64 or percent-encoded/raw UTF-8) into a
 * shared lazy ARGB32 scratch buffer. Returns 1 on success. */
int browser_svg_decode_data_uri(const char *uri, size_t uri_len,
                                const uint32_t **px_out, uint32_t *w_out,
                                uint32_t *h_out);

#endif /* CAPYOS_CAPYGFX_BROWSER_SVG_H */

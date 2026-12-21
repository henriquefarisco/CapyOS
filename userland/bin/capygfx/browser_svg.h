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

#endif /* CAPYOS_CAPYGFX_BROWSER_SVG_H */

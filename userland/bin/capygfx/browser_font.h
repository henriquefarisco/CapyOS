/*
 * userland/bin/capygfx/browser_font.h — Proportional anti-aliased Noto Sans
 * rasterizer for CapyBrowser (CPYF v2 pack: 12, 14, 14-bold, 20 px native +
 * smooth scaling for 16, 24, 26, 36 px headings). Falls back to 8x8 bitmap in
 * host tests that link without browser_font_blob.S.
 */
#ifndef CAPYOS_CAPYGFX_BROWSER_FONT_H
#define CAPYOS_CAPYGFX_BROWSER_FONT_H

#include <stddef.h>
#include <stdint.h>

/* Return 1 when the embedded CPYF v2 Noto Sans pack is present and valid. */
int browser_font_available(void);

/* Measure pixel advance width of UTF-8 slice s[0..len) at font_size/bold. */
uint32_t browser_font_measure(const char *s, size_t len, uint32_t font_size,
                              int bold);

/* Return line height in pixels for font_size. */
uint32_t browser_font_line_height(uint32_t font_size);

/* Return baseline ascent in pixels for font_size. */
uint32_t browser_font_ascent(uint32_t font_size);

/* Alpha-blend UTF-8 slice s[0..len) onto ARGB32 buffer `out` (ow x oh),
 * top-left corner at (x, y), clipped horizontally to `max_x` and buffer edges.
 * If mask_password is non-zero, renders '*' for every codepoint.
 * Returns total horizontal advance in pixels. */
int32_t browser_font_draw(uint32_t *out, uint32_t ow, uint32_t oh, int32_t x,
                          int32_t y, int32_t max_x, const char *s, size_t len,
                          uint32_t font_size, int bold, uint32_t argb,
                          uint8_t alpha, int mask_password);

/* Draw a NUL-terminated UTF-8 string (convenience for toolbar/UI). */
int32_t browser_font_draw_cstr(uint32_t *out, uint32_t ow, uint32_t oh,
                               int32_t x, int32_t y, int32_t max_x,
                               const char *utf8, uint32_t font_size, int bold,
                               uint32_t argb);

/* Measure NUL-terminated UTF-8 string width in pixels. */
uint32_t browser_font_measure_cstr(const char *utf8, uint32_t font_size,
                                   int bold);

#endif /* CAPYOS_CAPYGFX_BROWSER_FONT_H */

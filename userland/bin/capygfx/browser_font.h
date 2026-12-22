/*
 * userland/bin/capygfx/browser_font.h — Proportional anti-aliased Noto Sans
 * rasterizer + styled Unicode shaping/bidi/TTF @font-face integration
 * (Etapa 16B / P06). Zero malloc; preserves legacy CPYF v2 API signatures.
 */
#ifndef CAPYOS_CAPYGFX_BROWSER_FONT_H
#define CAPYOS_CAPYGFX_BROWSER_FONT_H

#include <stddef.h>
#include <stdint.h>

/* Return 1 when embedded or external CPYF v2 Noto Sans pack is valid. */
int browser_font_available(void);

/* Bind an external in-memory CPYF v2 pack (e.g. /system/share/fonts/noto_sans.bin
 * or host test fixture). Pass NULL,0 to restore embedded blob fallback. */
void browser_font_set_external_pack(const uint8_t *data, size_t size);

/* Clear evictable glyph/face metrics caches so they can rebuild cleanly. */
void browser_font_cache_clear(void);

/* Return 1 if codepoint has an exact glyph in embedded pack or loaded TTF. */
int browser_font_has_glyph(uint32_t cp, int bold, int italic);

/* Measure pixel advance width of UTF-8 slice s[0..len) at font_size/bold. */
uint32_t browser_font_measure(const char *s, size_t len, uint32_t font_size,
                              int bold);

/* Measure shaped width in 26.6 fixed-point pixels (1/64 px) supporting
 * fractional zoom, combining composition, bidi runs, italic, and TTF faces. */
int32_t browser_font_measure_q6(const char *s, size_t len, uint32_t size_q6,
                                int bold, int italic, uint8_t *out_missing);

/* Return line height / ascent in integer pixels for font_size. */
uint32_t browser_font_line_height(uint32_t font_size);
uint32_t browser_font_ascent(uint32_t font_size);

/* Styled Unicode draw (combining composition, RTL reorder, italic native/shear,
 * identifiable .notdef box for missing glyphs, and dynamic @font-face TTF). */
int32_t browser_font_draw_styled(uint32_t *out, uint32_t ow, uint32_t oh,
                                 int32_t x, int32_t y, int32_t cx0,
                                 int32_t cy0, int32_t cx1, int32_t cy1,
                                 const char *s, size_t len, uint32_t size_q6,
                                 int bold, int italic, uint32_t argb,
                                 uint8_t alpha, int mask_password,
                                 uint8_t *out_missing);

/* Alpha-blend UTF-8 slice s[0..len) onto ARGB32 buffer `out` (ow x oh). */
int32_t browser_font_draw(uint32_t *out, uint32_t ow, uint32_t oh, int32_t x,
                          int32_t y, int32_t max_x, const char *s, size_t len,
                          uint32_t font_size, int bold, uint32_t argb,
                          uint8_t alpha, int mask_password);

/* Same as browser_font_draw, additionally clipped to [cx0,cx1) x [cy0,cy1). */
int32_t browser_font_draw_clipped(uint32_t *out, uint32_t ow, uint32_t oh,
                                  int32_t x, int32_t y, int32_t cx0,
                                  int32_t cy0, int32_t cx1, int32_t cy1,
                                  const char *s, size_t len, uint32_t font_size,
                                  int bold, uint32_t argb, uint8_t alpha,
                                  int mask_password);

/* Draw / measure a NUL-terminated UTF-8 string (convenience for toolbar/UI). */
int32_t browser_font_draw_cstr(uint32_t *out, uint32_t ow, uint32_t oh,
                               int32_t x, int32_t y, int32_t max_x,
                               const char *utf8, uint32_t font_size, int bold,
                               uint32_t argb);
uint32_t browser_font_measure_cstr(const char *utf8, uint32_t font_size,
                                   int bold);

#endif /* CAPYOS_CAPYGFX_BROWSER_FONT_H */

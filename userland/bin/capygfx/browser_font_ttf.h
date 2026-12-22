#ifndef CAPYOS_CAPYGFX_BROWSER_FONT_TTF_H
#define CAPYOS_CAPYGFX_BROWSER_FONT_TTF_H

/*
 * Bounds-checked freestanding C11 TrueType (sfnt) loader, @font-face registry,
 * and AA scanline rasterizer (Etapa 16B / P06). Zero malloc, zero stdio,
 * zero external dependencies. Rejects truncated/malformed TTF and compressed
 * WOFF2 streams explicitly without blocking fallback text rendering.
 */

#include <stddef.h>
#include <stdint.h>

#define CAPY_FONT_OK              0
#define CAPY_FONT_ERR_INVAL       (-1)
#define CAPY_FONT_ERR_TRUNC       (-2)
#define CAPY_FONT_ERR_WOFF2_UNSUP (-3)
#define CAPY_FONT_ERR_FORMAT      (-4)
#define CAPY_FONT_ERR_FULL        (-5)

#define CAPY_FONT_MAX_FACES 8u

struct capy_ttf_face {
  uint8_t active;
  char family[64];
  uint16_t weight;
  uint8_t italic;
  uint8_t index_to_loc_fmt;
  const uint8_t *data;
  size_t size;
  uint16_t units_per_em;
  int16_t ascender;
  int16_t descender;
  int16_t line_gap;
  uint16_t num_glyphs;
  uint16_t num_hmetrics;
  uint32_t cmap_off;
  uint32_t cmap_len;
  uint32_t hmtx_off;
  uint32_t hmtx_len;
  uint32_t loca_off;
  uint32_t loca_len;
  uint32_t glyf_off;
  uint32_t glyf_len;
};

/* Parse and validate an in-memory sfnt/TTF payload (caller keeps bytes alive
 * while registered). Returns 0 on success or CAPY_FONT_ERR_* on error. */
int browser_font_ttf_parse(const uint8_t *data, size_t size,
                           struct capy_ttf_face *out);

/* Register a parsed @font-face in the bounded registry (returns slot >= 0 or
 * negative error). Duplicate (family, weight, italic) replaces existing slot. */
int browser_font_ttf_register(const char *family, uint16_t weight,
                              uint8_t italic, const uint8_t *data, size_t size);

/* Remove all registered @font-face entries and flush glyph raster cache. */
void browser_font_ttf_clear(void);
void browser_font_ttf_cache_clear(void);

/* Return best matching registered face index for (family, weight, italic), or
 * -1 if none. Pass family=NULL to match any face containing codepoint `cp`. */
int browser_font_ttf_find_face(const char *family, uint16_t weight,
                               uint8_t italic, uint32_t cp);

/* Map Unicode scalar to glyph ID using cmap format 12 (preferred) or 4.
 * Returns 0 (.notdef) if absent. */
uint16_t browser_font_ttf_glyph_id(const struct capy_ttf_face *face,
                                   uint32_t cp);

/* Return advance width of glyph `gid` at size_q6 (1/64 px) in 26.6 px units. */
int32_t browser_font_ttf_advance_q6(const struct capy_ttf_face *face,
                                    uint16_t gid, uint32_t size_q6);

/* Return face ascent/descent/line-height at size_q6 in 26.6 px units. */
void browser_font_ttf_metrics_q6(const struct capy_ttf_face *face,
                                 uint32_t size_q6, int32_t *ascent_q6,
                                 int32_t *descent_q6, int32_t *lh_q6);

/* Rasterize glyph `gid` at size_q6 (clipped to max 64x64 glyph bitmap) and
 * alpha-blend onto ARGB32 surface `out`. Returns 1 if drawn, 0 if empty. */
int browser_font_ttf_draw_glyph(const struct capy_ttf_face *face, uint16_t gid,
                                uint32_t size_q6, int synth_italic,
                                uint32_t *out, uint32_t ow, uint32_t oh,
                                int32_t pen_x, int32_t baseline_y,
                                int32_t cx0, int32_t cy0,
                                int32_t cx1, int32_t cy1,
                                uint32_t argb, uint8_t alpha);

const struct capy_ttf_face *browser_font_ttf_get_face(int slot);

#endif /* CAPYOS_CAPYGFX_BROWSER_FONT_TTF_H */

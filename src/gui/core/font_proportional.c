#include "gui/core/internal/compositor_v2_internal.h"
#include "gui/font.h"

#define FONT_HEADER_BYTES 12u
#define FONT_FACE_HDR_BYTES 12u
#define FONT_GLYPH_METRIC_BYTES 12u
#define FONT_GLYPH_TOTAL 207u

static const uint16_t k_extra_cps[16] = {
    0x2022u, /* bullet */
    0x2014u, /* em dash */
    0x2013u, /* en dash */
    0x2026u, /* ellipsis */
    0x203Au, /* rsaquo */
    0x2039u, /* lsaquo */
    0x25A1u, /* white square */
    0x2191u, /* up arrow */
    0x2193u, /* down arrow */
    0x21B5u, /* return arrow */
    0x2190u, /* left arrow */
    0x2192u, /* right arrow */
    0x2265u, /* >= */
    0x2264u, /* <= */
    0x2212u, /* minus */
    0x2248u, /* approx */
};

static uint16_t rd_u16(const uint8_t *p) {
  return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd_u32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}

static size_t font_pack_size(void) {
  if (!capyos_font_noto_pack_start || !capyos_font_noto_pack_end) return 0u;
  if ((uintptr_t)capyos_font_noto_pack_end <=
      (uintptr_t)capyos_font_noto_pack_start)
    return 0u;
  return (size_t)((uintptr_t)capyos_font_noto_pack_end -
                  (uintptr_t)capyos_font_noto_pack_start);
}

static int font_pack_valid(const uint8_t **out_pack, size_t *out_size,
                           uint16_t *out_faces, uint16_t *out_glyphs) {
  size_t sz = font_pack_size();
  if (sz < FONT_HEADER_BYTES) return 0;
  const uint8_t *p = capyos_font_noto_pack_start;
  if (p[0] != 'C' || p[1] != 'P' || p[2] != 'Y' || p[3] != 'F') return 0;
  uint16_t ver = rd_u16(p + 4);
  uint16_t faces = rd_u16(p + 6);
  uint16_t glyphs = rd_u16(p + 8);
  if ((ver != 1u && ver != 2u) || faces == 0u || glyphs != FONT_GLYPH_TOTAL)
    return 0;
  if (sz < FONT_HEADER_BYTES + (size_t)faces * FONT_FACE_HDR_BYTES) return 0;
  if (out_pack) *out_pack = p;
  if (out_size) *out_size = sz;
  if (out_faces) *out_faces = faces;
  if (out_glyphs) *out_glyphs = glyphs;
  return 1;
}

static uint32_t utf8_next(const char **p) {
  const uint8_t *s = (const uint8_t *)(*p);
  uint8_t c0 = s[0];
  if (c0 == 0u) return 0u;
  if (c0 < 0x80u) {
    *p += 1;
    return c0;
  }
  if ((c0 & 0xE0u) == 0xC0u && (s[1] & 0xC0u) == 0x80u) {
    uint32_t cp = ((uint32_t)(c0 & 0x1Fu) << 6) | (uint32_t)(s[1] & 0x3Fu);
    *p += 2;
    return cp;
  }
  if ((c0 & 0xF0u) == 0xE0u && (s[1] & 0xC0u) == 0x80u &&
      (s[2] & 0xC0u) == 0x80u) {
    uint32_t cp = ((uint32_t)(c0 & 0x0Fu) << 12) |
                  ((uint32_t)(s[1] & 0x3Fu) << 6) |
                  (uint32_t)(s[2] & 0x3Fu);
    *p += 3;
    return cp;
  }
  if ((c0 & 0xF8u) == 0xF0u && (s[1] & 0xC0u) == 0x80u &&
      (s[2] & 0xC0u) == 0x80u && (s[3] & 0xC0u) == 0x80u) {
    *p += 4;
    return '?';
  }
  *p += 1;
  return '?';
}

static int codepoint_to_slot(uint32_t cp) {
  if (cp >= 32u && cp <= 126u) return (int)(cp - 32u);
  if (cp >= 160u && cp <= 255u) return (int)(95u + (cp - 160u));
  for (uint32_t i = 0u; i < 16u; ++i) {
    if (k_extra_cps[i] == cp) return (int)(191u + i);
  }
  return 0; /* space fallback */
}

static uint32_t measure_fallback(const char *utf8) {
  uint32_t count = 0u;
  const char *p = utf8;
  while (p && *p) {
    (void)utf8_next(&p);
    count++;
  }
  return count * 8u;
}

void comp2_font_init(void) {
  font_init();
}

int comp2_font_available(void) {
  return font_pack_valid(NULL, NULL, NULL, NULL);
}

uint32_t comp2_text_line_height(uint8_t role) {
  const uint8_t *pack = NULL;
  size_t sz = 0u;
  uint16_t faces = 0u;
  if (!font_pack_valid(&pack, &sz, &faces, NULL)) return 16u;
  if (role >= faces) role = 0u;
  const uint8_t *fh = pack + FONT_HEADER_BYTES + (size_t)role * FONT_FACE_HDR_BYTES;
  return (uint32_t)fh[1];
}

uint32_t comp2_measure_text(uint8_t role, const char *utf8) {
  if (!utf8 || !*utf8) return 0u;
  const uint8_t *pack = NULL;
  size_t sz = 0u;
  uint16_t faces = 0u;
  if (!font_pack_valid(&pack, &sz, &faces, NULL)) return measure_fallback(utf8);
  if (role >= faces) role = CAPY_FONT_BODY;
  if (role >= faces) role = 0u;

  const uint8_t *fh = pack + FONT_HEADER_BYTES + (size_t)role * FONT_FACE_HDR_BYTES;
  uint32_t metrics_off = rd_u32(fh + 4);
  if ((size_t)metrics_off + FONT_GLYPH_TOTAL * FONT_GLYPH_METRIC_BYTES > sz)
    return measure_fallback(utf8);

  int32_t pen_x = 0;
  int32_t max_right = 0;
  const char *p = utf8;
  while (*p) {
    uint32_t cp = utf8_next(&p);
    if (cp == 0u) break;
    int slot = codepoint_to_slot(cp);
    const uint8_t *gm =
        pack + metrics_off + (size_t)slot * FONT_GLYPH_METRIC_BYTES;
    uint8_t gw = gm[0];
    int8_t bx = (int8_t)gm[2];
    if (gw > 0u) {
      int32_t right = pen_x + (int32_t)bx + (int32_t)gw;
      if (right > max_right) max_right = right;
    }
    pen_x += (int32_t)gm[4];
  }
  return (max_right > pen_x) ? (uint32_t)max_right
                             : (pen_x > 0 ? (uint32_t)pen_x : 0u);
}

static void draw_fallback_text(struct gui_surface *dst,
                               const struct gui_rect *clip, int32_t x,
                               int32_t y, const char *utf8, uint32_t color_rgb) {
  const struct font *f = font_default();
  if (!f || !f->data || !dst || !dst->pixels) return;
  const char *p = utf8;
  int32_t pen_x = x;
  while (p && *p) {
    uint32_t cp = utf8_next(&p);
    if (cp == 0u) break;
    char ch = (cp >= 32u && cp <= 255u) ? (char)cp : '?';
    if ((uint8_t)ch < f->first_char || (uint8_t)ch > f->last_char) ch = '?';
    const uint8_t *g =
        f->data + ((uint32_t)(uint8_t)ch - f->first_char) * f->bytes_per_glyph;
    for (uint32_t r = 0u; r < f->glyph_height; ++r) {
      int32_t py = y + (int32_t)r;
      if (py < 0 || (uint32_t)py >= dst->height) continue;
      if (clip && (py < clip->y || py >= clip->y + (int32_t)clip->height))
        continue;
      uint32_t *line = dst->pixels + (size_t)py * (dst->pitch / 4u);
      uint8_t bits = g[r];
      for (uint32_t c = 0u; c < 8u; ++c) {
        if (!(bits & (uint8_t)(0x80u >> c))) continue;
        int32_t px = pen_x + (int32_t)c;
        if (px < 0 || (uint32_t)px >= dst->width) continue;
        if (clip && (px < clip->x || px >= clip->x + (int32_t)clip->width))
          continue;
        line[px] = color_rgb & 0x00FFFFFFu;
      }
    }
    pen_x += 8;
  }
}

void comp2_draw_text(struct gui_surface *dst, const struct gui_rect *clip,
                     int32_t x, int32_t y, uint8_t role, const char *utf8,
                     uint32_t color_rgb, uint8_t alpha) {
  if (!dst || !dst->pixels || !utf8 || !*utf8 || alpha == 0u) return;
  const uint8_t *pack = NULL;
  size_t sz = 0u;
  uint16_t faces = 0u;
  if (!font_pack_valid(&pack, &sz, &faces, NULL)) {
    draw_fallback_text(dst, clip, x, y, utf8, color_rgb);
    return;
  }
  if (role >= faces) role = CAPY_FONT_BODY;
  if (role >= faces) role = 0u;

  const uint8_t *fh = pack + FONT_HEADER_BYTES + (size_t)role * FONT_FACE_HDR_BYTES;
  uint32_t metrics_off = rd_u32(fh + 4);
  uint32_t bitmap_off = rd_u32(fh + 8);
  if ((size_t)metrics_off + FONT_GLYPH_TOTAL * FONT_GLYPH_METRIC_BYTES > sz ||
      bitmap_off > sz) {
    draw_fallback_text(dst, clip, x, y, utf8, color_rgb);
    return;
  }

  uint16_t ver = rd_u16(pack + 4);
  uint32_t pitch_px = dst->pitch / 4u;
  int32_t pen_x = x;
  const char *p = utf8;
  while (*p) {
    uint32_t cp = utf8_next(&p);
    if (cp == 0u) break;
    int slot = codepoint_to_slot(cp);
    const uint8_t *gm =
        pack + metrics_off + (size_t)slot * FONT_GLYPH_METRIC_BYTES;
    uint8_t gw = gm[0];
    uint8_t gh = gm[1];
    int8_t bx = (int8_t)gm[2];
    int8_t by = (int8_t)gm[3];
    uint8_t adv = gm[4];
    uint32_t rel_off = rd_u32(gm + 8);

    if (gw > 0u && gh > 0u) {
      size_t need_bytes = (ver >= 2u) ? ((size_t)gw * (size_t)gh)
                                      : (((size_t)gw * (size_t)gh + 1u) / 2u);
      size_t bmp_abs = (size_t)bitmap_off + (size_t)rel_off;
      if (bmp_abs + need_bytes <= sz) {
        const uint8_t *bmp = pack + bmp_abs;
        struct gui_rect gbox = {pen_x + (int32_t)bx, y + (int32_t)by, gw, gh};
        struct gui_rect area;
        if (comp2_surface_clip(dst, clip, &gbox, &area)) {
          uint32_t c_rb = color_rgb & 0x00FF00FFu;
          uint32_t c_g = (color_rgb >> 8) & 0xFFu;
          for (uint32_t row = 0u; row < area.height; ++row) {
            int32_t gy = area.y + (int32_t)row;
            uint32_t sy = (uint32_t)(gy - gbox.y);
            uint32_t *line = dst->pixels + (size_t)gy * pitch_px;
            for (uint32_t col = 0u; col < area.width; ++col) {
              int32_t gx = area.x + (int32_t)col;
              uint32_t sx = (uint32_t)(gx - gbox.x);
              uint32_t pidx = sy * gw + sx;
              uint8_t cov;
              if (ver >= 2u) {
                cov = bmp[pidx];
              } else {
                uint8_t byte = bmp[pidx / 2u];
                uint8_t a4 =
                    (pidx & 1u) ? (byte & 0x0Fu) : (uint8_t)(byte >> 4);
                cov = (uint8_t)(a4 * 17u);
              }
              if (cov == 0u) continue;
              uint32_t a = (alpha == 255u)
                               ? cov
                               : (((uint32_t)alpha * (uint32_t)cov + 127u) / 255u);
              if (a == 0u) continue;
              if (a >= 255u) {
                line[gx] = color_rgb & 0x00FFFFFFu;
              } else {
                uint32_t d = line[gx];
                uint32_t inv = 256u - a;
                uint32_t rb =
                    (((d & 0x00FF00FFu) * inv + c_rb * a) >> 8) & 0x00FF00FFu;
                uint32_t gch =
                    ((((d >> 8) & 0xFFu) * inv + c_g * a) >> 8) & 0xFFu;
                line[gx] = rb | (gch << 8);
              }
            }
          }
        }
      }
    }
    pen_x += (int32_t)adv;
  }
}

void comp2_draw_text_ellipsized(struct gui_surface *dst,
                                const struct gui_rect *clip, int32_t x,
                                int32_t y, uint32_t max_w, uint8_t role,
                                const char *utf8, uint32_t color_rgb,
                                uint8_t alpha) {
  if (!utf8 || !*utf8 || max_w == 0u) return;
  if (comp2_measure_text(role, utf8) <= max_w) {
    comp2_draw_text(dst, clip, x, y, role, utf8, color_rgb, alpha);
    return;
  }
  const uint32_t ell_w = comp2_measure_text(role, "...");
  if (max_w <= ell_w) {
    comp2_draw_text(dst, clip, x, y, role, "...", color_rgb, alpha);
    return;
  }
  char buf[256];
  size_t bi = 0u;
  const char *p = utf8;
  while (*p && bi + 8u < sizeof(buf)) {
    const char *prev = p;
    (void)utf8_next(&p);
    size_t clen = (size_t)(p - prev);
    if (bi + clen + 4u >= sizeof(buf)) break;
    for (size_t k = 0u; k < clen; ++k) buf[bi + k] = prev[k];
    buf[bi + clen] = '.';
    buf[bi + clen + 1u] = '.';
    buf[bi + clen + 2u] = '.';
    buf[bi + clen + 3u] = '\0';
    if (comp2_measure_text(role, buf) > max_w) break;
    bi += clen;
  }
  buf[bi++] = '.';
  buf[bi++] = '.';
  buf[bi++] = '.';
  buf[bi] = '\0';
  comp2_draw_text(dst, clip, x, y, role, buf, color_rgb, alpha);
}

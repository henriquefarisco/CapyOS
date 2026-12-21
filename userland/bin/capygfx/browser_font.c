/*
 * userland/bin/capygfx/browser_font.c — Proportional anti-aliased Noto Sans
 * rasterizer over embedded CPYF v2 font_noto_pack.bin (zero malloc).
 */
#include "browser_font.h"

#define BF_HDR_BYTES 12u
#define BF_FACE_BYTES 12u
#define BF_GLYPH_BYTES 12u
#define BF_GLYPH_TOTAL 207u

#ifdef CAPYOS_HAVE_BROWSER_FONT_BLOB
extern const uint8_t capybrowser_font_noto_start[];
extern const uint8_t capybrowser_font_noto_end[];
#endif

extern const uint8_t font8x8_basic[128][8];

static const uint16_t k_bf_extra_cps[16] = {
    0x2022u, 0x2014u, 0x2013u, 0x2026u, 0x203Au, 0x2039u, 0x25A1u, 0x2191u,
    0x2193u, 0x21B5u, 0x2190u, 0x2192u, 0x2265u, 0x2264u, 0x2212u, 0x2248u,
};

static uint16_t bf_rd16(const uint8_t *p) {
  return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t bf_rd32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}

static int bf_pack(const uint8_t **out_p, size_t *out_sz, uint16_t *out_faces) {
#ifdef CAPYOS_HAVE_BROWSER_FONT_BLOB
  const uint8_t *p = capybrowser_font_noto_start;
  uintptr_t s = (uintptr_t)capybrowser_font_noto_start;
  uintptr_t e = (uintptr_t)capybrowser_font_noto_end;
  size_t sz = (e > s) ? (size_t)(e - s) : 0u;
  uint16_t ver, faces, glyphs;
  if (sz < BF_HDR_BYTES) return 0;
  if (p[0] != 'C' || p[1] != 'P' || p[2] != 'Y' || p[3] != 'F') return 0;
  ver = bf_rd16(p + 4);
  faces = bf_rd16(p + 6);
  glyphs = bf_rd16(p + 8);
  if ((ver != 1u && ver != 2u) || faces == 0u || glyphs != BF_GLYPH_TOTAL)
    return 0;
  if (sz < BF_HDR_BYTES + (size_t)faces * BF_FACE_BYTES) return 0;
  if (out_p) *out_p = p;
  if (out_sz) *out_sz = sz;
  if (out_faces) *out_faces = faces;
  return 1;
#else
  (void)out_p;
  (void)out_sz;
  (void)out_faces;
  return 0;
#endif
}

int browser_font_available(void) { return bf_pack(NULL, NULL, NULL); }

/* Decode one UTF-8 codepoint from s[*pos..len). */
static uint32_t bf_utf8_next(const char *s, size_t len, size_t *pos) {
  uint8_t c0;
  if (*pos >= len) return 0u;
  c0 = (uint8_t)s[(*pos)++];
  if (c0 < 0x80u) return c0;
  if ((c0 & 0xE0u) == 0xC0u && *pos < len) {
    uint8_t c1 = (uint8_t)s[*pos];
    if ((c1 & 0xC0u) == 0x80u) {
      (*pos)++;
      return ((uint32_t)(c0 & 0x1Fu) << 6) | (uint32_t)(c1 & 0x3Fu);
    }
  }
  if ((c0 & 0xF0u) == 0xE0u && *pos + 1u < len) {
    uint8_t c1 = (uint8_t)s[*pos];
    uint8_t c2 = (uint8_t)s[*pos + 1u];
    if ((c1 & 0xC0u) == 0x80u && (c2 & 0xC0u) == 0x80u) {
      (*pos) += 2u;
      return ((uint32_t)(c0 & 0x0Fu) << 12) | ((uint32_t)(c1 & 0x3Fu) << 6) |
             (uint32_t)(c2 & 0x3Fu);
    }
  }
  if ((c0 & 0xF8u) == 0xF0u && *pos + 2u < len) {
    uint8_t c1 = (uint8_t)s[*pos];
    uint8_t c2 = (uint8_t)s[*pos + 1u];
    uint8_t c3 = (uint8_t)s[*pos + 2u];
    if ((c1 & 0xC0u) == 0x80u && (c2 & 0xC0u) == 0x80u &&
        (c3 & 0xC0u) == 0x80u) {
      (*pos) += 3u;
      return 0x25A1u;
    }
  }
  return '?';
}

static int bf_cp_slot(uint32_t cp) {
  size_t i;
  if (cp == 0xA0u) return 0; /* nbsp -> space */
  if (cp == 0x2018u || cp == 0x2019u) return (int)('\'' - 32u);
  if (cp == 0x201Cu || cp == 0x201Du) return (int)('"' - 32u);
  if (cp >= 32u && cp <= 126u) return (int)(cp - 32u);
  if (cp >= 160u && cp <= 255u) return (int)(95u + (cp - 160u));
  for (i = 0u; i < 16u; ++i) {
    if (k_bf_extra_cps[i] == cp) return (int)(191u + i);
  }
  if (cp == 0x25B6u) return (int)('>' - 32u); /* play triangle fallback */
  return 0;
}

/* Choose native face + fixed-point scale (16.16 -> 256 = 1.0x) and synthetic
 * bold flag. Face map: 0=12px, 1=14px reg, 2=14px bold, 3=20px. */
static void bf_pick_face(uint32_t font_size, int bold, uint16_t faces,
                         uint32_t *face_out, uint32_t *scale256_out,
                         int *synth_bold_out) {
  uint32_t fs = font_size ? font_size : 14u;
  uint32_t face = 1u;
  uint32_t base_px = 14u;
  int synth = 0;
  if (fs <= 12u) {
    face = 0u;
    base_px = 12u;
    synth = bold;
  } else if (fs <= 15u) {
    face = (bold && faces > 2u) ? 2u : 1u;
    base_px = 14u;
    synth = (bold && face != 2u);
  } else if (fs <= 18u) {
    face = (faces > 3u) ? 3u : 1u;
    base_px = (face == 3u) ? 20u : 14u;
    synth = bold;
  } else {
    face = (faces > 3u) ? 3u : 1u;
    base_px = (face == 3u) ? 20u : 14u;
    synth = bold;
  }
  if (face >= faces) face = 0u;
  *face_out = face;
  *scale256_out = (fs * 256u + base_px / 2u) / base_px;
  if (*scale256_out < 128u) *scale256_out = 128u;
  if (*scale256_out > 1024u) *scale256_out = 1024u;
  *synth_bold_out = synth;
}

uint32_t browser_font_line_height(uint32_t font_size) {
  const uint8_t *pack = NULL;
  size_t sz = 0u;
  uint16_t faces = 0u;
  uint32_t face = 0u, scale = 256u;
  int synth = 0;
  if (!bf_pack(&pack, &sz, &faces)) return font_size ? font_size + 4u : 16u;
  bf_pick_face(font_size, 0, faces, &face, &scale, &synth);
  {
    const uint8_t *fh = pack + BF_HDR_BYTES + (size_t)face * BF_FACE_BYTES;
    uint32_t lh = (uint32_t)fh[1];
    return (lh * scale + 128u) >> 8;
  }
}

uint32_t browser_font_ascent(uint32_t font_size) {
  const uint8_t *pack = NULL;
  size_t sz = 0u;
  uint16_t faces = 0u;
  uint32_t face = 0u, scale = 256u;
  int synth = 0;
  if (!bf_pack(&pack, &sz, &faces)) return font_size ? font_size : 12u;
  bf_pick_face(font_size, 0, faces, &face, &scale, &synth);
  {
    const uint8_t *fh = pack + BF_HDR_BYTES + (size_t)face * BF_FACE_BYTES;
    uint32_t asc = (uint32_t)fh[2];
    return (asc * scale + 128u) >> 8;
  }
}

uint32_t browser_font_measure(const char *s, size_t len, uint32_t font_size,
                              int bold) {
  const uint8_t *pack = NULL;
  size_t sz = 0u, pos = 0u;
  uint16_t faces = 0u;
  uint32_t face = 0u, scale = 256u;
  int synth = 0;
  int32_t pen = 0;
  if (!s || len == 0u) return 0u;
  if (!bf_pack(&pack, &sz, &faces)) {
    uint32_t cnt = 0u;
    while (pos < len) {
      (void)bf_utf8_next(s, len, &pos);
      cnt++;
    }
    return cnt * (font_size >= 18u ? 10u : 8u);
  }
  bf_pick_face(font_size, bold, faces, &face, &scale, &synth);
  {
    const uint8_t *fh = pack + BF_HDR_BYTES + (size_t)face * BF_FACE_BYTES;
    uint32_t moff = bf_rd32(fh + 4);
    if ((size_t)moff + BF_GLYPH_TOTAL * BF_GLYPH_BYTES > sz) return 0u;
    while (pos < len) {
      uint32_t cp = bf_utf8_next(s, len, &pos);
      int slot = bf_cp_slot(cp);
      const uint8_t *gm = pack + moff + (size_t)slot * BF_GLYPH_BYTES;
      uint32_t adv = (uint32_t)gm[4];
      uint32_t sadv = (scale == 256u) ? adv : ((adv * scale + 128u) >> 8);
      if (adv > 0u && sadv == 0u) sadv = 1u;
      pen += (int32_t)sadv + (synth ? 1 : 0);
    }
  }
  return pen > 0 ? (uint32_t)pen : 0u;
}

static void bf_blend_px(uint32_t *line, int32_t gx, uint32_t color_rgb,
                        uint32_t a) {
  if (a == 0u) return;
  if (a >= 255u) {
    line[gx] = 0xFF000000u | (color_rgb & 0x00FFFFFFu);
  } else {
    uint32_t d = line[gx];
    uint32_t inv = 256u - a;
    uint32_t c_rb = color_rgb & 0x00FF00FFu;
    uint32_t c_g = (color_rgb >> 8) & 0xFFu;
    uint32_t rb = (((d & 0x00FF00FFu) * inv + c_rb * a) >> 8) & 0x00FF00FFu;
    uint32_t gch = ((((d >> 8) & 0xFFu) * inv + c_g * a) >> 8) & 0xFFu;
    line[gx] = 0xFF000000u | rb | (gch << 8);
  }
}

static uint8_t bf_sample_glyph(const uint8_t *bmp, uint16_t ver, uint32_t gw,
                               uint32_t gh, uint32_t sx, uint32_t sy) {
  uint32_t pidx;
  if (sx >= gw || sy >= gh) return 0u;
  pidx = sy * gw + sx;
  if (ver >= 2u) return bmp[pidx];
  {
    uint8_t byte = bmp[pidx / 2u];
    uint8_t a4 = (pidx & 1u) ? (byte & 0x0Fu) : (uint8_t)(byte >> 4);
    return (uint8_t)(a4 * 17u);
  }
}

static int32_t bf_draw_fallback(uint32_t *out, uint32_t ow, uint32_t oh,
                                int32_t x, int32_t y, int32_t cx0, int32_t cy0,
                                int32_t cx1, int32_t cy1, const char *s,
                                size_t len, uint32_t argb, uint8_t alpha,
                                int mask_password) {
  size_t pos = 0u;
  int32_t pen = x;
  while (pos < len && pen < cx1 && pen < (int32_t)ow) {
    uint32_t cp = bf_utf8_next(s, len, &pos);
    uint8_t ch = mask_password ? '*' : ((cp < 128u && cp >= 32u) ? (uint8_t)cp : '?');
    const uint8_t *g = font8x8_basic[ch];
    uint32_t r, c;
    for (r = 0u; r < 8u; ++r) {
      int32_t py = y + (int32_t)r;
      uint32_t *line;
      if (py < cy0 || py >= cy1 || py < 0 || py >= (int32_t)oh) continue;
      line = out + (size_t)py * ow;
      for (c = 0u; c < 8u; ++c) {
        int32_t px = pen + (int32_t)c;
        if (px < cx0 || px >= cx1 || px < 0 || px >= (int32_t)ow) continue;
        if (g[r] & (uint8_t)(0x80u >> c)) bf_blend_px(line, px, argb, alpha);
      }
    }
    pen += 8;
  }
  return pen - x;
}

int32_t browser_font_draw_clipped(uint32_t *out, uint32_t ow, uint32_t oh,
                                  int32_t x, int32_t y, int32_t cx0,
                                  int32_t cy0, int32_t cx1, int32_t cy1,
                                  const char *s, size_t len, uint32_t font_size,
                                  int bold, uint32_t argb, uint8_t alpha,
                                  int mask_password) {
  const uint8_t *pack = NULL;
  size_t sz = 0u, pos = 0u;
  uint16_t faces = 0u, ver;
  uint32_t face = 0u, scale = 256u;
  int synth = 0;
  int32_t pen = x;
  if (!out || ow == 0u || oh == 0u || !s || len == 0u || alpha == 0u) return 0;
  if (cx0 < 0) cx0 = 0;
  if (cy0 < 0) cy0 = 0;
  if (cx1 > (int32_t)ow) cx1 = (int32_t)ow;
  if (cy1 > (int32_t)oh) cy1 = (int32_t)oh;
  if (cx1 <= cx0 || cy1 <= cy0) return 0;
  if (!bf_pack(&pack, &sz, &faces)) {
    return bf_draw_fallback(out, ow, oh, x, y, cx0, cy0, cx1, cy1, s, len, argb,
                            alpha, mask_password);
  }
  ver = bf_rd16(pack + 4);
  bf_pick_face(font_size, bold, faces, &face, &scale, &synth);
  {
    const uint8_t *fh = pack + BF_HDR_BYTES + (size_t)face * BF_FACE_BYTES;
    uint32_t moff = bf_rd32(fh + 4);
    uint32_t boff = bf_rd32(fh + 8);
    if ((size_t)moff + BF_GLYPH_TOTAL * BF_GLYPH_BYTES > sz || boff > sz)
      return 0;
    while (pos < len) {
      uint32_t cp = bf_utf8_next(s, len, &pos);
      int slot;
      const uint8_t *gm;
      uint32_t gw, gh, adv, rel, sadv;
      int32_t bx, by;
      if (mask_password) cp = '*';
      slot = bf_cp_slot(cp);
      gm = pack + moff + (size_t)slot * BF_GLYPH_BYTES;
      gw = gm[0];
      gh = gm[1];
      bx = (int8_t)gm[2];
      by = (int8_t)gm[3];
      adv = gm[4];
      rel = bf_rd32(gm + 8);
      sadv = (scale == 256u) ? adv : ((adv * scale + 128u) >> 8);
      if (adv > 0u && sadv == 0u) sadv = 1u;
      if (pen >= cx1) break;

      if (gw > 0u && gh > 0u) {
        size_t need = (ver >= 2u) ? ((size_t)gw * gh) : (((size_t)gw * gh + 1u) / 2u);
        size_t abs_off = (size_t)boff + (size_t)rel;
        if (abs_off + need <= sz) {
          const uint8_t *bmp = pack + abs_off;
          if (scale == 256u) {
            int32_t gx0 = pen + bx;
            int32_t gy0 = y + by;
            uint32_t ry, rx;
            for (ry = 0u; ry < gh; ++ry) {
              int32_t py = gy0 + (int32_t)ry;
              uint32_t *line;
              if (py < cy0 || py >= cy1) continue;
              line = out + (size_t)py * ow;
              for (rx = 0u; rx < gw; ++rx) {
                int32_t px = gx0 + (int32_t)rx;
                uint8_t cov;
                uint32_t a;
                if (px < cx0 || px >= cx1) continue;
                cov = bf_sample_glyph(bmp, ver, gw, gh, rx, ry);
                if (cov == 0u) continue;
                a = (alpha == 255u) ? cov : (((uint32_t)alpha * cov + 127u) / 255u);
                bf_blend_px(line, px, argb, a);
                if (synth && px + 1 < cx1) {
                  bf_blend_px(line, px + 1, argb, (a * 3u) / 4u);
                }
              }
            }
          } else {
            /* Smooth bilinear scaling for 16/18/24/26/36px headings. */
            uint32_t dw = (gw * scale + 128u) >> 8;
            uint32_t dh = (gh * scale + 128u) >> 8;
            int32_t sbx = (bx * (int32_t)scale) / 256;
            int32_t sby = (by * (int32_t)scale) / 256;
            int32_t gx0 = pen + sbx;
            int32_t gy0 = y + sby;
            uint32_t dy, dx;
            if (dw == 0u) dw = 1u;
            if (dh == 0u) dh = 1u;
            for (dy = 0u; dy < dh; ++dy) {
              int32_t py = gy0 + (int32_t)dy;
              uint32_t sy_fp, sy0, sy1, fy;
              uint32_t *line;
              if (py < cy0 || py >= cy1) continue;
              line = out + (size_t)py * ow;
              sy_fp = (dy * 256u * 256u) / scale;
              sy0 = sy_fp >> 8;
              sy1 = (sy0 + 1u < gh) ? sy0 + 1u : sy0;
              fy = sy_fp & 0xFFu;
              for (dx = 0u; dx < dw; ++dx) {
                int32_t px = gx0 + (int32_t)dx;
                uint32_t sx_fp, sx0, sx1, fx;
                uint32_t c00, c10, c01, c11, top, bot, cov, a;
                if (px < cx0 || px >= cx1) continue;
                sx_fp = (dx * 256u * 256u) / scale;
                sx0 = sx_fp >> 8;
                sx1 = (sx0 + 1u < gw) ? sx0 + 1u : sx0;
                fx = sx_fp & 0xFFu;
                c00 = bf_sample_glyph(bmp, ver, gw, gh, sx0, sy0);
                c10 = bf_sample_glyph(bmp, ver, gw, gh, sx1, sy0);
                c01 = bf_sample_glyph(bmp, ver, gw, gh, sx0, sy1);
                c11 = bf_sample_glyph(bmp, ver, gw, gh, sx1, sy1);
                top = (c00 * (256u - fx) + c10 * fx) >> 8;
                bot = (c01 * (256u - fx) + c11 * fx) >> 8;
                cov = (top * (256u - fy) + bot * fy) >> 8;
                if (cov == 0u) continue;
                a = (alpha == 255u) ? cov : (((uint32_t)alpha * cov + 127u) / 255u);
                bf_blend_px(line, px, argb, a);
                if (synth && px + 1 < cx1) {
                  bf_blend_px(line, px + 1, argb, (a * 3u) / 4u);
                }
              }
            }
          }
        }
      }
      pen += (int32_t)sadv + (synth ? 1 : 0);
    }
  }
  return pen - x;
}

int32_t browser_font_draw(uint32_t *out, uint32_t ow, uint32_t oh, int32_t x,
                          int32_t y, int32_t max_x, const char *s, size_t len,
                          uint32_t font_size, int bold, uint32_t argb,
                          uint8_t alpha, int mask_password) {
  return browser_font_draw_clipped(out, ow, oh, x, y, 0, 0, max_x, (int32_t)oh,
                                   s, len, font_size, bold, argb, alpha,
                                   mask_password);
}

uint32_t browser_font_measure_cstr(const char *utf8, uint32_t font_size,
                                   int bold) {
  size_t len = 0u;
  if (!utf8) return 0u;
  while (utf8[len]) len++;
  return browser_font_measure(utf8, len, font_size, bold);
}

int32_t browser_font_draw_cstr(uint32_t *out, uint32_t ow, uint32_t oh,
                               int32_t x, int32_t y, int32_t max_x,
                               const char *utf8, uint32_t font_size, int bold,
                               uint32_t argb) {
  size_t len = 0u;
  if (!utf8) return 0;
  while (utf8[len]) len++;
  return browser_font_draw(out, ow, oh, x, y, max_x, utf8, len, font_size, bold,
                           argb, 255u, 0);
}

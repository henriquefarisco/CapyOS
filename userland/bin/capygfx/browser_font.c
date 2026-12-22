/*
 * userland/bin/capygfx/browser_font.c — Proportional anti-aliased Noto Sans
 * rasterizer over CPYF v2 pack + dynamic TTF @font-face + CapyBrowser Unicode
 * shaping/combining/bidi engine (Etapa 16B / P06, zero malloc).
 */
#include "browser_font.h"

#include "browser_font_ttf.h"
#include "text_shape.h"

#define BF_HDR_BYTES    12u
#define BF_FACE_BYTES   12u
#define BF_GLYPH_BYTES  12u
#define BF_GLYPH_TOTAL  207u
#define BF_NOTDEF_SLOT  197u /* 0x25A1 hollow square in k_bf_extra_cps */
#define BF_MAX_SHAPED   128u

#ifdef CAPYOS_HAVE_BROWSER_FONT_BLOB
extern const uint8_t capybrowser_font_noto_start[];
extern const uint8_t capybrowser_font_noto_end[];
#endif

extern const uint8_t font8x8_basic[128][8];

static const uint8_t *g_ext_pack = NULL;
static size_t g_ext_pack_sz = 0u;

/* Reusable shaping buffer in BSS to keep ring-3 stack well within 64 KiB. */
static struct capy_shaped_glyph g_shaped[BF_MAX_SHAPED];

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

void browser_font_set_external_pack(const uint8_t *data, size_t size) {
  g_ext_pack = data;
  g_ext_pack_sz = data ? size : 0u;
}

void browser_font_cache_clear(void) {
  browser_font_ttf_cache_clear();
}

static int bf_pack(const uint8_t **out_p, size_t *out_sz, uint16_t *out_faces) {
  const uint8_t *p = NULL;
  size_t sz = 0u;
  uint16_t ver, faces, glyphs;
  if (g_ext_pack && g_ext_pack_sz >= BF_HDR_BYTES) {
    p = g_ext_pack;
    sz = g_ext_pack_sz;
  } else {
#ifdef CAPYOS_HAVE_BROWSER_FONT_BLOB
    uintptr_t s = (uintptr_t)capybrowser_font_noto_start;
    uintptr_t e = (uintptr_t)capybrowser_font_noto_end;
    p = capybrowser_font_noto_start;
    sz = (e > s) ? (size_t)(e - s) : 0u;
#else
    (void)out_p; (void)out_sz; (void)out_faces;
    return 0;
#endif
  }
  if (sz < BF_HDR_BYTES) return 0;
  if (p[0] != 'C' || p[1] != 'P' || p[2] != 'Y' || p[3] != 'F') return 0;
  ver = bf_rd16(p + 4);
  faces = bf_rd16(p + 6);
  glyphs = bf_rd16(p + 8);
  if ((ver != 1u && ver != 2u) || faces == 0u || glyphs != BF_GLYPH_TOTAL) {
    return 0;
  }
  if (sz < BF_HDR_BYTES + (size_t)faces * BF_FACE_BYTES) return 0;
  if (out_p) *out_p = p;
  if (out_sz) *out_sz = sz;
  if (out_faces) *out_faces = faces;
  return 1;
}

int browser_font_available(void) { return bf_pack(NULL, NULL, NULL); }

/* Return CPYF v2 glyph slot, or -1 if missing (never silently returns space!). */
static int bf_cp_slot_exact(uint32_t cp) {
  size_t i;
  if (cp == 0xA0u) return 0;
  if (cp == 0x2018u || cp == 0x2019u) return (int)('\'' - 32u);
  if (cp == 0x201Cu || cp == 0x201Du) return (int)('"' - 32u);
  if (cp >= 32u && cp <= 126u) return (int)(cp - 32u);
  if (cp >= 160u && cp <= 255u) return (int)(95u + (cp - 160u));
  for (i = 0u; i < 16u; ++i) {
    if (k_bf_extra_cps[i] == cp) return (int)(191u + i);
  }
  if (cp == 0x25B6u) return (int)('>' - 32u);
  return -1;
}

int browser_font_has_glyph(uint32_t cp, int bold, int italic) {
  uint16_t w = bold ? 700u : 400u;
  if (bf_pack(NULL, NULL, NULL) && bf_cp_slot_exact(cp) >= 0) return 1;
  return browser_font_ttf_find_face(NULL, w, (uint8_t)(italic ? 1u : 0u), cp) >= 0;
}

static void bf_pick_face(uint32_t font_size, int bold, uint16_t faces,
                         uint32_t *face_out, uint32_t *scale256_out,
                         int *synth_bold_out) {
  uint32_t fs = font_size ? font_size : 14u;
  uint32_t face = 1u;
  uint32_t base_px = 14u;
  int synth = 0;
  if (fs <= 12u) {
    face = 0u; base_px = 12u; synth = bold;
  } else if (fs <= 15u) {
    face = (bold && faces > 2u) ? 2u : 1u;
    base_px = 14u;
    synth = (bold && face != 2u);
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

struct bf_adv_ctx {
  const uint8_t *pack;
  size_t pack_sz;
  uint16_t faces;
  int use_pack;
};

static int32_t bf_adv_q6_cb(uint32_t cp, const struct capy_font_style_desc *st,
                            uint8_t *is_fb, uint8_t *is_missing, void *vctx) {
  struct bf_adv_ctx *ctx = (struct bf_adv_ctx *)vctx;
  uint32_t sz_q6 = (st && st->size_q6 > 0u) ? st->size_q6 : (14u * 64u);
  uint32_t fs = (sz_q6 + 32u) >> 6;
  int bold = (st && st->weight >= 600u);
  uint8_t italic = (st && st->italic) ? 1u : 0u;
  if (is_fb) *is_fb = 0u;
  if (is_missing) *is_missing = 0u;

  /* Prefer registered italic/fallback TTF face for italic or missing CPYF glyphs. */
  if (italic || !ctx->use_pack || bf_cp_slot_exact(cp) < 0) {
    int tslot = browser_font_ttf_find_face(NULL, bold ? 700u : 400u, italic, cp);
    if (tslot >= 0) {
      const struct capy_ttf_face *tf = browser_font_ttf_get_face(tslot);
      uint16_t gid = browser_font_ttf_glyph_id(tf, cp);
      if (gid != 0u) {
        if (is_fb && (!ctx->use_pack || bf_cp_slot_exact(cp) < 0)) *is_fb = 1u;
        return browser_font_ttf_advance_q6(tf, gid, sz_q6);
      }
    }
  }

  if (ctx->use_pack) {
    /* Use one high-resolution metric reference face per weight so layout
     * advances scale proportionally across 100/125/200% zoom without drift. */
    uint32_t mface = (bold && ctx->faces > 2u) ? 2u : (ctx->faces > 3u ? 3u : 0u);
    uint32_t base_px = (mface == 0u) ? 12u : ((mface == 3u) ? 20u : 14u);
    int synth = (bold && mface != 2u);
    const uint8_t *fh = ctx->pack + BF_HDR_BYTES + (size_t)mface * BF_FACE_BYTES;
    uint32_t moff = bf_rd32(fh + 4);
    if ((size_t)moff + BF_GLYPH_TOTAL * BF_GLYPH_BYTES <= ctx->pack_sz) {
      int slot = bf_cp_slot_exact(cp);
      if (slot < 0) {
        if (is_missing) *is_missing = 1u;
        slot = (int)BF_NOTDEF_SLOT;
      }
      {
        uint32_t adv = ctx->pack[moff + (size_t)slot * BF_GLYPH_BYTES + 4u];
        int32_t adv_q6 = (int32_t)(((uint64_t)adv * sz_q6 + base_px / 2u) / base_px);
        if (adv > 0u && adv_q6 == 0) adv_q6 = 1;
        return adv_q6 + (synth ? (int32_t)(sz_q6 / 14u) : 0);
      }
    }
  }
  if (is_missing) *is_missing = 1u;
  return (int32_t)(((uint64_t)(fs >= 18u ? 10u : 8u) * sz_q6) / (fs ? fs : 14u));
}

uint32_t browser_font_line_height(uint32_t font_size) {
  const uint8_t *pack = NULL;
  size_t sz = 0u;
  uint16_t faces = 0u;
  uint32_t face = 0u, scale = 256u;
  int synth = 0;
  if (!bf_pack(&pack, &sz, &faces)) return font_size ? font_size + 4u : 16u;
  bf_pick_face(font_size, 0, faces, &face, &scale, &synth);
  return ((uint32_t)pack[BF_HDR_BYTES + (size_t)face * BF_FACE_BYTES + 1u] * scale + 128u) >> 8;
}

uint32_t browser_font_ascent(uint32_t font_size) {
  const uint8_t *pack = NULL;
  size_t sz = 0u;
  uint16_t faces = 0u;
  uint32_t face = 0u, scale = 256u;
  int synth = 0;
  if (!bf_pack(&pack, &sz, &faces)) return font_size ? font_size : 12u;
  bf_pick_face(font_size, 0, faces, &face, &scale, &synth);
  return ((uint32_t)pack[BF_HDR_BYTES + (size_t)face * BF_FACE_BYTES + 2u] * scale + 128u) >> 8;
}

int32_t browser_font_measure_q6(const char *s, size_t len, uint32_t size_q6,
                                int bold, int italic, uint8_t *out_missing) {
  struct bf_adv_ctx ctx;
  struct capy_font_style_desc st;
  struct capy_text_run_metrics met;
  if (!s || len == 0u) {
    if (out_missing) *out_missing = 0u;
    return 0;
  }
  ctx.use_pack = bf_pack(&ctx.pack, &ctx.pack_sz, &ctx.faces);
  for (size_t i = 0u; i < sizeof(st); ++i) ((uint8_t *)&st)[i] = 0u;
  st.size_q6 = size_q6 ? size_q6 : (14u * 64u);
  st.weight = bold ? 700u : 400u;
  st.italic = italic ? 1u : 0u;
  capy_text_shape_run(s, len, &st, bf_adv_q6_cb, &ctx, NULL, 0u, &met);
  if (out_missing) *out_missing = met.missing_glyphs;
  return met.width_q6;
}

uint32_t browser_font_measure(const char *s, size_t len, uint32_t font_size,
                              int bold) {
  uint32_t sz_q6 = (font_size ? font_size : 14u) * 64u;
  int32_t w_q6 = browser_font_measure_q6(s, len, sz_q6, bold, 0, NULL);
  return w_q6 > 0 ? (uint32_t)((w_q6 + 32) >> 6) : 0u;
}

static void bf_blend_px(uint32_t *line, int32_t gx, uint32_t color_rgb, uint32_t a) {
  if (a == 0u) return;
  if (a >= 255u) {
    line[gx] = 0xFF000000u | (color_rgb & 0x00FFFFFFu);
  } else {
    uint32_t d = line[gx];
    uint32_t inv = 256u - a;
    uint32_t rb = (((d & 0x00FF00FFu) * inv + (color_rgb & 0x00FF00FFu) * a) >> 8) & 0x00FF00FFu;
    uint32_t gch = ((((d >> 8) & 0xFFu) * inv + ((color_rgb >> 8) & 0xFFu) * a) >> 8) & 0xFFu;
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

static void bf_draw_notdef_box(uint32_t *out, uint32_t ow, uint32_t oh,
                               int32_t x, int32_t y, int32_t h,
                               int32_t cx0, int32_t cy0, int32_t cx1,
                               int32_t cy1, uint32_t argb, uint8_t alpha) {
  int32_t w = (h * 5) / 8;
  if (w < 6) w = 6;
  for (int32_t ry = 0; ry < h; ++ry) {
    int32_t py = y + ry;
    uint32_t *line;
    if (py < cy0 || py >= cy1 || py < 0 || py >= (int32_t)oh) continue;
    line = out + (size_t)py * ow;
    for (int32_t rx = 0; rx < w; ++rx) {
      int32_t px = x + rx;
      int border = (ry == 0 || ry == h - 1 || rx == 0 || rx == w - 1);
      int cross = (rx * h == ry * w) || ((w - 1 - rx) * h == ry * w);
      if ((border || cross) && px >= cx0 && px < cx1 && px >= 0 && px < (int32_t)ow) {
        bf_blend_px(line, px, argb, alpha);
      }
    }
  }
}

static void bf_draw_pack_slot(const uint8_t *pack, size_t sz, uint16_t ver,
                              uint32_t face, uint32_t scale, int synth,
                              int synth_italic, int slot, uint32_t *out,
                              uint32_t ow, uint32_t oh, int32_t pen, int32_t y,
                              int32_t cx0, int32_t cy0, int32_t cx1,
                              int32_t cy1, uint32_t argb, uint8_t alpha) {
  const uint8_t *fh = pack + BF_HDR_BYTES + (size_t)face * BF_FACE_BYTES;
  uint32_t moff = bf_rd32(fh + 4);
  uint32_t boff = bf_rd32(fh + 8);
  const uint8_t *gm;
  uint32_t gw, gh, rel, need;
  int32_t bx, by, asc;
  if ((size_t)moff + BF_GLYPH_TOTAL * BF_GLYPH_BYTES > sz || boff > sz) return;
  gm = pack + moff + (size_t)slot * BF_GLYPH_BYTES;
  gw = gm[0]; gh = gm[1];
  bx = (int8_t)gm[2]; by = (int8_t)gm[3];
  rel = bf_rd32(gm + 8);
  if (gw == 0u || gh == 0u) return;
  need = (ver >= 2u) ? ((size_t)gw * gh) : (((size_t)gw * gh + 1u) / 2u);
  if ((size_t)boff + (size_t)rel + need > sz) return;
  asc = (int32_t)(((uint32_t)fh[2] * scale + 128u) >> 8);
  {
    const uint8_t *bmp = pack + (size_t)boff + (size_t)rel;
    uint32_t dw = (scale == 256u) ? gw : ((gw * scale + 128u) >> 8);
    uint32_t dh = (scale == 256u) ? gh : ((gh * scale + 128u) >> 8);
    int32_t gx0 = pen + (scale == 256u ? bx : (bx * (int32_t)scale) / 256);
    int32_t gy0 = y + (scale == 256u ? by : (by * (int32_t)scale) / 256);
    if (dw == 0u) dw = 1u;
    if (dh == 0u) dh = 1u;
    for (uint32_t dy = 0u; dy < dh; ++dy) {
      int32_t py = gy0 + (int32_t)dy;
      int32_t shear = synth_italic ? ((asc - (py - y)) / 4) : 0;
      uint32_t *line;
      uint32_t sy0 = dy, sy1 = dy, fy = 0u;
      if (py < cy0 || py >= cy1 || py < 0 || py >= (int32_t)oh) continue;
      line = out + (size_t)py * ow;
      if (scale != 256u) {
        uint32_t sy_fp = (dy * 256u * 256u) / scale;
        sy0 = sy_fp >> 8;
        sy1 = (sy0 + 1u < gh) ? sy0 + 1u : sy0;
        fy = sy_fp & 0xFFu;
      }
      for (uint32_t dx = 0u; dx < dw; ++dx) {
        int32_t px = gx0 + (int32_t)dx + shear;
        uint32_t cov, a;
        if (px < cx0 || px >= cx1 || px < 0 || px >= (int32_t)ow) continue;
        if (scale == 256u) {
          cov = bf_sample_glyph(bmp, ver, gw, gh, dx, dy);
        } else {
          uint32_t sx_fp = (dx * 256u * 256u) / scale;
          uint32_t sx0 = sx_fp >> 8;
          uint32_t sx1 = (sx0 + 1u < gw) ? sx0 + 1u : sx0;
          uint32_t fx = sx_fp & 0xFFu;
          uint32_t top = (bf_sample_glyph(bmp, ver, gw, gh, sx0, sy0) * (256u - fx) +
                          bf_sample_glyph(bmp, ver, gw, gh, sx1, sy0) * fx) >> 8;
          uint32_t bot = (bf_sample_glyph(bmp, ver, gw, gh, sx0, sy1) * (256u - fx) +
                          bf_sample_glyph(bmp, ver, gw, gh, sx1, sy1) * fx) >> 8;
          cov = (top * (256u - fy) + bot * fy) >> 8;
        }
        if (cov == 0u) continue;
        a = (alpha == 255u) ? cov : (((uint32_t)alpha * cov + 127u) / 255u);
        bf_blend_px(line, px, argb, a);
        if (synth && px + 1 < cx1) bf_blend_px(line, px + 1, argb, (a * 3u) / 4u);
      }
    }
  }
}

int32_t browser_font_draw_styled(uint32_t *out, uint32_t ow, uint32_t oh,
                                 int32_t x, int32_t y, int32_t cx0,
                                 int32_t cy0, int32_t cx1, int32_t cy1,
                                 const char *s, size_t len, uint32_t size_q6,
                                 int bold, int italic, uint32_t argb,
                                 uint8_t alpha, int mask_password,
                                 uint8_t *out_missing) {
  struct bf_adv_ctx ctx;
  struct capy_font_style_desc st;
  struct capy_text_run_metrics met;
  uint32_t fs, face = 0u, scale = 256u, baseline_y;
  int synth = 0;
  int32_t pen_q6 = x * 64;
  uint8_t any_missing = 0u;
  if (!out || ow == 0u || oh == 0u || !s || len == 0u || alpha == 0u) return 0;
  if (cx0 < 0) cx0 = 0;
  if (cy0 < 0) cy0 = 0;
  if (cx1 > (int32_t)ow) cx1 = (int32_t)ow;
  if (cy1 > (int32_t)oh) cy1 = (int32_t)oh;
  if (cx1 <= cx0 || cy1 <= cy0) return 0;

  ctx.use_pack = bf_pack(&ctx.pack, &ctx.pack_sz, &ctx.faces);
  for (size_t i = 0u; i < sizeof(st); ++i) ((uint8_t *)&st)[i] = 0u;
  st.size_q6 = size_q6 ? size_q6 : (14u * 64u);
  st.weight = bold ? 700u : 400u;
  st.italic = italic ? 1u : 0u;
  fs = (st.size_q6 + 32u) >> 6;
  if (fs == 0u) fs = 14u;
  if (ctx.use_pack) bf_pick_face(fs, bold, ctx.faces, &face, &scale, &synth);
  baseline_y = (uint32_t)(y + (int32_t)browser_font_ascent(fs));

  if (mask_password) {
    int32_t star_adv_q6 = browser_font_measure_q6("*", 1u, st.size_q6, bold, italic, NULL);
    size_t pos = 0u;
    while (pos < len) {
      (void)capy_utf8_decode_next(s, len, &pos);
      if (ctx.use_pack) {
        bf_draw_pack_slot(ctx.pack, ctx.pack_sz, bf_rd16(ctx.pack + 4),
                          face, scale, synth, italic, (int)('*' - 32u),
                          out, ow, oh, (pen_q6 + 32) >> 6, y,
                          cx0, cy0, cx1, cy1, argb, alpha);
      }
      pen_q6 += star_adv_q6;
    }
    if (out_missing) *out_missing = 0u;
    return ((pen_q6 + 32) >> 6) - x;
  }

  capy_text_shape_run(s, len, &st, bf_adv_q6_cb, &ctx, g_shaped, BF_MAX_SHAPED, &met);
  any_missing = met.missing_glyphs;
  {
    uint32_t n = met.glyph_count <= BF_MAX_SHAPED ? met.glyph_count : BF_MAX_SHAPED;
    for (uint32_t i = 0u; i < n; ++i) {
      uint32_t cp = g_shaped[i].codepoint;
      int32_t gx = (pen_q6 + 32) >> 6;
      int drew = 0;
      if (gx >= cx1) break;
      if (italic || !ctx.use_pack || bf_cp_slot_exact(cp) < 0) {
        int tslot = browser_font_ttf_find_face(NULL, st.weight, st.italic, cp);
        if (tslot >= 0) {
          const struct capy_ttf_face *tf = browser_font_ttf_get_face(tslot);
          uint16_t gid = browser_font_ttf_glyph_id(tf, cp);
          if (gid != 0u) {
            int synth_it = (italic && !tf->italic);
            drew = browser_font_ttf_draw_glyph(tf, gid, st.size_q6, synth_it,
                                               out, ow, oh, gx, (int32_t)baseline_y,
                                               cx0, cy0, cx1, cy1, argb, alpha);
          }
        }
      }
      if (!drew && ctx.use_pack) {
        int slot = bf_cp_slot_exact(cp);
        if (slot < 0) { slot = (int)BF_NOTDEF_SLOT; any_missing = 1u; }
        bf_draw_pack_slot(ctx.pack, ctx.pack_sz, bf_rd16(ctx.pack + 4),
                          face, scale, synth, italic, slot,
                          out, ow, oh, gx, y, cx0, cy0, cx1, cy1, argb, alpha);
        drew = 1;
      }
      if (!drew) {
        if (cp >= 32u && cp < 128u) {
          const uint8_t *g = font8x8_basic[cp];
          for (uint32_t r = 0u; r < 8u; ++r) {
            int32_t py = y + (int32_t)r;
            if (py < cy0 || py >= cy1 || py < 0 || py >= (int32_t)oh) continue;
            for (uint32_t c = 0u; c < 8u; ++c) {
              int32_t px = gx + (int32_t)c;
              if (px >= cx0 && px < cx1 && px >= 0 && px < (int32_t)ow &&
                  (g[r] & (uint8_t)(0x80u >> c))) {
                bf_blend_px(out + (size_t)py * ow, px, argb, alpha);
              }
            }
          }
        } else {
          any_missing = 1u;
          bf_draw_notdef_box(out, ow, oh, gx, y + 1, (int32_t)(fs > 4u ? fs - 2u : 8u),
                             cx0, cy0, cx1, cy1, argb, alpha);
        }
      }
      pen_q6 += g_shaped[i].advance_q6;
    }
  }
  if (out_missing) *out_missing = any_missing;
  return ((pen_q6 + 32) >> 6) - x;
}

int32_t browser_font_draw_clipped(uint32_t *out, uint32_t ow, uint32_t oh,
                                  int32_t x, int32_t y, int32_t cx0,
                                  int32_t cy0, int32_t cx1, int32_t cy1,
                                  const char *s, size_t len, uint32_t font_size,
                                  int bold, uint32_t argb, uint8_t alpha,
                                  int mask_password) {
  return browser_font_draw_styled(out, ow, oh, x, y, cx0, cy0, cx1, cy1,
                                  s, len, (font_size ? font_size : 14u) * 64u,
                                  bold, 0, argb, alpha, mask_password, NULL);
}

int32_t browser_font_draw(uint32_t *out, uint32_t ow, uint32_t oh, int32_t x,
                          int32_t y, int32_t max_x, const char *s, size_t len,
                          uint32_t font_size, int bold, uint32_t argb,
                          uint8_t alpha, int mask_password) {
  return browser_font_draw_clipped(out, ow, oh, x, y, 0, 0, max_x, (int32_t)oh,
                                   s, len, font_size, bold, argb, alpha,
                                   mask_password);
}

uint32_t browser_font_measure_cstr(const char *utf8, uint32_t font_size, int bold) {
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

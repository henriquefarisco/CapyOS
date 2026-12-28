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
extern const uint8_t capybrowser_font_arabic_start[];
extern const uint8_t capybrowser_font_arabic_end[];
extern const uint8_t capybrowser_font_cjk_start[];
extern const uint8_t capybrowser_font_cjk_end[];
#endif

extern const uint8_t font8x8_basic[128][8];

static const uint8_t *g_ext_pack = NULL;
static size_t g_ext_pack_sz = 0u;
static const uint8_t *g_cjk_pack = NULL;
static size_t g_cjk_pack_sz = 0u;
static int g_fb_init = 0;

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

static void bf_ensure_fallbacks(void) {
  if (g_fb_init) return;
  g_fb_init = 1;
#ifdef CAPYOS_HAVE_BROWSER_FONT_BLOB
  {
    uintptr_t as = (uintptr_t)capybrowser_font_arabic_start;
    uintptr_t ae = (uintptr_t)capybrowser_font_arabic_end;
    if (ae > as) {
      (void)browser_font_ttf_register("Noto Naskh Arabic", 400u, 0u,
                                      capybrowser_font_arabic_start,
                                      (size_t)(ae - as));
    }
    if (!g_cjk_pack) {
      uintptr_t cs = (uintptr_t)capybrowser_font_cjk_start;
      uintptr_t ce = (uintptr_t)capybrowser_font_cjk_end;
      if (ce > cs) {
        g_cjk_pack = capybrowser_font_cjk_start;
        g_cjk_pack_sz = (size_t)(ce - cs);
      }
    }
  }
#endif
}

static const uint8_t *bf_cjk_lookup(uint32_t cp, uint16_t *out_dim) {
  uint16_t ver, dim, nr, i;
  bf_ensure_fallbacks();
  if (!g_cjk_pack || g_cjk_pack_sz < 12u) return NULL;
  if (g_cjk_pack[0] != 'C' || g_cjk_pack[1] != 'P' ||
      g_cjk_pack[2] != 'Y' || g_cjk_pack[3] != 'S')
    return NULL;
  ver = bf_rd16(g_cjk_pack + 4);
  dim = bf_rd16(g_cjk_pack + 6);
  nr = bf_rd16(g_cjk_pack + 8);
  if (ver != 1u || dim != 16u || 12u + (size_t)nr * 12u > g_cjk_pack_sz)
    return NULL;
  for (i = 0u; i < nr; ++i) {
    size_t ro = 12u + (size_t)i * 12u;
    uint32_t s = bf_rd32(g_cjk_pack + ro);
    uint32_t e = bf_rd32(g_cjk_pack + ro + 4u);
    uint32_t off = bf_rd32(g_cjk_pack + ro + 8u);
    if (cp >= s && cp <= e) {
      size_t g_off = (size_t)off + (size_t)(cp - s) * 32u;
      if (g_off + 32u <= g_cjk_pack_sz) {
        if (out_dim) *out_dim = dim;
        return g_cjk_pack + g_off;
      }
    }
  }
  return NULL;
}

static void bf_blend_px(uint32_t *line, int32_t gx, uint32_t color_rgb, uint32_t a);

void browser_font_set_cjk_pack(const uint8_t *data, size_t size) {
  g_cjk_pack = data;
  g_cjk_pack_sz = data ? size : 0u;
}

static void bf_draw_cjk_glyph(uint32_t *out, uint32_t ow, uint32_t oh,
                              int32_t gx, int32_t y, uint32_t fs,
                              int synth_bold, int synth_italic,
                              const uint8_t *rows, uint16_t dim,
                              int32_t cx0, int32_t cy0, int32_t cx1,
                              int32_t cy1, uint32_t argb, uint8_t alpha) {
  uint32_t dw = fs ? fs : (uint32_t)dim;
  uint32_t dy, dx;
  for (dy = 0u; dy < dw; ++dy) {
    int32_t py = y + (int32_t)dy;
    int32_t shear = synth_italic ? (((int32_t)dw - (int32_t)dy) / 4) : 0;
    uint32_t sy0 = (dy * (uint32_t)dim) / dw;
    uint32_t sy1 = ((dy + 1u) * (uint32_t)dim) / dw;
    uint32_t *line;
    if (sy1 <= sy0) sy1 = sy0 + 1u;
    if (sy1 > dim) sy1 = dim;
    if (sy0 >= dim || py < cy0 || py >= cy1 || py < 0 || py >= (int32_t)oh)
      continue;
    line = out + (size_t)py * ow;
    for (dx = 0u; dx < dw; ++dx) {
      uint32_t sx0 = (dx * (uint32_t)dim) / dw;
      uint32_t sx1 = ((dx + 1u) * (uint32_t)dim) / dw;
      int32_t px = gx + (int32_t)dx + shear;
      int hit = 0;
      uint32_t sy, sx;
      if (px < cx0 || px >= cx1 || px < 0 || px >= (int32_t)ow) continue;
      if (sx1 <= sx0) sx1 = sx0 + 1u;
      if (sx1 > dim) sx1 = dim;
      for (sy = sy0; sy < sy1 && !hit; ++sy) {
        uint16_t bits = ((uint16_t)rows[sy * 2u] << 8) | (uint16_t)rows[sy * 2u + 1u];
        for (sx = sx0; sx < sx1; ++sx) {
          if (bits & (uint16_t)(0x8000u >> sx)) { hit = 1; break; }
        }
      }
      if (hit) {
        bf_blend_px(line, px, argb, alpha);
        if (synth_bold && px + 1 < cx1 && px + 1 < (int32_t)ow)
          bf_blend_px(line, px + 1, argb, (uint32_t)alpha * 3u / 4u);
      }
    }
  }
}

struct bf_ar_forms {
  uint16_t iso, fin, ini, med;
};

static const struct bf_ar_forms k_bf_ar[42] = {
  {0xFE80u, 0u,      0u,      0u     }, /* 0621 HAMZA */
  {0xFE81u, 0xFE82u, 0u,      0u     }, /* 0622 ALEF MADDA */
  {0xFE83u, 0xFE84u, 0u,      0u     }, /* 0623 ALEF HAMZA ABOVE */
  {0xFE85u, 0xFE86u, 0u,      0u     }, /* 0624 WAW HAMZA */
  {0xFE87u, 0xFE88u, 0u,      0u     }, /* 0625 ALEF HAMZA BELOW */
  {0xFE89u, 0xFE8Au, 0xFE8Bu, 0xFE8Cu}, /* 0626 YEH HAMZA */
  {0xFE8Du, 0xFE8Eu, 0u,      0u     }, /* 0627 ALEF */
  {0xFE8Fu, 0xFE90u, 0xFE91u, 0xFE92u}, /* 0628 BEH */
  {0xFE93u, 0xFE94u, 0u,      0u     }, /* 0629 TEH MARBUTA */
  {0xFE95u, 0xFE96u, 0xFE97u, 0xFE98u}, /* 062A TEH */
  {0xFE99u, 0xFE9Au, 0xFE9Bu, 0xFE9Cu}, /* 062B THEH */
  {0xFE9Du, 0xFE9Eu, 0xFE9Fu, 0xFEA0u}, /* 062C JEEM */
  {0xFEA1u, 0xFEA2u, 0xFEA3u, 0xFEA4u}, /* 062D HAH */
  {0xFEA5u, 0xFEA6u, 0xFEA7u, 0xFEA8u}, /* 062E KHAH */
  {0xFEA9u, 0xFEAAu, 0u,      0u     }, /* 062F DAL */
  {0xFEABu, 0xFEACu, 0u,      0u     }, /* 0630 THAL */
  {0xFEADu, 0xFEAEu, 0u,      0u     }, /* 0631 REH */
  {0xFEAFu, 0xFEB0u, 0u,      0u     }, /* 0632 ZAIN */
  {0xFEB1u, 0xFEB2u, 0xFEB3u, 0xFEB4u}, /* 0633 SEEN */
  {0xFEB5u, 0xFEB6u, 0xFEB7u, 0xFEB8u}, /* 0634 SHEEN */
  {0xFEB9u, 0xFEBAu, 0xFEBBu, 0xFEBCu}, /* 0635 SAD */
  {0xFEBDu, 0xFEBEu, 0xFEBFu, 0xFEC0u}, /* 0636 DAD */
  {0xFEC1u, 0xFEC2u, 0xFEC3u, 0xFEC4u}, /* 0637 TAH */
  {0xFEC5u, 0xFEC6u, 0xFEC7u, 0xFEC8u}, /* 0638 ZAH */
  {0xFEC9u, 0xFECAu, 0xFECBu, 0xFECCu}, /* 0639 AIN */
  {0xFECDu, 0xFECEu, 0xFECFu, 0xFED0u}, /* 063A GHAIN */
  {0u,      0u,      0u,      0u     }, /* 063B */
  {0u,      0u,      0u,      0u     }, /* 063C */
  {0u,      0u,      0u,      0u     }, /* 063D */
  {0u,      0u,      0u,      0u     }, /* 063E */
  {0u,      0u,      0u,      0u     }, /* 063F */
  {0u,      0u,      0u,      0u     }, /* 0640 TATWEEL */
  {0xFED1u, 0xFED2u, 0xFED3u, 0xFED4u}, /* 0641 FEH */
  {0xFED5u, 0xFED6u, 0xFED7u, 0xFED8u}, /* 0642 QAF */
  {0xFED9u, 0xFEDAu, 0xFEDBu, 0xFEDCu}, /* 0643 KAF */
  {0xFEDDu, 0xFEDEu, 0xFEDFu, 0xFEE0u}, /* 0644 LAM */
  {0xFEE1u, 0xFEE2u, 0xFEE3u, 0xFEE4u}, /* 0645 MEEM */
  {0xFEE5u, 0xFEE6u, 0xFEE7u, 0xFEE8u}, /* 0646 NOON */
  {0xFEE9u, 0xFEEAu, 0xFEEBu, 0xFEECu}, /* 0647 HEH */
  {0xFEEDu, 0xFEEEu, 0u,      0u     }, /* 0648 WAW */
  {0xFEEFu, 0xFEF0u, 0u,      0u     }, /* 0649 ALEF MAKSURA */
  {0xFEF1u, 0xFEF2u, 0xFEF3u, 0xFEF4u}  /* 064A YEH */
};

static int bf_ar_is_mark(uint32_t cp) {
  return (cp >= 0x0610u && cp <= 0x061Au) ||
         (cp >= 0x064Bu && cp <= 0x065Fu) || cp == 0x0670u;
}
static int bf_ar_joins_prev(uint32_t cp) {
  if (cp == 0x0640u) return 1;
  if (cp >= 0x0621u && cp <= 0x064Au) return k_bf_ar[cp - 0x0621u].fin != 0u;
  return 0;
}
static int bf_ar_joins_next(uint32_t cp) {
  if (cp == 0x0640u) return 1;
  if (cp >= 0x0621u && cp <= 0x064Au) return k_bf_ar[cp - 0x0621u].ini != 0u;
  return 0;
}
static uint32_t bf_ar_lam_alef(uint32_t alef, int join_prev) {
  if (alef == 0x0622u) return join_prev ? 0xFEF6u : 0xFEF5u;
  if (alef == 0x0623u) return join_prev ? 0xFEF8u : 0xFEF7u;
  if (alef == 0x0625u) return join_prev ? 0xFEFAu : 0xFEF9u;
  if (alef == 0x0627u) return join_prev ? 0xFEFCu : 0xFEFBu;
  return 0u;
}

static int32_t bf_ar_adv(const struct capy_font_style_desc *st, uint32_t cp,
                         int32_t fallback) {
  int tslot = browser_font_ttf_find_face(NULL, st->weight, st->italic, cp);
  if (tslot >= 0) {
    const struct capy_ttf_face *tf = browser_font_ttf_get_face(tslot);
    uint16_t gid = browser_font_ttf_glyph_id(tf, cp);
    if (gid != 0u) return browser_font_ttf_advance_q6(tf, gid, st->size_q6);
  }
  return fallback;
}

/* Shape Arabic Presentation Forms-B & lam-alef ligatures inside visual RTL
 * runs (logical prev = k+1, logical next = k-1). Returns updated width_q6. */
static int32_t bf_arabic_join_shaped(struct capy_shaped_glyph *arr, uint32_t *nio,
                                     const struct capy_font_style_desc *st) {
  uint32_t n = *nio, i = 0u;
  uint32_t orig[BF_MAX_SHAPED];
  uint8_t drop[BF_MAX_SHAPED];
  int32_t total_w = 0;
  int any_ar = 0;
  for (i = 0u; i < n; ++i) {
    orig[i] = arr[i].codepoint;
    drop[i] = 0u;
    if (orig[i] >= 0x0621u && orig[i] <= 0x064Au) any_ar = 1;
  }
  if (!any_ar) {
    for (i = 0u; i < n; ++i) total_w += arr[i].advance_q6;
    return total_w;
  }
  i = 0u;
  while (i < n) {
    uint32_t s, e, k;
    if (arr[i].direction != CAPY_TEXT_DIR_RTL) { i++; continue; }
    s = i;
    while (i < n && arr[i].direction == CAPY_TEXT_DIR_RTL) i++;
    e = i - 1u;
    for (k = e + 1u; k > s; ) {
      uint32_t idx = --k;
      uint32_t cp = orig[idx];
      int jp = 0, jn = 0;
      uint32_t prev_i = idx + 1u, next_i = idx;
      if (drop[idx] || bf_ar_is_mark(cp)) continue;
      if (cp < 0x0621u || cp > 0x064Au || k_bf_ar[cp - 0x0621u].iso == 0u) continue;
      while (prev_i <= e && (drop[prev_i] || bf_ar_is_mark(orig[prev_i]))) prev_i++;
      if (prev_i <= e && bf_ar_joins_next(orig[prev_i])) jp = 1;
      while (next_i > s && bf_ar_is_mark(orig[next_i - 1u])) next_i--;
      if (next_i > s && bf_ar_joins_prev(orig[next_i - 1u])) jn = 1;
      if (cp == 0x0644u && next_i > s) {
        uint32_t lig = bf_ar_lam_alef(orig[next_i - 1u], jp);
        if (lig != 0u) {
          arr[idx].codepoint = lig;
          arr[idx].advance_q6 = bf_ar_adv(st, lig, arr[idx].advance_q6);
          drop[next_i - 1u] = 1u;
          continue;
        }
      }
      {
        const struct bf_ar_forms *f = &k_bf_ar[cp - 0x0621u];
        uint32_t form = f->iso;
        if (jp && jn && f->med) form = f->med;
        else if (jn && f->ini) form = f->ini;
        else if (jp && f->fin) form = f->fin;
        if (form != cp) {
          arr[idx].codepoint = form;
          arr[idx].advance_q6 = bf_ar_adv(st, form, arr[idx].advance_q6);
        }
      }
    }
  }
  {
    uint32_t w = 0u;
    for (i = 0u; i < n; ++i) {
      if (drop[i]) continue;
      if (w != i) arr[w] = arr[i];
      total_w += arr[w].advance_q6;
      w++;
    }
    *nio = w;
  }
  return total_w;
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
  bf_ensure_fallbacks();
  if (bf_pack(NULL, NULL, NULL) && bf_cp_slot_exact(cp) >= 0) return 1;
  if (browser_font_ttf_find_face(NULL, w, (uint8_t)(italic ? 1u : 0u), cp) >= 0)
    return 1;
  return bf_cjk_lookup(cp, NULL) != NULL;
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
  bf_ensure_fallbacks();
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
    if (bf_cjk_lookup(cp, NULL) != NULL) {
      if (is_fb) *is_fb = 1u;
      if (cp < 0x3000u) return (int32_t)((sz_q6 * 58u) / 100u);
      return (int32_t)sz_q6;
    }
  }

  if (ctx->use_pack) {
    /* Use one metric reference face per weight (face 1 = Regular 14px,
     * face 2 = Bold 14px; face 3 is Bold 20px) so 11-14px regular spacing is
     * crisp AND advances scale proportionally across 100/125/200% zoom. */
    uint32_t mface = bold ? (ctx->faces > 2u ? 2u : 0u) : (ctx->faces > 1u ? 1u : 0u);
    uint32_t base_px = (mface == 0u) ? 12u : 14u;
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
  capy_text_shape_run(s, len, &st, bf_adv_q6_cb, &ctx, g_shaped, BF_MAX_SHAPED, &met);
  if (met.has_rtl && met.glyph_count <= BF_MAX_SHAPED) {
    uint32_t n = met.glyph_count;
    met.width_q6 = bf_arabic_join_shaped(g_shaped, &n, &st);
  }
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
    if (met.has_rtl) (void)bf_arabic_join_shaped(g_shaped, &n, &st);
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
      if (!drew && (!ctx.use_pack || bf_cp_slot_exact(cp) < 0)) {
        uint16_t cdim = 0u;
        const uint8_t *crows = bf_cjk_lookup(cp, &cdim);
        if (crows) {
          bf_draw_cjk_glyph(out, ow, oh, gx, y, fs, bold, italic, crows, cdim,
                            cx0, cy0, cx1, cy1, argb, alpha);
          drew = 1;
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

/*
 * userland/bin/capygfx/browser_render_px.c — Modern CSS3 pixel rasterizer.
 */
#include "browser_render_px.h"

#include "browser_font.h"
#include "browser_svg.h"

static uint32_t rpx_lerp_argb(uint32_t c0, uint32_t c1, uint32_t t256) {
  uint32_t inv = 256u - t256;
  uint32_t a = ((((c0 >> 24) & 0xFFu) * inv + ((c1 >> 24) & 0xFFu) * t256) >> 8) & 0xFFu;
  uint32_t r = ((((c0 >> 16) & 0xFFu) * inv + ((c1 >> 16) & 0xFFu) * t256) >> 8) & 0xFFu;
  uint32_t g = ((((c0 >> 8) & 0xFFu) * inv + ((c1 >> 8) & 0xFFu) * t256) >> 8) & 0xFFu;
  uint32_t b = (((c0 & 0xFFu) * inv + (c1 & 0xFFu) * t256) >> 8) & 0xFFu;
  return (a << 24) | (r << 16) | (g << 8) | b;
}

static uint32_t rpx_eval_grad(uint32_t c0, uint32_t c1, uint32_t c2, int stops,
                              int32_t angle_deg, int32_t x, int32_t y,
                              int32_t w, int32_t h) {
  int32_t a = angle_deg % 360;
  uint32_t t;
  if (a < 0) a += 360;
  if (w <= 0) w = 1;
  if (h <= 0) h = 1;
  if (a >= 70 && a <= 110) {
    t = (uint32_t)(((int64_t)y * 256) / h);
  } else if (a >= 160 && a <= 200) {
    t = (uint32_t)(((int64_t)y * 256) / h);
  } else if (a >= 115 && a <= 155) {
    t = (uint32_t)((((int64_t)x * 128) / w) + (((int64_t)y * 128) / h));
  } else if (a >= 250 && a <= 290) {
    t = (uint32_t)(((int64_t)(w - x) * 256) / w);
  } else {
    t = (uint32_t)(((int64_t)y * 256) / h);
  }
  if (t > 256u) t = 256u;
  if (stops >= 3) {
    if (t < 128u) return rpx_lerp_argb(c0, c1, t * 2u);
    return rpx_lerp_argb(c1, c2, (t - 128u) * 2u);
  }
  return rpx_lerp_argb(c0, c1, t);
}

static void rpx_blend(uint32_t *line, int32_t px, uint32_t argb, uint32_t a) {
  if (a == 0u) return;
  if (a >= 255u) {
    line[px] = 0xFF000000u | (argb & 0x00FFFFFFu);
    return;
  }
  {
    uint32_t d = line[px];
    uint32_t inv = 256u - a;
    uint32_t rb = (((d & 0x00FF00FFu) * inv + (argb & 0x00FF00FFu) * a) >> 8) & 0x00FF00FFu;
    uint32_t g = ((((d >> 8) & 0xFFu) * inv + ((argb >> 8) & 0xFFu) * a) >> 8) & 0xFFu;
    line[px] = 0xFF000000u | rb | (g << 8);
  }
}

static uint32_t rpx_isqrt(uint32_t v) {
  uint32_t r = 0u, bit = 1u << 30;
  while (bit > v) bit >>= 2;
  while (bit != 0u) {
    if (v >= r + bit) {
      v -= r + bit;
      r = (r >> 1) + bit;
    } else {
      r >>= 1;
    }
    bit >>= 2;
  }
  return r;
}

/* Signed distance in fixed-point * 16 (negative inside rounded rect). */
static int32_t rpx_rrect_cov(int32_t lx, int32_t ly, int32_t w, int32_t h,
                             int32_t r) {
  int32_t qx, qy;
  if (r <= 0) return 255;
  if (r > w / 2) r = w / 2;
  if (r > h / 2) r = h / 2;
  qx = (lx < r) ? (r - lx) : ((lx >= w - r) ? (lx - (w - r - 1)) : 0);
  qy = (ly < r) ? (r - ly) : ((ly >= h - r) ? (ly - (h - r - 1)) : 0);
  if (qx == 0 && qy == 0) return 255;
  if (qx == 0 || qy == 0) return 255;
  {
    uint32_t d2 = (uint32_t)(qx * qx + qy * qy);
    if (d2 <= (uint32_t)((r - 1) * (r - 1))) return 255;
    if (d2 >= (uint32_t)((r + 1) * (r + 1))) return 0;
    {
      uint32_t d16 = rpx_isqrt(d2 * 256u);
      int32_t diff = (int32_t)(r * 16) - (int32_t)d16 + 8;
      if (diff <= 0) return 0;
      if (diff >= 16) return 255;
      return diff * 255 / 16;
    }
  }
}

struct rpx_clip {
  int32_t x0, y0, x1, y1;
};

static char rpx_lower(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static int rpx_eq_ci(const char *a, const char *b) {
  size_t i = 0u;
  if (!a || !b) return 0;
  while (a[i] && b[i]) {
    if (rpx_lower(a[i]) != rpx_lower(b[i])) return 0;
    i++;
  }
  return a[i] == b[i];
}

static uint8_t rpx_eff_opacity(const struct capy_dl_px_node *nd) {
  uint32_t op = nd->opacity;
  if (nd->has_filter && nd->filter_opacity_pct < 100u)
    op = (op * (uint32_t)nd->filter_opacity_pct) / 100u;
  return op > 255u ? 255u : (uint8_t)op;
}

static uint32_t rpx_filter_color(uint32_t argb, const struct capy_dl_px_node *nd) {
  uint32_t a, r, g, b;
  if (!nd->has_filter) return argb;
  a = (argb >> 24) & 0xFFu;
  r = (argb >> 16) & 0xFFu;
  g = (argb >> 8) & 0xFFu;
  b = argb & 0xFFu;
  if (nd->filter_grayscale_pct > 0u) {
    uint32_t pct = nd->filter_grayscale_pct > 100u ? 100u : nd->filter_grayscale_pct;
    uint32_t lum = (r * 299u + g * 587u + b * 114u) / 1000u;
    r = (r * (100u - pct) + lum * pct) / 100u;
    g = (g * (100u - pct) + lum * pct) / 100u;
    b = (b * (100u - pct) + lum * pct) / 100u;
  }
  if (nd->filter_brightness_pct != 100u && nd->filter_brightness_pct > 0u) {
    uint32_t br = nd->filter_brightness_pct;
    r = (r * br) / 100u; if (r > 255u) r = 255u;
    g = (g * br) / 100u; if (g > 255u) g = 255u;
    b = (b * br) / 100u; if (b > 255u) b = 255u;
  }
  return (a << 24) | (r << 16) | (g << 8) | b;
}

static int rpx_find_ancestor_rect(const struct capy_dom_doc *dom,
                                  const struct capy_dl_px *dl,
                                  const struct capy_dl_px_node *nd,
                                  int32_t scroll_y, int want_pre,
                                  int32_t *bx0, int32_t *by0,
                                  int32_t *bx1, int32_t *by1) {
  size_t anc[16];
  size_t n_anc = 0u, cur, i, k, best_k = 16u;
  int found_pre = 0;
  const struct capy_dl_px_node *best = NULL;
  if (!dom || !dl || !nd || nd->dom_node == CAPY_DOM_NONE ||
      nd->dom_node >= dom->node_count)
    return 0;
  cur = nd->dom_node;
  while (cur != CAPY_DOM_NONE && cur < dom->node_count && n_anc < 16u) {
    if (dom->nodes[cur].type == CAPY_DOM_ELEMENT &&
        rpx_eq_ci(dom->nodes[cur].name, "pre"))
      found_pre = 1;
    anc[n_anc++] = cur;
    cur = dom->nodes[cur].parent;
  }
  if (want_pre && !found_pre) return 0;
  for (i = dl->node_count; i > 0u; --i) {
    const struct capy_dl_px_node *c = &dl->nodes[i - 1u];
    if (c == nd || c->kind != CAPY_DL_PX_RECT || c->w <= 0 || c->h <= 0 ||
        c->dom_node == CAPY_DOM_NONE)
      continue;
    for (k = 0u; k < n_anc && k < best_k; ++k) {
      if (c->dom_node == anc[k]) {
        best = c;
        best_k = k;
        break;
      }
    }
    if (best_k == 0u) break;
  }
  if (!best) return 0;
  *bx0 = best->x + (best->has_transform ? best->tx_px : 0);
  *by0 = (best->is_fixed ? best->y : (best->y - scroll_y)) +
         (best->has_transform ? best->ty_px : 0);
  *bx1 = *bx0 + best->w;
  *by1 = *by0 + best->h;
  return 1;
}

static void rpx_fill_rrect(uint32_t *out, uint32_t ow, uint32_t oh,
                           const struct rpx_clip *cl,
                           int32_t x, int32_t y, int32_t w, int32_t h,
                           int32_t r, uint32_t argb, uint8_t opacity) {
  int32_t y0, y1, x0, x1, py, px;
  uint32_t base_a = (((argb >> 24) & 0xFFu) * opacity + 127u) / 255u;
  if (w <= 0 || h <= 0 || base_a == 0u) return;
  y0 = y < cl->y0 ? cl->y0 : y;
  y1 = y + h; if (y1 > cl->y1) y1 = cl->y1;
  if (y1 > (int32_t)oh) y1 = (int32_t)oh;
  x0 = x < cl->x0 ? cl->x0 : x;
  x1 = x + w; if (x1 > cl->x1) x1 = cl->x1;
  if (x1 > (int32_t)ow) x1 = (int32_t)ow;
  if (x1 <= x0 || y1 <= y0) return;
  if (r > w / 2) r = w / 2;
  if (r > h / 2) r = h / 2;
  if (r < 0) r = 0;

  for (py = y0; py < y1; ++py) {
    uint32_t *line = out + (size_t)py * ow;
    int32_t ly = py - y;
    int near_y = (r > 0 && (ly < r || ly >= h - r));
    if (!near_y && base_a >= 255u) {
      uint32_t solid = 0xFF000000u | (argb & 0x00FFFFFFu);
      for (px = x0; px < x1; ++px) line[px] = solid;
      continue;
    }
    for (px = x0; px < x1; ++px) {
      int32_t lx = px - x;
      uint32_t cov = near_y ? (uint32_t)rpx_rrect_cov(lx, ly, w, h, r) : 255u;
      if (cov == 0u) continue;
      rpx_blend(line, px, argb, (base_a * cov + 127u) / 255u);
    }
  }
}

static void rpx_fill_gradient(uint32_t *out, uint32_t ow, uint32_t oh,
                              const struct rpx_clip *cl,
                              int32_t x, int32_t y, int32_t w, int32_t h,
                              int32_t r, uint32_t c0, uint32_t c1, uint32_t c2,
                              int stops, int32_t angle_deg, uint8_t opacity) {
  int32_t y0, y1, x0, x1, py, px;
  if (w <= 0 || h <= 0 || opacity == 0u) return;
  y0 = y < cl->y0 ? cl->y0 : y;
  y1 = y + h; if (y1 > cl->y1) y1 = cl->y1;
  if (y1 > (int32_t)oh) y1 = (int32_t)oh;
  x0 = x < cl->x0 ? cl->x0 : x;
  x1 = x + w; if (x1 > cl->x1) x1 = cl->x1;
  if (x1 > (int32_t)ow) x1 = (int32_t)ow;
  if (x1 <= x0 || y1 <= y0) return;
  for (py = y0; py < y1; ++py) {
    uint32_t *line = out + (size_t)py * ow;
    int32_t ly = py - y;
    for (px = x0; px < x1; ++px) {
      int32_t lx = px - x;
      uint32_t cov = (r > 0) ? (uint32_t)rpx_rrect_cov(lx, ly, w, h, r) : 255u;
      uint32_t c, a;
      if (cov == 0u) continue;
      c = rpx_eval_grad(c0, c1, c2, stops, angle_deg, lx, ly, w, h);
      a = ((((c >> 24) & 0xFFu) * opacity + 127u) / 255u) * cov / 255u;
      rpx_blend(line, px, c, a);
    }
  }
}

static void rpx_draw_shadow(uint32_t *out, uint32_t ow, uint32_t oh,
                            const struct rpx_clip *cl,
                            int32_t x, int32_t y, int32_t w, int32_t h,
                            int32_t r, int32_t sx, int32_t sy, int32_t blur,
                            uint32_t color) {
  int32_t steps, i;
  uint32_t base_a = (color >> 24) & 0xFFu;
  if (base_a == 0u) return;
  if (blur < 2) blur = 2;
  if (blur > 20) blur = 20;
  steps = 4;
  for (i = steps; i >= 1; --i) {
    int32_t exp = (blur * i) / (steps * 2);
    uint32_t sa = (base_a * (uint32_t)(steps + 1 - i)) / (uint32_t)(steps * 2);
    uint32_t sc = (sa << 24) | (color & 0x00FFFFFFu);
    rpx_fill_rrect(out, ow, oh, cl, x + sx - exp, y + sy - exp, w + exp * 2,
                   h + exp * 2, r + exp, sc, 255u);
  }
}

static void rpx_stroke_rrect(uint32_t *out, uint32_t ow, uint32_t oh,
                             const struct rpx_clip *cl,
                             int32_t x, int32_t y, int32_t w, int32_t h,
                             int32_t r, int32_t bw, uint32_t argb,
                             uint8_t opacity) {
  int32_t y0, y1, x0, x1, py, px;
  uint32_t base_a = (((argb >> 24) & 0xFFu) * opacity + 127u) / 255u;
  if (bw <= 0 || w <= 0 || h <= 0 || base_a == 0u) return;
  y0 = y < cl->y0 ? cl->y0 : y;
  y1 = y + h; if (y1 > cl->y1) y1 = cl->y1;
  if (y1 > (int32_t)oh) y1 = (int32_t)oh;
  x0 = x < cl->x0 ? cl->x0 : x;
  x1 = x + w; if (x1 > cl->x1) x1 = cl->x1;
  if (x1 > (int32_t)ow) x1 = (int32_t)ow;
  if (x1 <= x0 || y1 <= y0) return;
  for (py = y0; py < y1; ++py) {
    uint32_t *line = out + (size_t)py * ow;
    int32_t ly = py - y;
    for (px = x0; px < x1; ++px) {
      int32_t lx = px - x;
      int32_t on_edge = (lx < bw || lx >= w - bw || ly < bw || ly >= h - bw);
      int32_t outer = (r > 0) ? rpx_rrect_cov(lx, ly, w, h, r) : 255;
      int32_t inner = 255;
      if (outer == 0) continue;
      if (!on_edge && r > 0) {
        int32_t ir = r - bw;
        if (ir > 0 && lx >= bw && lx < w - bw && ly >= bw && ly < h - bw) {
          inner = rpx_rrect_cov(lx - bw, ly - bw, w - 2 * bw, h - 2 * bw, ir);
          if (inner >= 255) continue;
        } else {
          continue;
        }
      }
      {
        uint32_t cov = on_edge ? (uint32_t)outer
                               : (uint32_t)(outer > inner ? outer - inner : 0);
        rpx_blend(line, px, argb, (base_a * cov + 127u) / 255u);
      }
    }
  }
}

static void rpx_blit_bilinear(uint32_t *out, uint32_t ow, uint32_t oh,
                              const struct rpx_clip *cl,
                              int32_t dx, int32_t dy, int32_t dw, int32_t dh,
                              int32_t r, const uint32_t *src, uint32_t sw,
                              uint32_t sh, uint8_t opacity) {
  int32_t y, x;
  if (!src || dw <= 0 || dh <= 0 || sw == 0u || sh == 0u) return;
  for (y = 0; y < dh; ++y) {
    int32_t oy = dy + y;
    uint32_t sy_fp, sy0, sy1, fy;
    uint32_t *line;
    if (oy < cl->y0 || oy >= cl->y1 || oy < 0 || oy >= (int32_t)oh) continue;
    line = out + (size_t)oy * ow;
    sy_fp = (uint32_t)(((uint64_t)y * (sh > 1u ? sh - 1u : 0u) * 256u) / (uint64_t)dh);
    sy0 = sy_fp >> 8;
    sy1 = (sy0 + 1u < sh) ? sy0 + 1u : sy0;
    fy = sy_fp & 0xFFu;
    for (x = 0; x < dw; ++x) {
      int32_t ox = dx + x;
      uint32_t sx_fp, sx0, sx1, fx;
      uint32_t p00, p10, p01, p11, top, bot, col, cov;
      if (ox < cl->x0 || ox >= cl->x1 || ox < 0 || ox >= (int32_t)ow) continue;
      cov = (r > 0) ? (uint32_t)rpx_rrect_cov(x, y, dw, dh, r) : 255u;
      if (cov == 0u) continue;
      sx_fp = (uint32_t)(((uint64_t)x * (sw > 1u ? sw - 1u : 0u) * 256u) / (uint64_t)dw);
      sx0 = sx_fp >> 8;
      sx1 = (sx0 + 1u < sw) ? sx0 + 1u : sx0;
      fx = sx_fp & 0xFFu;
      p00 = src[(size_t)sy0 * sw + sx0];
      p10 = src[(size_t)sy0 * sw + sx1];
      p01 = src[(size_t)sy1 * sw + sx0];
      p11 = src[(size_t)sy1 * sw + sx1];
      top = rpx_lerp_argb(p00, p10, fx);
      bot = rpx_lerp_argb(p01, p11, fx);
      col = rpx_lerp_argb(top, bot, fy);
      rpx_blend(line, ox, col, (opacity * cov + 127u) / 255u);
    }
  }
}

static void rpx_fmt_mmss(uint32_t sec, char out[8]) {
  uint32_t m = sec / 60u, s = sec % 60u;
  if (m > 99u) m = 99u;
  out[0] = (char)('0' + (m / 10u));
  out[1] = (char)('0' + (m % 10u));
  out[2] = ':';
  out[3] = (char)('0' + (s / 10u));
  out[4] = (char)('0' + (s % 10u));
  out[5] = '\0';
}

static void rpx_blit_bg_clipped(uint32_t *out, uint32_t ow, uint32_t oh,
                                int32_t dx, int32_t dy, int32_t dw, int32_t dh,
                                int32_t r, const uint32_t *src, uint32_t sw,
                                uint32_t sh, uint8_t size_mode, uint8_t opacity,
                                int32_t cx0, int32_t cy0, int32_t cx1,
                                int32_t cy1) {
  int32_t y, x;
  int32_t sx0_i = 0, sy0_i = 0, sw_i = (int32_t)sw, sh_i = (int32_t)sh;
  if (!src || dw <= 0 || dh <= 0 || sw == 0u || sh == 0u) return;
  if (size_mode == 1u) { /* cover */
    if ((int64_t)sw * dh > (int64_t)sh * dw) {
      sw_i = (int32_t)(((int64_t)sh * dw) / dh);
      sx0_i = ((int32_t)sw - sw_i) / 2;
    } else {
      sh_i = (int32_t)(((int64_t)sw * dh) / dw);
      sy0_i = ((int32_t)sh - sh_i) / 2;
    }
  } else if (size_mode == 2u) { /* contain */
    int32_t nw = dw, nh = dh;
    if ((int64_t)sw * dh > (int64_t)sh * dw) nh = (int32_t)(((int64_t)dw * sh) / sw);
    else nw = (int32_t)(((int64_t)dh * sw) / sh);
    dx += (dw - nw) / 2;
    dy += (dh - nh) / 2;
    dw = nw; dh = nh;
  }
  if (sw_i <= 0 || sh_i <= 0 || dw <= 0 || dh <= 0) return;
  for (y = 0; y < dh; ++y) {
    int32_t oy = dy + y;
    uint32_t sy, *line;
    if (oy < cy0 || oy >= cy1 || oy < 0 || oy >= (int32_t)oh) continue;
    line = out + (size_t)oy * ow;
    sy = (uint32_t)(sy0_i + (int32_t)(((int64_t)y * sh_i) / dh));
    if (sy >= sh) sy = sh - 1u;
    for (x = 0; x < dw; ++x) {
      int32_t ox = dx + x;
      uint32_t sx, cov;
      if (ox < cx0 || ox >= cx1 || ox < 0 || ox >= (int32_t)ow) continue;
      cov = (r > 0) ? (uint32_t)rpx_rrect_cov(x, y, dw, dh, r) : 255u;
      if (cov == 0u) continue;
      sx = (uint32_t)(sx0_i + (int32_t)(((int64_t)x * sw_i) / dw));
      if (sx >= sw) sx = sw - 1u;
      rpx_blend(line, ox, src[(size_t)sy * sw + sx], (opacity * cov + 127u) / 255u);
    }
  }
}

static void rpx_draw_node(const struct capy_dom_doc *dom,
                          const struct capy_dl_px *dl,
                          const struct capy_dl_px_node *nd, uint32_t *out,
                          uint32_t out_w, uint32_t out_h, int32_t scroll_y,
                          const struct browser_render_px_opts *opts) {
  int32_t x = nd->x + (nd->has_transform ? nd->tx_px : 0);
  int32_t y = (nd->is_fixed ? nd->y : (nd->y - scroll_y)) +
              (nd->has_transform ? nd->ty_px : 0);
  uint8_t eff_op = rpx_eff_opacity(nd);
  struct rpx_clip cl = {0, 0, (int32_t)out_w, (int32_t)out_h};
  if (nd->is_sticky && !nd->is_fixed && y < nd->sticky_top) y = nd->sticky_top;
  if (y + nd->h < -40 || y > (int32_t)out_h + 40 || eff_op == 0u) return;
  if (nd->has_clip) {
    int32_t cl_y = nd->is_fixed ? nd->clip_y : (nd->clip_y - scroll_y);
    if (nd->clip_x > cl.x0) cl.x0 = nd->clip_x;
    if (cl_y > cl.y0) cl.y0 = cl_y;
    if (nd->clip_x + nd->clip_w < cl.x1) cl.x1 = nd->clip_x + nd->clip_w;
    if (cl_y + nd->clip_h < cl.y1) cl.y1 = cl_y + nd->clip_h;
    if (cl.x1 <= cl.x0 || cl.y1 <= cl.y0) return;
  }
  switch (nd->kind) {
  case CAPY_DL_PX_RECT:
    if (nd->has_shadow) rpx_draw_shadow(out, out_w, out_h, &cl, x, y, nd->w, nd->h, nd->radius, nd->shadow_x, nd->shadow_y, nd->shadow_blur, rpx_filter_color(nd->shadow_color, nd));
    if (nd->has_gradient) rpx_fill_gradient(out, out_w, out_h, &cl, x, y, nd->w, nd->h, nd->radius, rpx_filter_color(nd->grad_c0, nd), rpx_filter_color(nd->grad_c1, nd), rpx_filter_color(nd->grad_c2, nd), nd->grad_stops, nd->grad_angle_deg, eff_op);
    else if (((nd->color >> 24) & 0xFFu) > 0u) rpx_fill_rrect(out, out_w, out_h, &cl, x, y, nd->w, nd->h, nd->radius, rpx_filter_color(nd->color, nd), eff_op);
    if (opts && opts->resolve_image && nd->bg_image_len > 0u &&
        nd->bg_image_off <= dl->string_len && nd->bg_image_len <= dl->string_len - nd->bg_image_off) {
      const uint32_t *ipx = NULL; uint32_t iw = 0u, ih = 0u;
      if (opts->resolve_image(opts->image_ctx, dl->strings + nd->bg_image_off, nd->bg_image_len, &ipx, &iw, &ih) == 1 && ipx && iw > 0u && ih > 0u)
        rpx_blit_bg_clipped(out, out_w, out_h, x, y, nd->w, nd->h, nd->radius, ipx, iw, ih, nd->bg_image_size, eff_op, cl.x0, cl.y0, cl.x1, cl.y1);
    }
    {
      uint32_t bc = rpx_filter_color(nd->border_color, nd);
      if (nd->border_w[0] > 0 && nd->border_w[0] == nd->border_w[1] && nd->border_w[0] == nd->border_w[2] && nd->border_w[0] == nd->border_w[3]) {
        rpx_stroke_rrect(out, out_w, out_h, &cl, x, y, nd->w, nd->h, nd->radius, nd->border_w[0], bc, eff_op);
      } else {
        if (nd->border_w[0] > 0) rpx_fill_rrect(out, out_w, out_h, &cl, x, y, nd->w, nd->border_w[0], 0, bc, eff_op);
        if (nd->border_w[2] > 0) rpx_fill_rrect(out, out_w, out_h, &cl, x, y + nd->h - nd->border_w[2], nd->w, nd->border_w[2], 0, bc, eff_op);
        if (nd->border_w[3] > 0) rpx_fill_rrect(out, out_w, out_h, &cl, x, y, nd->border_w[3], nd->h, 0, bc, eff_op);
        if (nd->border_w[1] > 0) rpx_fill_rrect(out, out_w, out_h, &cl, x + nd->w - nd->border_w[1], y, nd->border_w[1], nd->h, 0, bc, eff_op);
      }
    }
    if (opts && opts->resolve_iframe && nd->dom_node != CAPY_DOM_NONE && nd->w > 8 && nd->h > 8) {
      const char *ftxt = NULL, *forig = NULL; size_t flen = 0u;
      uint32_t fbg = 0xFFECFDF5u, ffg = 0xFF065F46u; int floaded = 0;
      if (opts->resolve_iframe(opts->iframe_ctx, nd->dom_node, &ftxt, &flen, &fbg, &ffg, &forig, &floaded) == 1) {
        struct rpx_clip icl = {x + 2, y + 2, x + nd->w - 2, y + nd->h - 2};
        if (icl.x0 < cl.x0) icl.x0 = cl.x0;
        if (icl.y0 < cl.y0) icl.y0 = cl.y0;
        if (icl.x1 > cl.x1) icl.x1 = cl.x1;
        if (icl.y1 > cl.y1) icl.y1 = cl.y1;
        if (icl.x1 > icl.x0 && icl.y1 > icl.y0) {
          rpx_fill_rrect(out, out_w, out_h, &icl, x + 2, y + 2, nd->w - 4, nd->h - 4, nd->radius > 2 ? nd->radius - 2 : 0, fbg, eff_op);
          if (ftxt && flen > 0u) browser_font_draw_clipped(out, out_w, out_h, x + 8, y + 8, icl.x0, icl.y0, icl.x1 - 4, icl.y1, ftxt, flen, 12u, 0, ffg, eff_op, 0);
        }
        (void)forig; (void)floaded;
      }
    }
    break;

    case CAPY_DL_PX_TEXT:
      if (nd->text_len > 0u) {
        int32_t bx0, by0, bx1, by1;
        struct rpx_clip tcl = cl;
        uint32_t tc = rpx_filter_color(nd->color, nd);
        const char *ts = dl->strings + nd->text_off;
        if (rpx_find_ancestor_rect(dom, dl, nd, scroll_y, 1,
                                   &bx0, &by0, &bx1, &by1)) {
          if (bx0 + 4 > tcl.x0) tcl.x0 = bx0 + 4;
          if (by0 + 2 > tcl.y0) tcl.y0 = by0 + 2;
          if (bx1 - 4 < tcl.x1) tcl.x1 = bx1 - 4;
          if (by1 - 2 < tcl.y1) tcl.y1 = by1 - 2;
          if (tcl.x1 <= tcl.x0 || tcl.y1 <= tcl.y0) break;
        }
        {
          int32_t adv = browser_font_draw_styled(
              out, out_w, out_h, x, y, tcl.x0, tcl.y0, tcl.x1, tcl.y1, ts,
              nd->text_len, (nd->font_size ? nd->font_size : 14u) * 64u,
              nd->font_bold, nd->font_italic, tc, eff_op, 0, NULL);
          if (nd->underline && adv > 0) {
            int32_t uy = y + (int32_t)browser_font_ascent(nd->font_size) + 2;
            rpx_fill_rrect(out, out_w, out_h, &tcl, x, uy, adv, 1, 0,
                           0xFF000000u | (tc & 0x00FFFFFFu), eff_op);
          }
        }
      }
      break;

    case CAPY_DL_PX_SVG:
      if (dom && nd->dom_node != CAPY_DOM_NONE) {
        int32_t bx0, by0, bx1, by1, dw = nd->w, dh = nd->h;
        struct rpx_clip scl = cl;
        if (rpx_find_ancestor_rect(dom, dl, nd, scroll_y, 0,
                                   &bx0, &by0, &bx1, &by1)) {
          if (bx0 + 1 > scl.x0) scl.x0 = bx0 + 1;
          if (by0 + 1 > scl.y0) scl.y0 = by0 + 1;
          if (bx1 - 1 < scl.x1) scl.x1 = bx1 - 1;
          if (by1 - 1 < scl.y1) scl.y1 = by1 - 1;
          if (dw > 0 && x >= bx0 && x < bx1 - 4 && x + dw > bx1 - 4) {
            int32_t avail_w = bx1 - x - 4;
            if (avail_w >= 8) {
              dh = (int32_t)(((int64_t)dh * avail_w) / dw);
              if (dh < 1) dh = 1;
              dw = avail_w;
            }
          }
        }
        (void)browser_svg_draw_dom_node_clipped(dom, nd->dom_node, out, out_w,
                                                out_h, x, y, dw, dh,
                                                scl.x0, scl.y0, scl.x1, scl.y1);
      }
      break;

    case CAPY_DL_PX_IMAGE: {
      int drew = 0;
      if (opts && opts->resolve_image && nd->url_len > 0u) {
        const uint32_t *ipx = NULL;
        uint32_t iw = 0u, ih = 0u;
        if (opts->resolve_image(opts->image_ctx, dl->strings + nd->url_off,
                                nd->url_len, &ipx, &iw, &ih) == 1 &&
            ipx && iw > 0u && ih > 0u) {
          rpx_blit_bilinear(out, out_w, out_h, &cl, x, y, nd->w, nd->h, nd->radius,
                            ipx, iw, ih, nd->opacity);
          drew = 1;
        }
      }
      if (!drew) {
        rpx_fill_rrect(out, out_w, out_h, &cl, x, y, nd->w, nd->h, nd->radius,
                       0xFFE2E8F0u, 255u);
        rpx_stroke_rrect(out, out_w, out_h, &cl, x, y, nd->w, nd->h, nd->radius, 1,
                         0xFF94A3B8u, 255u);
        if (nd->label_len > 0u) {
          int32_t tx1 = x + nd->w - 4;
          if (tx1 > cl.x1) tx1 = cl.x1;
          browser_font_draw_clipped(out, out_w, out_h, x + 6, y + 6, cl.x0,
                                    cl.y0, tx1, cl.y1,
                                    dl->strings + nd->label_off, nd->label_len,
                                    12u, 0, 0xFF475569u, 255u, 0);
        }
      }
      break;
    }

    case CAPY_DL_PX_VIDEO: {
      int drew = 0, playing = 0;
      uint32_t fidx = 0u, fcnt = 0u;
      int32_t bar_h = (nd->h >= 40) ? 36 : 0;
      int32_t ch = nd->h - bar_h;
      if (opts && opts->resolve_video && nd->url_len > 0u) {
        const uint32_t *vpx = NULL;
        uint32_t vw = 0u, vh = 0u;
        if (opts->resolve_video(opts->video_ctx, dl->strings + nd->url_off,
                                nd->url_len, nd->dom_node, nd->media_flags,
                                &vpx, &vw, &vh, &playing, &fidx, &fcnt) == 1 &&
            vpx && vw > 0u && vh > 0u) {
          rpx_blit_bilinear(out, out_w, out_h, &cl, x, y, nd->w, ch, nd->radius,
                            vpx, vw, vh, 255u);
          drew = 1;
        }
      }
      if (!drew && opts && opts->resolve_image && nd->poster_len > 0u) {
        const uint32_t *ipx = NULL;
        uint32_t iw = 0u, ih = 0u;
        if (opts->resolve_image(opts->image_ctx, dl->strings + nd->poster_off,
                                nd->poster_len, &ipx, &iw, &ih) == 1 &&
            ipx && iw > 0u && ih > 0u) {
          rpx_blit_bilinear(out, out_w, out_h, &cl, x, y, nd->w, ch, nd->radius,
                            ipx, iw, ih, 255u);
          drew = 1;
        }
      }
      if (!drew) {
        int32_t tx1 = x + nd->w;
        if (tx1 > cl.x1) tx1 = cl.x1;
        rpx_fill_rrect(out, out_w, out_h, &cl, x, y, nd->w, ch, nd->radius,
                       0xFF0F172Au, 255u);
        browser_font_draw_clipped(out, out_w, out_h, x + nd->w / 2 - 42,
                                  y + ch / 2 - 8, cl.x0, cl.y0, tx1, cl.y1,
                                  "Carregando video...", 19u, 12u, 0,
                                  0xFF94A3B8u, 255u, 0);
      }
      if (bar_h > 0) {
        int32_t by = y + ch;
        int32_t track_x = x + 78, track_w = nd->w - 190;
        int32_t px1 = x + 64, tx1 = x + nd->w - 4;
        char tbuf[16];
        if (px1 > cl.x1) px1 = cl.x1;
        if (tx1 > cl.x1) tx1 = cl.x1;
        rpx_fill_rrect(out, out_w, out_h, &cl, x, by, nd->w, bar_h, 0, 0xE60B0F17u, 255u);
        /* Play/Pause pill */
        rpx_fill_rrect(out, out_w, out_h, &cl, x + 8, by + 6, 58, 24, 12,
                       playing ? 0xFF16A34Au : 0xFFEF4444u, 255u);
        browser_font_draw_clipped(out, out_w, out_h, x + 16, by + 10, cl.x0,
                                  cl.y0, px1, cl.y1,
                                  playing ? "PAUSE" : "PLAY",
                                  playing ? 5u : 4u, 12u, 1, 0xFFFFFFFFu, 255u,
                                  0);
        if (track_w > 20) {
          int32_t prog = 0;
          rpx_fill_rrect(out, out_w, out_h, &cl, track_x, by + 15, track_w, 5, 3,
                         0xFF334155u, 255u);
          if (fcnt > 1u)
            prog = (int32_t)(((int64_t)track_w * ((fidx % fcnt) + 1u)) / fcnt);
          else if (fcnt == 1u)
            prog = track_w;
          if (prog > 0) {
            rpx_fill_rrect(out, out_w, out_h, &cl, track_x, by + 15, prog, 5, 3,
                           0xFFFF0033u, 255u);
            rpx_fill_rrect(out, out_w, out_h, &cl, track_x + prog - 5, by + 12, 10,
                           10, 5, 0xFFFFFFFFu, 255u);
          }
        }
        /* Timestamp + Mute badge */
        {
          char c0[8], c1[8];
          uint32_t el = opts ? opts->video_elapsed_sec : (fidx / 15u);
          uint32_t dur = opts ? opts->video_duration_sec : 0u;
          rpx_fmt_mmss(el, c0);
          rpx_fmt_mmss(dur, c1);
          tbuf[0] = c0[0]; tbuf[1] = c0[1]; tbuf[2] = ':'; tbuf[3] = c0[3]; tbuf[4] = c0[4];
          tbuf[5] = '/'; tbuf[6] = c1[0]; tbuf[7] = c1[1]; tbuf[8] = ':'; tbuf[9] = c1[3];
          tbuf[10] = c1[4]; tbuf[11] = '\0';
          browser_font_draw_clipped(out, out_w, out_h, x + nd->w - 102, by + 10,
                                    cl.x0, cl.y0, tx1, cl.y1, tbuf, 11u, 12u, 0,
                                    0xFFE2E8F0u, 255u, 0);
        }
      }
      break;
    }

    case CAPY_DL_PX_INPUT: {
      int focused = (opts && opts->focused_input_dom_node == nd->dom_node &&
                     nd->dom_node != CAPY_DOM_NONE);
      int is_pw = (nd->media_flags & CAPY_DL_INPUT_PASSWORD) != 0u;
      const char *txt = NULL;
      size_t tlen = 0u;
      uint32_t tc = 0xFF0F172Au;
      rpx_fill_rrect(out, out_w, out_h, &cl, x, y, nd->w, nd->h, nd->radius,
                     nd->color ? nd->color : 0xFFFFFFFFu, 255u);
      rpx_stroke_rrect(out, out_w, out_h, &cl, x, y, nd->w, nd->h, nd->radius,
                       focused ? 2 : 1, focused ? 0xFF0F766Eu : nd->border_color,
                       255u);
      if (focused && opts->focused_input_text) {
        txt = opts->focused_input_text; tlen = opts->focused_input_len;
      } else if (nd->text_len > 0u) {
        txt = dl->strings + nd->text_off; tlen = nd->text_len;
      } else if (nd->label_len > 0u) {
        txt = dl->strings + nd->label_off; tlen = nd->label_len;
        tc = 0xFF64748Bu; is_pw = 0;
      }
      if (txt && tlen > 0u) {
        int32_t ty = y + (nd->h - (int32_t)browser_font_line_height(nd->font_size)) / 2;
        int32_t tx1 = x + nd->w - 8;
        if (tx1 > cl.x1) tx1 = cl.x1;
        if (focused && opts->focused_input_text &&
            opts->focused_sel_end > opts->focused_sel_start &&
            opts->focused_sel_end <= opts->focused_input_len) {
          int32_t sx0 = x + 10 +
                        (int32_t)browser_font_measure(opts->focused_input_text,
                                                      opts->focused_sel_start,
                                                      nd->font_size, 0);
          int32_t sx1 = x + 10 +
                        (int32_t)browser_font_measure(opts->focused_input_text,
                                                      opts->focused_sel_end,
                                                      nd->font_size, 0);
          if (sx1 > tx1) sx1 = tx1;
          if (sx1 > sx0)
            rpx_fill_rrect(out, out_w, out_h, &cl, sx0, y + 6, sx1 - sx0,
                           nd->h - 12, 2, 0xFFBFDBFEu, 200u);
        }
        browser_font_draw_clipped(out, out_w, out_h, x + 10, ty, cl.x0, cl.y0,
                                  tx1, cl.y1, txt, tlen, nd->font_size, 0, tc,
                                  255u, is_pw);
      }
      if ((nd->media_flags & (CAPY_DL_INPUT_CHECKBOX | CAPY_DL_INPUT_RADIO)) &&
          (nd->media_flags & CAPY_DL_INPUT_CHECKED)) {
        int32_t sz = (nd->h < nd->w ? nd->h : nd->w) - 8;
        if (sz > 4) {
          rpx_fill_rrect(out, out_w, out_h, &cl, x + (nd->w - sz) / 2,
                         y + (nd->h - sz) / 2, sz, sz,
                         (nd->media_flags & CAPY_DL_INPUT_RADIO) ? sz / 2 : 2,
                         0xFF0F766Eu, 255u);
        }
      }
      if (focused) {
        int32_t cx = x + 10;
        if (opts->focused_input_text && opts->focused_input_cursor > 0u) {
          cx += (int32_t)browser_font_measure(opts->focused_input_text,
                                              opts->focused_input_cursor,
                                              nd->font_size, 0);
        }
        if (cx < x + nd->w - 4)
          rpx_fill_rrect(out, out_w, out_h, &cl, cx, y + 6, 2, nd->h - 12, 0,
                         0xFF0F766Eu, 255u);
      }
      break;
    }

    case CAPY_DL_PX_BUTTON: {
      const char *lbl = nd->text_len ? (dl->strings + nd->text_off) : "";
      size_t ll = nd->text_len;
      uint32_t bg = nd->color;
      uint32_t fg = nd->fg_color;
      if (bg && (bg >> 24) > 0u) {
        rpx_fill_rrect(out, out_w, out_h, &cl, x, y, nd->w, nd->h, nd->radius,
                       bg, nd->opacity ? nd->opacity : 255u);
      }
      if (nd->border_color && (nd->border_color >> 24) > 0u)
        rpx_stroke_rrect(out, out_w, out_h, &cl, x, y, nd->w, nd->h, nd->radius,
                         1, nd->border_color, nd->opacity ? nd->opacity : 255u);
      if (ll > 0u) {
        uint32_t tw = browser_font_measure(lbl, ll, nd->font_size, nd->font_bold);
        int32_t tx = x + (nd->w - (int32_t)tw) / 2;
        int32_t ty = y + (nd->h - (int32_t)browser_font_line_height(nd->font_size)) / 2;
        int32_t tx1 = x + nd->w - 4;
        if (tx < x + 4) tx = x + 4;
        if (tx1 > cl.x1) tx1 = cl.x1;
        if (!fg) {
          uint32_t lum = (((bg >> 16) & 0xFFu) * 299u +
                          ((bg >> 8) & 0xFFu) * 587u +
                          (bg & 0xFFu) * 114u) / 1000u;
          fg = ((bg >> 24) == 0u || lum >= 150u) ? 0xFF0F172Au : 0xFFFFFFFFu;
        }
        browser_font_draw_clipped(out, out_w, out_h, tx, ty, cl.x0, cl.y0, tx1,
                                  cl.y1, lbl, ll, nd->font_size, nd->font_bold,
                                  fg, nd->opacity ? nd->opacity : 255u, 0);
      }
      break;
    }

    case CAPY_DL_PX_CANVAS: {
      int drew = 0;
      if (opts && opts->resolve_canvas) {
        const uint32_t *cpx = NULL;
        uint32_t cw = 0u, ch = 0u;
        if (opts->resolve_canvas(opts->canvas_ctx, nd->dom_node, &cpx, &cw,
                                 &ch) == 1 &&
            cpx && cw > 0u && ch > 0u) {
          rpx_blit_bilinear(out, out_w, out_h, &cl, x, y, nd->w, nd->h, nd->radius,
                            cpx, cw, ch, 255u);
          drew = 1;
        }
      }
      if (!drew) {
        rpx_fill_rrect(out, out_w, out_h, &cl, x, y, nd->w, nd->h, nd->radius,
                       0xFF0F172Au, 255u);
      }
      if (nd->border_color)
        rpx_stroke_rrect(out, out_w, out_h, &cl, x, y, nd->w, nd->h, nd->radius, 1,
                         nd->border_color, 255u);
      break;
    }

    case CAPY_DL_PX_HR:
      rpx_fill_rrect(out, out_w, out_h, &cl, x, y, nd->w, nd->h > 0 ? nd->h : 1, 0, nd->color ? nd->color : 0xFFCBD5E1u, 255u);
      break;
    default: break;
  }
}

int browser_render_px(const struct capy_dom_doc *dom,
                      const struct capy_dl_px *dl, uint32_t *out,
                      uint32_t out_w, uint32_t out_h, int32_t scroll_y,
                      const struct browser_render_px_opts *opts) {
  size_t i;
  int has_neg = 0, has_pos = 0;
  struct rpx_clip full_cl;
  if (!dl || !out || out_w == 0u || out_h == 0u) return -1;
  full_cl.x0 = 0; full_cl.y0 = 0;
  full_cl.x1 = (int32_t)out_w; full_cl.y1 = (int32_t)out_h;

  if (dl->has_page_gradient) {
    rpx_fill_gradient(out, out_w, out_h, &full_cl, 0, 0, (int32_t)out_w, (int32_t)out_h,
                      0, dl->page_grad_c0, dl->page_grad_c1, dl->page_grad_c2,
                      dl->page_grad_stops, dl->page_grad_angle_deg, 255u);
  } else {
    uint32_t bg = dl->page_bg ? (0xFF000000u | (dl->page_bg & 0x00FFFFFFu))
                              : 0xFFFFFFFFu;
    size_t k, total = (size_t)out_w * out_h;
    for (k = 0u; k < total; ++k) out[k] = bg;
  }
  for (i = 0u; i < dl->node_count; ++i) {
    if (dl->nodes[i].z_index < 0) has_neg = 1;
    else if (dl->nodes[i].z_index > 0) has_pos = 1;
  }
  /* Negative z-index layer */
  if (has_neg) {
    for (i = 0u; i < dl->node_count; ++i)
      if (dl->nodes[i].z_index < 0)
        rpx_draw_node(dom, dl, &dl->nodes[i], out, out_w, out_h, scroll_y, opts);
  }
  /* Default z-index == 0 layer (document order) */
  for (i = 0u; i < dl->node_count; ++i)
    if (dl->nodes[i].z_index == 0)
      rpx_draw_node(dom, dl, &dl->nodes[i], out, out_w, out_h, scroll_y, opts);
  /* Positive z-index layer (ascending stable pass) */
  if (has_pos) {
    int32_t prev_z = 0;
    for (;;) {
      int32_t next_z = 0x7FFFFFFF;
      int found = 0;
      for (i = 0u; i < dl->node_count; ++i) {
        int32_t z = dl->nodes[i].z_index;
        if (z > prev_z && z < next_z) { next_z = z; found = 1; }
      }
      if (!found) break;
      for (i = 0u; i < dl->node_count; ++i)
        if (dl->nodes[i].z_index == next_z)
          rpx_draw_node(dom, dl, &dl->nodes[i], out, out_w, out_h, scroll_y, opts);
      prev_z = next_z;
    }
  }
  /* Thin macOS/Windows overlay scrollbar (track + rounded translucent thumb). */
  if (dl->content_height > (int32_t)out_h && out_w >= 20u && out_h >= 40u) {
    int32_t sb_w = 6, sb_x = (int32_t)out_w - 10, track_h = (int32_t)out_h - 8;
    int32_t max_sy = dl->content_height - (int32_t)out_h;
    int32_t th = (int32_t)(((int64_t)track_h * (int64_t)out_h) / dl->content_height);
    int32_t sy_c = scroll_y < 0 ? 0 : (scroll_y > max_sy ? max_sy : scroll_y), ty;
    int hov = (opts && opts->scrollbar_hovered);
    if (th < 28) th = 28;
    if (th > track_h) th = track_h;
    ty = 4 + (max_sy > 0 ? (int32_t)(((int64_t)(track_h - th) * sy_c) / max_sy) : 0);
    rpx_fill_rrect(out, out_w, out_h, &full_cl, sb_x, 4, sb_w, track_h, 3, 0xFF94A3B8u, hov ? 52u : 22u);
    rpx_fill_rrect(out, out_w, out_h, &full_cl, sb_x, ty, sb_w, th, 3, hov ? 0xFF475569u : 0xFF64748Bu, hov ? 168u : 104u);
  }
  return 0;
}

static int rpx_node_hit_px(const struct capy_dl_px_node *nd,
                           int32_t px, int32_t py, int32_t scroll_y) {
  int32_t y;
  if (!nd) return 0;
  y = nd->is_fixed ? nd->y : (nd->y - scroll_y);
  if (!nd->is_fixed && nd->is_sticky && y < nd->sticky_top) y = nd->sticky_top;
  if (nd->clip_w > 0 && nd->clip_h > 0) {
    int32_t cy = nd->is_fixed ? nd->clip_y : (nd->clip_y - scroll_y);
    if (px < nd->clip_x || px >= nd->clip_x + nd->clip_w ||
        py < cy || py >= cy + nd->clip_h) {
      return 0;
    }
  }
  return px >= nd->x && px < nd->x + nd->w && py >= y && py < y + nd->h;
}

const struct capy_dl_px_node *browser_dl_px_hit_link(
    const struct capy_dl_px *dl, int32_t px, int32_t py, int32_t scroll_y) {
  size_t i;
  const struct capy_dl_px_node *best = NULL;
  if (!dl) return NULL;
  for (i = 0u; i < dl->node_count; ++i) {
    const struct capy_dl_px_node *nd = &dl->nodes[i];
    if (nd->kind != CAPY_DL_PX_LINK || nd->url_len == 0u) continue;
    if (!rpx_node_hit_px(nd, px, py, scroll_y)) continue;
    if (!best || nd->z_index >= best->z_index) best = nd;
  }
  return best;
}

const struct capy_dl_px_node *browser_dl_px_hit_control(
    const struct capy_dl_px *dl, int32_t px, int32_t py, int32_t scroll_y) {
  size_t i;
  const struct capy_dl_px_node *best = NULL;
  if (!dl) return NULL;
  for (i = 0u; i < dl->node_count; ++i) {
    const struct capy_dl_px_node *nd = &dl->nodes[i];
    if (nd->kind != CAPY_DL_PX_INPUT && nd->kind != CAPY_DL_PX_BUTTON &&
        nd->kind != CAPY_DL_PX_VIDEO)
      continue;
    if (!rpx_node_hit_px(nd, px, py, scroll_y)) continue;
    if (!best || nd->z_index >= best->z_index) best = nd;
  }
  return best;
}

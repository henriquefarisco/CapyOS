#include "gui/core/internal/compositor_v2_internal.h"
#include "gui/core/internal/compositor_v2_lut.h"

#if defined(__SSE2__) && !defined(__AVX2__)
#include <emmintrin.h>
#endif

static uint32_t isqrt_u32(uint32_t n) {
  uint32_t x = n;
  uint32_t c = 0u;
  uint32_t d = 1u << 30;
  while (d > n) d >>= 2;
  while (d != 0u) {
    if (x >= c + d) {
      x -= c + d;
      c = (c >> 1) + d;
    } else {
      c >>= 1;
    }
    d >>= 2;
  }
  return c;
}

static int64_t rect_end_i64(int32_t start, uint32_t extent) {
  return (int64_t)start + (int64_t)extent;
}

int comp2_surface_clip(const struct gui_surface *dst,
                       const struct gui_rect *clip,
                       const struct gui_rect *rect, struct gui_rect *out) {
  if (!dst || !dst->pixels || !rect || !out) return 0;
  if (dst->width == 0u || dst->height == 0u || dst->pitch / 4u < dst->width)
    return 0;
  if (rect->width == 0u || rect->height == 0u) return 0;

  int64_t x0 = rect->x;
  int64_t y0 = rect->y;
  int64_t x1 = rect_end_i64(rect->x, rect->width);
  int64_t y1 = rect_end_i64(rect->y, rect->height);

  if (x0 < 0) x0 = 0;
  if (y0 < 0) y0 = 0;
  if (x1 > (int64_t)dst->width) x1 = (int64_t)dst->width;
  if (y1 > (int64_t)dst->height) y1 = (int64_t)dst->height;

  if (clip) {
    int64_t cx0 = clip->x;
    int64_t cy0 = clip->y;
    int64_t cx1 = rect_end_i64(clip->x, clip->width);
    int64_t cy1 = rect_end_i64(clip->y, clip->height);
    if (cx0 > x0) x0 = cx0;
    if (cy0 > y0) y0 = cy0;
    if (cx1 < x1) x1 = cx1;
    if (cy1 < y1) y1 = cy1;
  }

  if (x0 >= x1 || y0 >= y1) return 0;
  out->x = (int32_t)x0;
  out->y = (int32_t)y0;
  out->width = (uint32_t)(x1 - x0);
  out->height = (uint32_t)(y1 - y0);
  return 1;
}

static inline uint32_t lin_blend_chan(uint8_t d8, uint8_t s8, uint32_t eff) {
  uint32_t d_lin = k_srgb8_to_lin16[d8];
  uint32_t s_lin = k_srgb8_to_lin16[s8];
  uint32_t inv = 255u - eff;
  uint32_t num = s_lin * eff + d_lin * inv + 128u;
  uint32_t out_lin = (num + (num >> 8)) >> 8;
  uint32_t idx = out_lin >> 4;
  if (idx > 4095u) idx = 4095u;
  return (uint32_t)k_lin12_to_srgb8[idx];
}

uint32_t comp2_blend_over_cov(uint32_t dst_rgb, uint32_t src_rgb, uint8_t alpha,
                              uint8_t cov255) {
  uint32_t prod = (uint32_t)alpha * (uint32_t)cov255 + 128u;
  uint32_t eff = (prod + (prod >> 8)) >> 8;
  if (eff == 0u) return dst_rgb;
  if (eff >= 255u) return src_rgb & 0x00FFFFFFu;

  uint8_t sr = (uint8_t)((src_rgb >> 16) & 0xFFu);
  uint8_t sg = (uint8_t)((src_rgb >> 8) & 0xFFu);
  uint8_t sb = (uint8_t)(src_rgb & 0xFFu);
  uint8_t dr = (uint8_t)((dst_rgb >> 16) & 0xFFu);
  uint8_t dg = (uint8_t)((dst_rgb >> 8) & 0xFFu);
  uint8_t db = (uint8_t)(dst_rgb & 0xFFu);

  uint32_t r = lin_blend_chan(dr, sr, eff);
  uint32_t g = lin_blend_chan(dg, sg, eff);
  uint32_t b = lin_blend_chan(db, sb, eff);
  return (r << 16) | (g << 8) | b;
}

uint32_t comp2_blend_over_argb(uint32_t dst_rgb, uint32_t src_rgb,
                               uint8_t alpha) {
  return comp2_blend_over_cov(dst_rgb, src_rgb, alpha, 255u);
}

void comp2_blend_scanline(uint32_t *dst, uint32_t src_rgb, uint8_t alpha,
                          size_t count) {
  if (!dst || count == 0u || alpha == 0u) return;
  uint32_t opaque = src_rgb & 0x00FFFFFFu;
  if (alpha == 255u) {
    size_t i = 0u;
#if defined(__SSE2__) && !defined(__AVX2__)
    __m128i v = _mm_set1_epi32((int)opaque);
    while (i + 4u <= count) {
      _mm_storeu_si128((__m128i *)(dst + i), v);
      i += 4u;
    }
#endif
    while (i < count) {
      dst[i++] = opaque;
    }
    return;
  }

  uint32_t a = (uint32_t)alpha + 1u;
  uint32_t inv = 256u - a;
  uint32_t s_rb = (opaque & 0x00FF00FFu) * a;
  uint32_t s_g = ((opaque >> 8) & 0xFFu) * a;
  size_t i = 0u;

#if defined(__SSE2__) && !defined(__AVX2__)
  if (count >= 4u) {
    uint16_t a16 = (uint16_t)a;
    uint16_t inv16 = (uint16_t)inv;
    __m128i v_zero = _mm_setzero_si128();
    __m128i v_inv = _mm_set1_epi16((short)inv16);
    __m128i v_src = _mm_unpacklo_epi8(_mm_set1_epi32((int)opaque), v_zero);
    __m128i v_sa = _mm_mullo_epi16(v_src, _mm_set1_epi16((short)a16));
    __m128i v_mask = _mm_set1_epi32(0x00FFFFFF);
    for (; i + 4u <= count; i += 4u) {
      __m128i d4 = _mm_loadu_si128((const __m128i *)(dst + i));
      __m128i lo = _mm_unpacklo_epi8(d4, v_zero);
      __m128i hi = _mm_unpackhi_epi8(d4, v_zero);
      lo = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(lo, v_inv), v_sa), 8);
      hi = _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(hi, v_inv), v_sa), 8);
      _mm_storeu_si128((__m128i *)(dst + i),
                       _mm_and_si128(_mm_packus_epi16(lo, hi), v_mask));
    }
  }
#endif

  for (; i < count; ++i) {
    uint32_t d = dst[i];
    uint32_t rb = (((d & 0x00FF00FFu) * inv + s_rb) >> 8) & 0x00FF00FFu;
    uint32_t g = ((((d >> 8) & 0xFFu) * inv + s_g) >> 8) & 0xFFu;
    dst[i] = rb | (g << 8);
  }
}

uint32_t comp2_apply_brightness(uint32_t rgb, uint8_t brightness_pct) {
  if (brightness_pct >= 100u) return rgb & 0x00FFFFFFu;
  uint32_t pct = brightness_pct < 25u ? 25u : brightness_pct;
  uint32_t r = ((rgb >> 16) & 0xFFu) * pct / 100u;
  uint32_t g = ((rgb >> 8) & 0xFFu) * pct / 100u;
  uint32_t b = (rgb & 0xFFu) * pct / 100u;
  return (r << 16) | (g << 8) | b;
}

/* Rounded fills must use the same alpha math at the corners and on
 * the horizontal spans, otherwise a translucent hover has square seams. */
static void blend_rounded_pixel(uint32_t *dst, uint32_t color, uint8_t alpha,
                                uint8_t coverage) {
  uint32_t product = (uint32_t)alpha * coverage + 128u;
  uint8_t opacity = (uint8_t)((product + (product >> 8)) >> 8);
  comp2_blend_scanline(dst, color, opacity, 1u);
}


uint32_t comp2_adjust_brightness(uint32_t rgb, uint32_t pct_100) {
  uint32_t r = ((rgb >> 16) & 0xFFu) * pct_100 / 100u;
  uint32_t g = ((rgb >> 8) & 0xFFu) * pct_100 / 100u;
  uint32_t b = (rgb & 0xFFu) * pct_100 / 100u;
  if (r > 255u) r = 255u;
  if (g > 255u) g = 255u;
  if (b > 255u) b = 255u;
  return (r << 16) | (g << 8) | b;
}

void comp2_fill_rounded_rect_vgrad(struct gui_surface *dst,
                                   const struct gui_rect *clip,
                                   const struct gui_rect *rect, uint32_t radius,
                                   uint32_t top_rgb, uint32_t bottom_rgb,
                                   uint8_t alpha) {
  struct gui_rect area;
  if (alpha == 0u || !comp2_surface_clip(dst, clip, rect, &area)) return;

  uint32_t max_r = (rect->width < rect->height ? rect->width : rect->height) / 2u;
  if (radius > max_r) radius = max_r;
  int32_t r = (int32_t)radius;
  int32_t rw = (int32_t)rect->width;
  int32_t rh = (int32_t)rect->height;
  uint32_t pitch_px = dst->pitch / 4u;
  uint32_t denom = (rect->height > 1u) ? (rect->height - 1u) : 1u;

  uint32_t tr = (top_rgb >> 16) & 0xFFu;
  uint32_t tg = (top_rgb >> 8) & 0xFFu;
  uint32_t tb = top_rgb & 0xFFu;
  uint32_t br = (bottom_rgb >> 16) & 0xFFu;
  uint32_t bg = (bottom_rgb >> 8) & 0xFFu;
  uint32_t bb = bottom_rgb & 0xFFu;

  for (uint32_t row = 0u; row < area.height; ++row) {
    int32_t gy = area.y + (int32_t)row;
    int32_t ly = gy - rect->y;
    uint32_t t256 = ((uint32_t)ly * 256u) / denom;
    uint32_t inv = 256u - t256;
    uint32_t cr = (tr * inv + br * t256) >> 8;
    uint32_t cg = (tg * inv + bg * t256) >> 8;
    uint32_t cb = (tb * inv + bb * t256) >> 8;
    uint32_t row_rgb = (cr << 16) | (cg << 8) | cb;
    uint32_t *line = dst->pixels + (size_t)gy * pitch_px;
    if (r == 0 || (ly >= r && ly < rh - r)) {
      comp2_blend_scanline(line + area.x, row_rgb, alpha, area.width);
      continue;
    }
    for (uint32_t col = 0u; col < area.width; ++col) {
      int32_t gx = area.x + (int32_t)col;
      int32_t lx = gx - rect->x;
      if (lx >= r && lx < rw - r) {
        size_t span = (size_t)(area.x + (int32_t)area.width - gx);
        int32_t mid_end = (rect->x + rw - r) - gx;
        if (mid_end > 0 && (size_t)mid_end < span) span = (size_t)mid_end;
        if (span > 0u) {
          comp2_blend_scanline(line + gx, row_rgb, alpha, span);
          col += (uint32_t)span - 1u;
          continue;
        }
      }
      uint8_t cov = comp2_corner_coverage(lx, ly, rw, rh, r);
      if (cov > 0u) {
        blend_rounded_pixel(line + gx, row_rgb, alpha, cov);
      }
    }
  }
}

void comp2_fill_rect_alpha(struct gui_surface *dst, const struct gui_rect *clip,
                           const struct gui_rect *rect, uint32_t color_rgb,
                           uint8_t alpha) {
  struct gui_rect area;
  if (alpha == 0u || !comp2_surface_clip(dst, clip, rect, &area)) return;
  uint32_t pitch_px = dst->pitch / 4u;
  for (uint32_t row = 0u; row < area.height; ++row) {
    uint32_t *line = dst->pixels + (size_t)(area.y + (int32_t)row) * pitch_px +
                     (size_t)area.x;
    comp2_blend_scanline(line, color_rgb, alpha, area.width);
  }
}

/* Pixel-centred coverage shared by window glass, body, fills and outlines. */
uint8_t comp2_corner_coverage(int32_t lx, int32_t ly, int32_t w, int32_t h,
                              int32_t r) {
  if (r <= 0) return 255u;
  int32_t dx = 0;
  int32_t dy = 0;
  int in_x = 0;
  int in_y = 0;

  if (lx < r) {
    dx = r - lx - 1;
    in_x = 1;
  } else if (lx >= w - r) {
    dx = lx - (w - r);
    in_x = 1;
  }
  if (ly < r) {
    dy = r - ly - 1;
    in_y = 1;
  } else if (ly >= h - r) {
    dy = ly - (h - r);
    in_y = 1;
  }
  if (!in_x || !in_y) return 255u;

  /* Fast early accept/reject in integer pixel radius before the distance calculation */
  int32_t d2_min = (dx > 0 ? dx - 1 : 0) * (dx > 0 ? dx - 1 : 0) +
                   (dy > 0 ? dy - 1 : 0) * (dy > 0 ? dy - 1 : 0);
  if (d2_min >= (r + 1) * (r + 1)) return 0u;
  int32_t d2_max = (dx + 1) * (dx + 1) + (dy + 1) * (dy + 1);
  if (d2_max <= (r - 1) * (r - 1)) return 255u;

  /* Q4 signed-distance fringe coverage (replaces 16-tap loop while keeping smooth AA). */
  uint32_t cx = (uint32_t)dx * 16u + 8u;
  uint32_t cy = (uint32_t)dy * 16u + 8u;
  uint32_t dist_q4 = isqrt_u32(cx * cx + cy * cy);
  int32_t sd = (int32_t)dist_q4 - (r * 16);
  if (sd <= -8) return 255u;
  if (sd >= 8) return 0u;
  return (uint8_t)(((8 - sd) * 255 + 8) / 16);
}

void comp2_fill_rounded_rect(struct gui_surface *dst, const struct gui_rect *clip,
                             const struct gui_rect *rect, uint32_t radius,
                             uint32_t color_rgb, uint8_t alpha) {
  struct gui_rect area;
  if (alpha == 0u || !comp2_surface_clip(dst, clip, rect, &area)) return;

  uint32_t max_r = (rect->width < rect->height ? rect->width : rect->height) / 2u;
  if (radius > max_r) radius = max_r;
  if (radius == 0u) {
    comp2_fill_rect_alpha(dst, clip, rect, color_rgb, alpha);
    return;
  }

  int32_t r = (int32_t)radius;
  int32_t rw = (int32_t)rect->width;
  int32_t rh = (int32_t)rect->height;
  uint32_t pitch_px = dst->pitch / 4u;

  for (uint32_t row = 0u; row < area.height; ++row) {
    int32_t gy = area.y + (int32_t)row;
    int32_t ly = gy - rect->y;
    uint32_t *line = dst->pixels + (size_t)gy * pitch_px;
    if (ly >= r && ly < rh - r) {
      comp2_blend_scanline(line + area.x, color_rgb, alpha, area.width);
      continue;
    }
    for (uint32_t col = 0u; col < area.width; ++col) {
      int32_t gx = area.x + (int32_t)col;
      int32_t lx = gx - rect->x;
      if (lx >= r && lx < rw - r) {
        size_t span = (size_t)(area.x + (int32_t)area.width - gx);
        int32_t mid_end = (rect->x + rw - r) - gx;
        if (mid_end > 0 && (size_t)mid_end < span) span = (size_t)mid_end;
        if (span > 0u) {
          comp2_blend_scanline(line + gx, color_rgb, alpha, span);
          col += (uint32_t)span - 1u;
          continue;
        }
      }
      uint8_t cov = comp2_corner_coverage(lx, ly, rw, rh, r);
      if (cov > 0u) {
        blend_rounded_pixel(line + gx, color_rgb, alpha, cov);
      }
    }
  }
}

void comp2_stroke_rounded_rect(struct gui_surface *dst,
                               const struct gui_rect *clip,
                               const struct gui_rect *rect, uint32_t radius,
                               uint32_t border_w, uint32_t color_rgb,
                               uint8_t alpha) {
  struct gui_rect area;
  if (alpha == 0u || border_w == 0u ||
      !comp2_surface_clip(dst, clip, rect, &area))
    return;

  uint32_t max_r = (rect->width < rect->height ? rect->width : rect->height) / 2u;
  if (radius > max_r) radius = max_r;
  int32_t rw = (int32_t)rect->width;
  int32_t rh = (int32_t)rect->height;
  int32_t bw = (int32_t)border_w;
  int32_t r_out = (int32_t)radius;
  int32_t r_in = r_out > bw ? (r_out - bw) : 0;
  uint32_t pitch_px = dst->pitch / 4u;
  int32_t area_x1 = area.x + (int32_t)area.width;

  for (uint32_t row = 0u; row < area.height; ++row) {
    int32_t gy = area.y + (int32_t)row;
    int32_t ly = gy - rect->y;
    uint32_t *line = dst->pixels + (size_t)gy * pitch_px;
    if (ly >= r_out && ly < rh - r_out) {
      int32_t lx0 = rect->x > area.x ? rect->x : area.x;
      int32_t lx1 = (rect->x + bw) < area_x1 ? (rect->x + bw) : area_x1;
      if (lx0 < lx1) {
        comp2_blend_scanline(line + lx0, color_rgb, alpha, (size_t)(lx1 - lx0));
      }
      int32_t rx0 = (rect->x + rw - bw) > area.x ? (rect->x + rw - bw) : area.x;
      int32_t rx1 = (rect->x + rw) < area_x1 ? (rect->x + rw) : area_x1;
      if (rx0 < lx1) rx0 = lx1;
      if (rx0 < rx1) {
        comp2_blend_scanline(line + rx0, color_rgb, alpha, (size_t)(rx1 - rx0));
      }
      continue;
    }
    for (uint32_t col = 0u; col < area.width; ++col) {
      int32_t gx = area.x + (int32_t)col;
      int32_t lx = gx - rect->x;
      if ((ly < bw || ly >= rh - bw) && lx >= r_out && lx < rw - r_out) {
        int32_t mid_end = rect->x + rw - r_out;
        if (area_x1 < mid_end) mid_end = area_x1;
        if (mid_end > gx) {
          comp2_blend_scanline(line + gx, color_rgb, alpha, (size_t)(mid_end - gx));
          col = (uint32_t)(mid_end - 1 - area.x);
          continue;
        }
      }
      if (lx >= bw && lx < rw - bw && ly >= bw && ly < rh - bw) {
        /* Interior of border box — only corner curves can encroach */
        int near_corner = (lx < bw + r_in || lx >= rw - bw - r_in) &&
                          (ly < bw + r_in || ly >= rh - bw - r_in);
        if (!near_corner) {
          int32_t skip_x = (rw - bw - r_in) - lx;
          if (skip_x > 1 && col + (uint32_t)skip_x < area.width) {
            col += (uint32_t)skip_x - 1u;
          }
          continue;
        }
      }
      uint8_t out_cov = comp2_corner_coverage(lx, ly, rw, rh, r_out);
      if (out_cov == 0u) continue;
      uint8_t in_cov = 0u;
      if (lx >= bw && lx < rw - bw && ly >= bw && ly < rh - bw) {
        in_cov = comp2_corner_coverage(lx - bw, ly - bw, rw - 2 * bw, rh - 2 * bw,
                                r_in);
      }
      uint8_t ring_cov = out_cov > in_cov ? (uint8_t)(out_cov - in_cov) : 0u;
      if (ring_cov > 0u) {
        blend_rounded_pixel(line + gx, color_rgb, alpha, ring_cov);
      }
    }
  }
}

void comp2_draw_circle_aa(struct gui_surface *dst, const struct gui_rect *clip,
                          int32_t cx, int32_t cy, int32_t radius,
                          uint32_t color_rgb, uint8_t alpha) {
  if (radius <= 0 || alpha == 0u) return;
  struct gui_rect box = {cx - radius, cy - radius, (uint32_t)(radius * 2 + 1),
                         (uint32_t)(radius * 2 + 1)};
  comp2_fill_rounded_rect(dst, clip, &box, (uint32_t)radius, color_rgb, alpha);
}

void comp2_draw_line_aa(struct gui_surface *dst, const struct gui_rect *clip,
                        int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                        uint32_t color_rgb, uint8_t alpha) {
  if (!dst || !dst->pixels || alpha == 0u) return;
  int32_t minx = (x0 < x1 ? x0 : x1) - 2;
  int32_t miny = (y0 < y1 ? y0 : y1) - 2;
  int32_t maxx = (x0 > x1 ? x0 : x1) + 2;
  int32_t maxy = (y0 > y1 ? y0 : y1) + 2;
  struct gui_rect raw = {minx, miny, (uint32_t)(maxx - minx + 1),
                         (uint32_t)(maxy - miny + 1)};
  struct gui_rect area;
  if (!comp2_surface_clip(dst, clip, &raw, &area)) return;

  int64_t vx = (int64_t)x1 - (int64_t)x0;
  int64_t vy = (int64_t)y1 - (int64_t)y0;
  int64_t len2 = vx * vx + vy * vy;
  uint32_t pitch_px = dst->pitch / 4u;

  for (uint32_t row = 0u; row < area.height; ++row) {
    int32_t py = area.y + (int32_t)row;
    uint32_t *line = dst->pixels + (size_t)py * pitch_px;
    for (uint32_t col = 0u; col < area.width; ++col) {
      int32_t px = area.x + (int32_t)col;
      int64_t wx = (int64_t)px - (int64_t)x0;
      int64_t wy = (int64_t)py - (int64_t)y0;
      int64_t dist2_q16;
      if (len2 == 0) {
        dist2_q16 = (wx * wx + wy * wy) << 16;
      } else {
        int64_t dot = wx * vx + wy * vy;
        int64_t t_q8 = (dot * 256) / len2;
        if (t_q8 < 0) t_q8 = 0;
        if (t_q8 > 256) t_q8 = 256;
        int64_t cx_q8 = ((int64_t)x0 << 8) + ((vx * t_q8));
        int64_t cy_q8 = ((int64_t)y0 << 8) + ((vy * t_q8));
        int64_t dx = ((int64_t)px << 8) - cx_q8;
        int64_t dy = ((int64_t)py << 8) - cy_q8;
        dist2_q16 = dx * dx + dy * dy;
      }
      if (dist2_q16 >= (int64_t)384 * 384) continue;
      uint32_t d_q8 = isqrt_u32((uint32_t)dist2_q16);
      if (d_q8 < 384u) {
        uint8_t cov = d_q8 <= 128u
                          ? 255u
                          : (uint8_t)(((384u - d_q8) * 255u) / 256u);
        line[px] = comp2_blend_over_cov(line[px], color_rgb, alpha, cov);
      }
    }
  }
}

void comp2_draw_glass_rim(struct gui_surface *dst, const struct gui_rect *clip,
                          const struct gui_rect *rect, uint32_t radius,
                          uint32_t outer_rgb, uint8_t outer_alpha,
                          uint8_t top_sheen_alpha) {
  if (!dst || !dst->pixels || !rect || rect->width < 4u || rect->height < 4u)
    return;
  uint32_t max_r = (rect->width < rect->height ? rect->width : rect->height) / 2u;
  if (radius > max_r) radius = max_r;
  if (outer_alpha > 0u) {
    comp2_stroke_rounded_rect(dst, clip, rect, radius, 1u, outer_rgb,
                              outer_alpha);
  }
  if (top_sheen_alpha > 0u && rect->width > radius * 2u + 2u) {
    uint32_t span = rect->width - radius * 2u;
    struct gui_rect top1 = {rect->x + (int32_t)radius, rect->y + 1, span, 1u};
    comp2_fill_rect_alpha(dst, clip, &top1, 0x00FFFFFFu, top_sheen_alpha);
    if (rect->height >= 24u && top_sheen_alpha >= 30u) {
      struct gui_rect top2 = {rect->x + (int32_t)radius + 1, rect->y + 2,
                              span > 2u ? span - 2u : span, 1u};
      comp2_fill_rect_alpha(dst, clip, &top2, 0x00FFFFFFu,
                            (uint8_t)(top_sheen_alpha / 3u));
    }
  }
}

void comp2_window_glass_backdrop_params(const struct gui_window *win,
                                        uint32_t *out_tint, uint8_t *out_alpha) {
  const struct gui_theme_v2 *t2 = comp2_theme();
  uint32_t tint = t2->glass_tint;
  uint8_t alpha = t2->dark_mode ? 204u : 196u;
  if (win && win->glass_style == CAPY_GLASS_DARK) {
    if (win->app_plaque_id == CAPY_PLAQUE_CALCULATOR ||
        win->app_plaque_id == CAPY_PLAQUE_CAPYAI) {
      tint = win->bg_color ? (win->bg_color & 0x00FFFFFFu) : 0x000E262Bu;
      alpha = 204u;
    } else {
      tint = win->bg_color ? (win->bg_color & 0x00FFFFFFu) : 0x000B1B26u;
      alpha = 212u;
    }
  } else if (win && win->glass_style == CAPY_GLASS_LIGHT && !t2->dark_mode) {
    tint = win->bg_color ? (win->bg_color & 0x00FFFFFFu) : 0x00EDF6F5u;
    alpha = 198u;
  } else if (win && win->bg_color != 0u) {
    tint = win->bg_color & 0x00FFFFFFu;
  }
  if (out_tint) *out_tint = tint;
  if (out_alpha) *out_alpha = alpha;
}

void comp2_blit_glass_window_body(struct gui_window *win,
                                  struct gui_surface *dst,
                                  const struct gui_rect *clip,
                                  uint32_t title_h) {
  const struct gui_theme_v2 *t2 = comp2_theme();
  if (!win || !win->surface.pixels || !dst || !dst->pixels) return;
  uint32_t w = win->frame.width;
  uint32_t h = win->frame.height;
  uint32_t total_h = title_h + h;
  uint32_t corner_r = win->corner_radius;
  if (corner_r != 0u && (w < corner_r * 2u || total_h < corner_r * 2u))
    corner_r = 0u;

  int use_glass =
      (win->focused || !win->decorated) &&
      (win->glass_style == CAPY_GLASS_LIGHT ||
       win->glass_style == CAPY_GLASS_DARK) &&
      !t2->reduce_transparency && !t2->max_performance &&
      g_metrics_v2.degradation_level < 2u;

  struct gui_rect body_rect = {win->frame.x, win->frame.y, w, h};
  struct gui_rect area;
  if (!comp2_surface_clip(dst, clip, &body_rect, &area)) return;

  if (use_glass) {
    struct gui_rect full_box = {win->frame.x, win->frame.y - (int32_t)title_h,
                                w, total_h};
    uint32_t b_tint = 0u;
    uint8_t b_alpha = 198u;
    comp2_window_glass_backdrop_params(win, &b_tint, &b_alpha);
    comp2_backdrop_blur_region(dst, &area, &full_box, 12u, b_tint, b_alpha,
                               0u, 0u, corner_r);
  }

  int is_dark = (win->glass_style == CAPY_GLASS_DARK);
  uint32_t bg_alpha = is_dark ? 156u : (t2->dark_mode ? 140u : 124u);
  (void)comp2_tiles_blit_glass_body(
      dst->pixels, dst->pitch / 4u, &area, win->surface.pixels,
      win->surface.width, win->frame.x, win->frame.y, w, total_h, title_h,
      corner_r, win->bg_color, t2->card_bg & 0x00FFFFFFu,
      t2->sidebar_bg & 0x00FFFFFFu, t2->panel_bg & 0x00FFFFFFu, bg_alpha,
      use_glass, is_dark);
}

void comp2_render_window_outline(struct gui_window *win,
                                 struct gui_surface *dst,
                                 const struct gui_rect *clip,
                                 uint32_t title_h) {
  const struct gui_theme_v2 *t2 = comp2_theme();
  if (!win || !dst || !dst->pixels) return;
  uint32_t total_w = win->frame.width;
  uint32_t total_h = title_h + win->frame.height;
  if (total_w == 0u || total_h == 0u) return;
  uint32_t corner_r = win->corner_radius;
  if (corner_r != 0u && (total_w < corner_r * 2u || total_h < corner_r * 2u))
    corner_r = 0u;
  if (corner_r == 0u && !win->decorated) return;

  struct gui_rect bounds = {win->frame.x, win->frame.y - (int32_t)title_h,
                            total_w, total_h};
  if (t2->reduce_transparency || t2->max_performance) {
    uint32_t bcol = win->focused ? t2->border_strong : t2->border_subtle;
    if (win->border_color != 0u && !win->decorated) bcol = win->border_color;
    comp2_stroke_rounded_rect(dst, clip, &bounds, corner_r, 1u, bcol,
                              win->focused ? 235u : 185u);
    return;
  }

  uint32_t rim_rgb;
  uint8_t rim_alpha;
  uint8_t sheen_alpha;
  if (win->glass_style == CAPY_GLASS_DARK) {
    rim_rgb = win->focused ? 0x009CF2F5u : 0x0048687Cu;
    rim_alpha = win->focused ? 205u : 135u;
    sheen_alpha = (win->app_plaque_id == CAPY_PLAQUE_TERMINAL && !t2->dark_mode)
                      ? (win->focused ? 150u : 80u)
                      : (win->focused ? 76u : 32u);
  } else if (t2->dark_mode) {
    rim_rgb = win->focused ? 0x007CE4E0u : 0x0046617Eu;
    rim_alpha = win->focused ? 180u : 130u;
    sheen_alpha = win->focused ? 64u : 28u;
  } else {
    rim_rgb = win->focused ? 0x00F2FCFCu : 0x00DCEBE9u;
    rim_alpha = win->focused ? 220u : 155u;
    sheen_alpha = win->focused ? 148u : 72u;
  }
  if (win->border_color != 0u && !win->decorated) rim_rgb = win->border_color;
  comp2_draw_glass_rim(dst, clip, &bounds, corner_r, rim_rgb, rim_alpha,
                       sheen_alpha);
}

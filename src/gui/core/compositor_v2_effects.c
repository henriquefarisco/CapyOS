#include "gui/core/internal/compositor_v2_internal.h"
#ifndef UNIT_TEST
#include "memory/kmem.h"
#include "memory/pmm.h"
#else
#include <stdlib.h>
#include <string.h>
#endif

#define BLUR_CACHE_SLOTS 6u
#define BLUR_SCRATCH_MAX_SPAN 2048u

struct blur_cache_entry {
  uint32_t *pixels;
  size_t cap_pixels;
  int32_t x;
  int32_t y;
  uint32_t w;
  uint32_t h;
  uint32_t bw;
  uint32_t bh;
  uint8_t ds_shift;
  uint32_t radius;
  uint32_t tint_rgb;
  uint8_t tint_alpha;
  uint64_t scene_gen;
  uint64_t last_use;
  int valid;
};

static struct blur_cache_entry g_blur_cache[BLUR_CACHE_SLOTS];
static struct gui_rect g_blur_narrow;
static int g_blur_narrow_on;
static uint64_t g_blur_lru_tick = 1u;
static uint32_t g_blur_row_a[BLUR_SCRATCH_MAX_SPAN];
static uint32_t g_blur_row_b[BLUR_SCRATCH_MAX_SPAN];

static uint32_t *alloc_blur_pixels(size_t pixels, size_t *out_cap) {
  size_t bytes = pixels * sizeof(uint32_t);
  if (bytes == 0u || bytes > (size_t)4u * 1024u * 1024u) return NULL;
#ifdef UNIT_TEST
  uint32_t *p = (uint32_t *)calloc(pixels, sizeof(uint32_t));
  if (p && out_cap) *out_cap = pixels;
  return p;
#else
  size_t pages = (bytes + PMM_PAGE_SIZE - 1u) / PMM_PAGE_SIZE;
  if (!pmm_tier_has_headroom(PMM_TIER_DESKTOP_INTERACTIVE, pages)) return NULL;
  uint64_t phys = pmm_alloc_pages(pages);
  if (!phys) return NULL;
  if (out_cap) *out_cap = (pages * PMM_PAGE_SIZE) / sizeof(uint32_t);
  return (uint32_t *)(uintptr_t)phys;
#endif
}

static void free_blur_pixels(uint32_t *p, size_t cap_pixels) {
  if (!p) return;
#ifdef UNIT_TEST
  (void)cap_pixels;
  free(p);
#else
  size_t pages =
      (cap_pixels * sizeof(uint32_t) + PMM_PAGE_SIZE - 1u) / PMM_PAGE_SIZE;
  if (pages > 0u) pmm_free_pages((uint64_t)(uintptr_t)p, pages);
#endif
}

void comp2_blur_cache_invalidate_all(void) {
  uint64_t cur_gen = comp2_scene_generation_get();
  int sup = comp2_windows_suppressed();
  for (uint32_t i = 0u; i < BLUR_CACHE_SLOTS; ++i) {
    if (g_blur_cache[i].valid && g_blur_cache[i].scene_gen == cur_gen &&
        ((sup && g_blur_cache[i].ds_shift == 3u) ||
         (g_blur_cache[i].y == 0 && g_blur_cache[i].h <= 40u) ||
         (g_blur_cache[i].y >= (int32_t)comp_height - 96 &&
          g_blur_cache[i].h <= 80u))) {
      continue;
    }
    g_blur_cache[i].valid = 0;
  }
}

void comp2_blur_cache_release_all(void) {
  for (uint32_t i = 0u; i < BLUR_CACHE_SLOTS; ++i) {
    if (g_blur_cache[i].pixels) {
      free_blur_pixels(g_blur_cache[i].pixels, g_blur_cache[i].cap_pixels);
      g_blur_cache[i].pixels = NULL;
      g_blur_cache[i].cap_pixels = 0u;
    }
    g_blur_cache[i].valid = 0;
  }
}

void comp2_blur_cache_invalidate_rect(const struct gui_rect *rect) {
  if (!rect) {
    comp2_blur_cache_invalidate_all();
    return;
  }
  int64_t rx1 = (int64_t)rect->x + (int64_t)rect->width;
  int64_t ry1 = (int64_t)rect->y + (int64_t)rect->height;
  for (uint32_t i = 0u; i < BLUR_CACHE_SLOTS; ++i) {
    struct blur_cache_entry *e = &g_blur_cache[i];
    if (!e->valid) continue;
    int64_t ex1 = (int64_t)e->x + (int64_t)e->w;
    int64_t ey1 = (int64_t)e->y + (int64_t)e->h;
    if (rect->x < ex1 && rx1 > e->x && rect->y < ey1 && ry1 > e->y) {
      e->valid = 0;
    }
  }
}

static uint32_t corner_sdf_dist_sq(int32_t lx, int32_t ly, int32_t w, int32_t h,
                                   int32_t r) {
  int32_t cx = 0;
  int32_t cy = 0;
  if (lx < r) cx = r - lx - 1;
  else if (lx >= w - r) cx = lx - (w - r);
  if (ly < r) cy = r - ly - 1;
  else if (ly >= h - r) cy = ly - (h - r);
  if (cx <= 0 && cy <= 0) return 0u;
  if (cx > 0 && cy > 0) {
    return (uint32_t)(cx * cx + cy * cy);
  }
  int32_t d = cx > cy ? cx : cy;
  return (uint32_t)(d * d);
}

void comp2_draw_shadow(struct gui_surface *dst, const struct gui_rect *clip,
                       const struct gui_rect *rect, uint32_t corner_radius,
                       int32_t dy, uint32_t blur_radius, uint32_t color_rgb,
                       uint8_t max_alpha) {
  if (!dst || !dst->pixels || !rect || rect->width == 0u || rect->height == 0u)
    return;
  if (max_alpha == 0u || blur_radius == 0u) return;
  if (g_theme_v2.max_performance || g_metrics_v2.degradation_level >= 3u) return;

  int32_t br = (int32_t)blur_radius;
  struct gui_rect shifted = {
      rect->x - br,
      rect->y + dy - br,
      rect->width + blur_radius * 2u,
      rect->height + blur_radius * 2u,
  };
  struct gui_rect area;
  if (!comp2_surface_clip(dst, clip, &shifted, &area)) return;

  int32_t rx0 = rect->x;
  int32_t ry0 = rect->y + dy;
  int32_t rw = (int32_t)rect->width;
  int32_t rh = (int32_t)rect->height;
  int32_t cr = (int32_t)corner_radius;
  if (cr * 2 > rw) cr = rw / 2;
  if (cr * 2 > rh) cr = rh / 2;

  int32_t w_in_x0 = rx0 + cr;
  int32_t w_in_x1 = rx0 + rw - cr;
  int32_t w_in_y0 = ry0 + cr;
  int32_t w_in_y1 = ry0 + rh - cr;
  int32_t lut_max = br <= 64 ? br : 64;
  static int32_t g_sh_lut_br = -1;
  static uint8_t g_sh_lut_ma = 0u;
  static uint8_t g_sh_lut[65];
  if (g_sh_lut_br != br || g_sh_lut_ma != max_alpha) {
    for (int32_t d = 0; d < lut_max; ++d) {
      uint32_t norm = ((uint32_t)(br - d) * 255u + (uint32_t)br - 1u) / (uint32_t)br;
      if (norm > 255u) norm = 255u;
      uint32_t falloff = (norm * norm) / 255u;
      g_sh_lut[d] = (uint8_t)(((uint32_t)max_alpha * falloff + 127u) / 255u);
    }
    g_sh_lut_br = br;
    g_sh_lut_ma = max_alpha;
  }
  const uint8_t *alpha_lut = g_sh_lut;
  uint32_t s_rb = color_rgb & 0x00FF00FFu;
  uint32_t s_g = (color_rgb >> 8) & 0x00FFu;
  uint32_t pitch_px = dst->pitch / 4u;
  int32_t area_x1 = area.x + (int32_t)area.width;

  for (uint32_t row = 0u; row < area.height; ++row) {
    if ((row & 31u) == 0u) comp_service_pump();
    int32_t gy = area.y + (int32_t)row;
    uint32_t *line = dst->pixels + (size_t)gy * pitch_px;
    int32_t ey = 0;
    if (gy < w_in_y0) ey = w_in_y0 - gy;
    else if (gy >= w_in_y1) ey = gy - (w_in_y1 - 1);
    int outside_y = (gy < rect->y || gy >= rect->y + rh);
    int straight_rect_y = (gy >= rect->y + cr && gy < rect->y + rh - cr);

    for (uint32_t col = 0u; col < area.width; ++col) {
      int32_t gx = area.x + (int32_t)col;
      if (!outside_y && ey == 0) {
        if (gx < rect->x) {
          int32_t d = rect->x - gx;
          if (d >= br) {
            int32_t jump = rect->x - br;
            if (jump > gx) col = (uint32_t)(jump - 1 - area.x);
            continue;
          }
          uint8_t a = (d < lut_max) ? alpha_lut[d] : 0u;
          if (a > 0u) {
            uint32_t px_d = line[gx];
            uint32_t inv = 256u - (uint32_t)a;
            uint32_t rb =
                (((px_d & 0x00FF00FFu) * inv + s_rb * (uint32_t)a) >> 8) &
                0x00FF00FFu;
            uint32_t g =
                ((((px_d >> 8) & 0x00FFu) * inv + s_g * (uint32_t)a) >> 8) &
                0x00FFu;
            line[gx] = rb | (g << 8);
          }
          continue;
        }
        if (straight_rect_y && gx < rect->x + rw) {
          int32_t skip = (rect->x + rw < area_x1 ? rect->x + rw : area_x1) - 1;
          col = (uint32_t)(skip - area.x);
          continue;
        }
        if (gx >= rect->x + rw) {
          int32_t d = gx - (rect->x + rw - 1);
          if (d >= br) break;
          uint8_t a = (d < lut_max) ? alpha_lut[d] : 0u;
          if (a > 0u) {
            uint32_t px_d = line[gx];
            uint32_t inv = 256u - (uint32_t)a;
            uint32_t rb =
                (((px_d & 0x00FF00FFu) * inv + s_rb * (uint32_t)a) >> 8) &
                0x00FF00FFu;
            uint32_t g =
                ((((px_d >> 8) & 0x00FFu) * inv + s_g * (uint32_t)a) >> 8) &
                0x00FFu;
            line[gx] = rb | (g << 8);
          }
          continue;
        }
      }
      if (!outside_y && gx >= rect->x && gx < rect->x + rw) {
        if (gx >= w_in_x0 && gx < w_in_x1) {
          int32_t skip = w_in_x1 - 1;
          col = (uint32_t)(skip - area.x);
          continue;
        }
        if (corner_sdf_dist_sq(gx - rect->x, gy - rect->y, rw, rh, cr) <=
            (uint32_t)(cr * cr)) {
          continue;
        }
      }
      if (outside_y && gx >= w_in_x0 && gx < w_in_x1) {
        int32_t span_end = area_x1 < w_in_x1 ? area_x1 : w_in_x1;
        int32_t d = ey > cr ? (ey - cr) : 0;
        if (d < br && span_end > gx) {
          uint8_t a;
          if (d < lut_max) {
            a = alpha_lut[d];
          } else {
            uint32_t norm = ((uint32_t)(br - d) * 255u + (uint32_t)br - 1u) / (uint32_t)br;
            if (norm > 255u) norm = 255u;
            a = (uint8_t)(((uint32_t)max_alpha * ((norm * norm) / 255u) + 127u) / 255u);
          }
          if (a > 0u) {
            comp2_blend_scanline(line + gx, color_rgb, a, (size_t)(span_end - gx));
          }
        }
        col = (uint32_t)(span_end - 1 - area.x);
        continue;
      }

      int32_t ex = 0;
      if (gx < w_in_x0) ex = w_in_x0 - gx;
      else if (gx >= w_in_x1) ex = gx - (w_in_x1 - 1);

      int32_t d;
      if (ex > 0 && ey > 0) {
        uint32_t d2 = (uint32_t)(ex * ex + ey * ey);
        uint32_t max_d = (uint32_t)(cr + br);
        if (d2 >= max_d * max_d) continue;
        uint32_t mn = (uint32_t)(ex < ey ? ex : ey);
        uint32_t mx = (uint32_t)(ex > ey ? ex : ey);
        uint32_t dist_px = mx + ((mn * 106u) >> 8);
        d = (int32_t)dist_px - cr;
      } else if (ex > 0) {
        d = ex - cr;
      } else if (ey > 0) {
        d = ey - cr;
      } else {
        d = 0;
      }
      if (d < 0) d = 0;
      if (d >= br) continue;

      uint8_t a;
      if (d < lut_max) {
        a = alpha_lut[d];
      } else {
        uint32_t norm = ((uint32_t)(br - d) * 255u + (uint32_t)br - 1u) / (uint32_t)br;
        if (norm > 255u) norm = 255u;
        a = (uint8_t)(((uint32_t)max_alpha * ((norm * norm) / 255u) + 127u) / 255u);
      }
      if (a > 0u) {
        uint32_t px_d = line[gx];
        uint32_t inv = 256u - (uint32_t)a;
        uint32_t rb =
            (((px_d & 0x00FF00FFu) * inv + s_rb * (uint32_t)a) >> 8) & 0x00FF00FFu;
        uint32_t g =
            ((((px_d >> 8) & 0x00FFu) * inv + s_g * (uint32_t)a) >> 8) & 0x00FFu;
        line[gx] = rb | (g << 8);
      }
    }
  }
}

static void box_blur_h_line(const uint32_t *src, uint32_t *dst, uint32_t len,
                            uint32_t r) {
  if (len == 0u || r == 0u) return;
  uint32_t win = 2u * r + 1u;
  uint32_t mul_q20 = (1048576u + win - 1u) / win;
  uint32_t sr = 0u, sg = 0u, sb = 0u;
  for (int32_t k = -(int32_t)r; k <= (int32_t)r; ++k) {
    uint32_t idx = (k < 0) ? 0u : ((uint32_t)k >= len ? len - 1u : (uint32_t)k);
    uint32_t px = src[idx];
    sr += (px >> 16) & 0xFFu;
    sg += (px >> 8) & 0xFFu;
    sb += px & 0xFFu;
  }
  for (uint32_t x = 0u; x < len; ++x) {
    uint32_t r8 = (sr * mul_q20) >> 20;
    uint32_t g8 = (sg * mul_q20) >> 20;
    uint32_t b8 = (sb * mul_q20) >> 20;
    dst[x] = ((r8 > 255u ? 255u : r8) << 16) |
             ((g8 > 255u ? 255u : g8) << 8) |
             (b8 > 255u ? 255u : b8);
    int32_t rem_idx = (int32_t)x - (int32_t)r;
    int32_t add_idx = (int32_t)x + (int32_t)r + 1;
    uint32_t p_rem = src[rem_idx < 0 ? 0u : (uint32_t)rem_idx];
    uint32_t p_add = src[(uint32_t)add_idx >= len ? len - 1u : (uint32_t)add_idx];
    sr = sr - ((p_rem >> 16) & 0xFFu) + ((p_add >> 16) & 0xFFu);
    sg = sg - ((p_rem >> 8) & 0xFFu) + ((p_add >> 8) & 0xFFu);
    sb = sb - (p_rem & 0xFFu) + (p_add & 0xFFu);
  }
}

static void box_blur_v_col(uint32_t *buf, uint32_t w, uint32_t h, uint32_t x,
                           uint32_t r) {
  if (h == 0u || r == 0u || h > BLUR_SCRATCH_MAX_SPAN) return;
  uint32_t win = 2u * r + 1u;
  uint32_t mul_q20 = (1048576u + win - 1u) / win;
  for (uint32_t y = 0u; y < h; ++y) g_blur_row_a[y] = buf[y * w + x];

  uint32_t sr = 0u, sg = 0u, sb = 0u;
  for (int32_t k = -(int32_t)r; k <= (int32_t)r; ++k) {
    uint32_t idx = (k < 0) ? 0u : ((uint32_t)k >= h ? h - 1u : (uint32_t)k);
    uint32_t px = g_blur_row_a[idx];
    sr += (px >> 16) & 0xFFu;
    sg += (px >> 8) & 0xFFu;
    sb += px & 0xFFu;
  }
  for (uint32_t y = 0u; y < h; ++y) {
    uint32_t r8 = (sr * mul_q20) >> 20;
    uint32_t g8 = (sg * mul_q20) >> 20;
    uint32_t b8 = (sb * mul_q20) >> 20;
    buf[y * w + x] = ((r8 > 255u ? 255u : r8) << 16) |
                     ((g8 > 255u ? 255u : g8) << 8) |
                     (b8 > 255u ? 255u : b8);
    int32_t rem_idx = (int32_t)y - (int32_t)r;
    int32_t add_idx = (int32_t)y + (int32_t)r + 1;
    uint32_t p_rem = g_blur_row_a[rem_idx < 0 ? 0u : (uint32_t)rem_idx];
    uint32_t p_add = g_blur_row_a[(uint32_t)add_idx >= h ? h - 1u : (uint32_t)add_idx];
    sr = sr - ((p_rem >> 16) & 0xFFu) + ((p_add >> 16) & 0xFFu);
    sg = sg - ((p_rem >> 8) & 0xFFu) + ((p_add >> 8) & 0xFFu);
    sb = sb - (p_rem & 0xFFu) + (p_add & 0xFFu);
  }
}

static struct blur_cache_entry *find_or_alloc_blur_slot(
    const struct gui_rect *bounds, uint32_t bw, uint32_t bh, uint8_t ds_shift,
    uint32_t radius, uint32_t tint_rgb, uint8_t tint_alpha,
    uint64_t scene_gen, int *out_hit) {
  *out_hit = 0;
  struct blur_cache_entry *victim = &g_blur_cache[0];
  uint64_t best_lru = UINT64_MAX;
  for (uint32_t i = 0u; i < BLUR_CACHE_SLOTS; ++i) {
    struct blur_cache_entry *e = &g_blur_cache[i];
    if (e->valid && e->pixels && e->x == bounds->x && e->y == bounds->y &&
        e->w == bounds->width && e->h == bounds->height &&
        e->ds_shift == ds_shift && e->radius == radius &&
        e->tint_rgb == tint_rgb && e->tint_alpha == tint_alpha &&
        e->scene_gen == scene_gen) {
      e->last_use = g_blur_lru_tick++;
      *out_hit = 1;
      return e;
    }
    if (!e->valid) {
      victim = e;
      best_lru = 0u;
    } else if (e->last_use < best_lru) {
      best_lru = e->last_use;
      victim = e;
    }
  }
  size_t need = (size_t)bw * (size_t)bh;
  if (victim->pixels && victim->cap_pixels < need) {
    free_blur_pixels(victim->pixels, victim->cap_pixels);
    victim->pixels = NULL;
    victim->cap_pixels = 0u;
  }
  if (!victim->pixels) {
    victim->pixels = alloc_blur_pixels(need, &victim->cap_pixels);
    if (!victim->pixels) {
      victim->valid = 0;
      return NULL;
    }
  }
  victim->valid = 0;
  return victim;
}

static void downsample_region_box(const struct gui_surface *src,
                                  const struct gui_rect *bounds,
                                  uint32_t *dst_px, uint32_t bw, uint32_t bh,
                                  uint8_t ds_shift) {
  uint32_t pitch_px = src->pitch / 4u;
  uint32_t step = 1u << ds_shift;
  if (ds_shift == 3u) {
    for (uint32_t by = 0u; by < bh; ++by) {
      uint32_t y0 = by * 8u;
      uint32_t y4 = y0 + 4u;
      if (y0 >= bounds->height) y0 = bounds->height - 1u;
      if (y4 >= bounds->height) y4 = bounds->height - 1u;
      const uint32_t *r0 =
          src->pixels + (size_t)(bounds->y + (int32_t)y0) * pitch_px +
          (size_t)bounds->x;
      const uint32_t *r4 =
          src->pixels + (size_t)(bounds->y + (int32_t)y4) * pitch_px +
          (size_t)bounds->x;
      uint32_t *d = dst_px + (size_t)by * bw;
      for (uint32_t bx = 0u; bx < bw; ++bx) {
        uint32_t x0 = bx * 8u;
        uint32_t x4 = x0 + 4u;
        if (x0 >= bounds->width) x0 = bounds->width - 1u;
        if (x4 >= bounds->width) x4 = bounds->width - 1u;
        uint32_t c0 = r0[x0], c1 = r0[x4], c2 = r4[x0], c3 = r4[x4];
        uint32_t rb =
            (((c0 & 0x00FF00FFu) + (c1 & 0x00FF00FFu) +
              (c2 & 0x00FF00FFu) + (c3 & 0x00FF00FFu)) >>
             2) &
            0x00FF00FFu;
        uint32_t g =
            ((((c0 >> 8) & 0xFFu) + ((c1 >> 8) & 0xFFu) +
              ((c2 >> 8) & 0xFFu) + ((c3 >> 8) & 0xFFu)) >>
             2) &
            0xFFu;
        d[bx] = rb | (g << 8);
      }
    }
    return;
  }
  if (ds_shift == 2u) {
    for (uint32_t by = 0u; by < bh; ++by) {
      uint32_t y0 = by * 4u;
      uint32_t y2 = y0 + 2u;
      if (y0 >= bounds->height) y0 = bounds->height - 1u;
      if (y2 >= bounds->height) y2 = bounds->height - 1u;
      const uint32_t *r0 =
          src->pixels + (size_t)(bounds->y + (int32_t)y0) * pitch_px +
          (size_t)bounds->x;
      const uint32_t *r2 =
          src->pixels + (size_t)(bounds->y + (int32_t)y2) * pitch_px +
          (size_t)bounds->x;
      uint32_t *d = dst_px + (size_t)by * bw;
      for (uint32_t bx = 0u; bx < bw; ++bx) {
        uint32_t x0 = bx * 4u;
        uint32_t x2 = x0 + 2u;
        if (x0 >= bounds->width) x0 = bounds->width - 1u;
        if (x2 >= bounds->width) x2 = bounds->width - 1u;
        uint32_t c0 = r0[x0], c1 = r0[x2], c2 = r2[x0], c3 = r2[x2];
        uint32_t rb =
            (((c0 & 0x00FF00FFu) + (c1 & 0x00FF00FFu) +
              (c2 & 0x00FF00FFu) + (c3 & 0x00FF00FFu)) >>
             2) &
            0x00FF00FFu;
        uint32_t g =
            ((((c0 >> 8) & 0xFFu) + ((c1 >> 8) & 0xFFu) +
              ((c2 >> 8) & 0xFFu) + ((c3 >> 8) & 0xFFu)) >>
             2) &
            0xFFu;
        d[bx] = rb | (g << 8);
      }
    }
    return;
  }
  if (ds_shift == 1u) {
    for (uint32_t by = 0u; by < bh; ++by) {
      uint32_t y0 = by * 2u;
      uint32_t y1 = (y0 + 1u < bounds->height) ? (y0 + 1u) : (bounds->height - 1u);
      const uint32_t *r0 =
          src->pixels + (size_t)(bounds->y + (int32_t)y0) * pitch_px +
          (size_t)bounds->x;
      const uint32_t *r1 =
          src->pixels + (size_t)(bounds->y + (int32_t)y1) * pitch_px +
          (size_t)bounds->x;
      uint32_t *d = dst_px + (size_t)by * bw;
      for (uint32_t bx = 0u; bx < bw; ++bx) {
        uint32_t x0 = bx * 2u;
        uint32_t x1 = (x0 + 1u < bounds->width) ? (x0 + 1u) : (bounds->width - 1u);
        uint32_t c0 = r0[x0], c1 = r0[x1], c2 = r1[x0], c3 = r1[x1];
        uint32_t rb =
            (((c0 & 0x00FF00FFu) + (c1 & 0x00FF00FFu) +
              (c2 & 0x00FF00FFu) + (c3 & 0x00FF00FFu)) >>
             2) &
            0x00FF00FFu;
        uint32_t g =
            ((((c0 >> 8) & 0xFFu) + ((c1 >> 8) & 0xFFu) +
              ((c2 >> 8) & 0xFFu) + ((c3 >> 8) & 0xFFu)) >>
             2) &
            0xFFu;
        d[bx] = rb | (g << 8);
      }
    }
    return;
  }
  uint32_t shift_area = ds_shift * 2u;
  uint32_t half_area = 1u << (shift_area - 1u);
  for (uint32_t by = 0u; by < bh; ++by) {
    uint32_t base_y = by * step;
    for (uint32_t bx = 0u; bx < bw; ++bx) {
      uint32_t base_x = bx * step;
      uint32_t sr = 0u, sg = 0u, sb = 0u;
      for (uint32_t dy = 0u; dy < step; ++dy) {
        uint32_t sy = base_y + dy;
        if (sy >= bounds->height) sy = bounds->height - 1u;
        const uint32_t *srow =
            src->pixels + (size_t)(bounds->y + (int32_t)sy) * pitch_px +
            (size_t)bounds->x;
        for (uint32_t dx = 0u; dx < step; ++dx) {
          uint32_t sx = base_x + dx;
          if (sx >= bounds->width) sx = bounds->width - 1u;
          uint32_t px = srow[sx];
          sr += (px >> 16) & 0xFFu;
          sg += (px >> 8) & 0xFFu;
          sb += px & 0xFFu;
        }
      }
      uint32_t r8 = (sr + half_area) >> shift_area;
      uint32_t g8 = (sg + half_area) >> shift_area;
      uint32_t b8 = (sb + half_area) >> shift_area;
      dst_px[(size_t)by * bw + bx] =
          ((r8 > 255u ? 255u : r8) << 16) |
          ((g8 > 255u ? 255u : g8) << 8) |
          (b8 > 255u ? 255u : b8);
    }
  }
}

static inline void v_lerp_swar(uint32_t c0, uint32_t c1, uint32_t ify,
                               uint32_t fy, uint32_t *out_rb, uint32_t *out_g) {
  *out_rb =
      (((c0 & 0x00FF00FFu) * ify + (c1 & 0x00FF00FFu) * fy) >> 8) & 0x00FF00FFu;
  *out_g =
      ((((c0 >> 8) & 0xFFu) * ify + ((c1 >> 8) & 0xFFu) * fy) >> 8) & 0xFFu;
}

static inline uint32_t sample_bilinear_slot(const uint32_t *s0,
                                            const uint32_t *s1, uint32_t x0,
                                            uint32_t x1, uint32_t fx,
                                            uint32_t fy) {
  uint32_t ifx = 256u - fx;
  uint32_t ify = 256u - fy;
  uint32_t l_rb, l_g, r_rb, r_g;
  v_lerp_swar(s0[x0], s1[x0], ify, fy, &l_rb, &l_g);
  v_lerp_swar(s0[x1], s1[x1], ify, fy, &r_rb, &r_g);
  uint32_t rb = ((l_rb * ifx + r_rb * fx) >> 8) & 0x00FF00FFu;
  uint32_t g = ((l_g * ifx + r_g * fx) >> 8) & 0xFFu;
  return rb | (g << 8);
}

void comp2_backdrop_blur_region(struct gui_surface *dst,
                                const struct gui_rect *clip,
                                const struct gui_rect *rect, uint32_t radius,
                                uint32_t tint_rgb, uint8_t tint_alpha,
                                uint32_t border_rgb, uint8_t border_alpha,
                                uint32_t corner_radius) {
  struct gui_rect bounds;
  if (!comp2_surface_clip(dst, NULL, rect, &bounds)) return;
  if (g_blur_narrow_on) bounds = g_blur_narrow;
  if (g_theme_v2.reduce_transparency || g_theme_v2.max_performance ||
      g_metrics_v2.degradation_level >= 2u || radius == 0u ||
      bounds.width > BLUR_SCRATCH_MAX_SPAN ||
      bounds.height > BLUR_SCRATCH_MAX_SPAN) {
    comp2_fill_rounded_rect(dst, clip, rect, corner_radius, tint_rgb, 255u);
    if (border_alpha > 0u) {
      comp2_stroke_rounded_rect(dst, clip, rect, corner_radius, 1u, border_rgb,
                                border_alpha);
    }
    return;
  }
  uint64_t px_area = (uint64_t)bounds.width * (uint64_t)bounds.height;
  uint8_t ds_shift = 0u;
  if (px_area >= 180000u || (px_area >= 24000u && radius >= 10u)) ds_shift = 3u;
  else if (px_area >= 16000u) ds_shift = 2u;
  else if (px_area >= 4000u) ds_shift = 1u;
  uint32_t bw = (bounds.width + (1u << ds_shift) - 1u) >> ds_shift;
  uint32_t bh = (bounds.height + (1u << ds_shift) - 1u) >> ds_shift;
  if (bw == 0u) bw = 1u;
  if (bh == 0u) bh = 1u;
  uint64_t gen = comp2_scene_generation_get();
  int hit = 0;
  struct blur_cache_entry *slot = find_or_alloc_blur_slot(
      &bounds, bw, bh, ds_shift, radius, tint_rgb, tint_alpha, gen, &hit);
  if (!slot) {
    comp2_fill_rounded_rect(dst, clip, rect, corner_radius, tint_rgb,
                            tint_alpha);
    if (border_alpha > 0u) {
      comp2_stroke_rounded_rect(dst, clip, rect, corner_radius, 1u, border_rgb,
                                border_alpha);
    }
    return;
  }

  if (hit) {
    g_metrics_v2.blur_cache_hits++;
  } else if (clip && !g_blur_narrow_on &&
             comp2_surface_clip(dst, clip, rect, &g_blur_narrow) &&
             (uint64_t)g_blur_narrow.width * g_blur_narrow.height < px_area) {
    g_blur_narrow_on = 1; /* partial miss: sample clip area only */
    comp2_backdrop_blur_region(dst, clip, rect, radius, tint_rgb, tint_alpha,
                               border_rgb, border_alpha, corner_radius);
    g_blur_narrow_on = 0;
    return;
  } else {
    g_metrics_v2.blur_cache_misses++;
    uint32_t sr = (radius + (1u << ds_shift) - 1u) >> ds_shift;
    if (sr < 1u) sr = 1u;
    if (ds_shift == 3u && sr < 2u) sr = 2u;
    uint32_t r1 = (ds_shift >= 2u) ? sr : ((sr >= 2u) ? (sr + 1u) / 2u : sr);
    uint32_t r2 =
        (ds_shift <= 1u && sr >= 2u) ? ((sr - r1 > 0u) ? (sr - r1) : 1u) : 0u;
    if (ds_shift == 0u) {
      uint32_t pitch_px = dst->pitch / 4u;
      for (uint32_t y = 0u; y < bounds.height; ++y) {
        const uint32_t *src_line =
            dst->pixels + (size_t)(bounds.y + (int32_t)y) * pitch_px +
            (size_t)bounds.x;
        uint32_t *dst_line = slot->pixels + (size_t)y * bounds.width;
        box_blur_h_line(src_line, g_blur_row_a, bounds.width, r1);
        if (r2 > 0u) {
          box_blur_h_line(g_blur_row_a, g_blur_row_b, bounds.width, r2);
          for (uint32_t x = 0u; x < bounds.width; ++x) dst_line[x] = g_blur_row_b[x];
        } else {
          for (uint32_t x = 0u; x < bounds.width; ++x) dst_line[x] = g_blur_row_a[x];
        }
      }
    } else {
      downsample_region_box(dst, &bounds, slot->pixels, bw, bh, ds_shift);
      for (uint32_t y = 0u; y < bh; ++y) {
        uint32_t *line = slot->pixels + (size_t)y * bw;
        box_blur_h_line(line, g_blur_row_a, bw, r1);
        if (r2 > 0u) {
          box_blur_h_line(g_blur_row_a, g_blur_row_b, bw, r2);
          for (uint32_t x = 0u; x < bw; ++x) line[x] = g_blur_row_b[x];
        } else {
          for (uint32_t x = 0u; x < bw; ++x) line[x] = g_blur_row_a[x];
        }
      }
    }
    for (uint32_t x = 0u; x < bw; ++x) {
      box_blur_v_col(slot->pixels, bw, bh, x, r1);
      if (r2 > 0u) {
        box_blur_v_col(slot->pixels, bw, bh, x, r2);
      }
    }
    /* Apply ~1.20x integer vibrancy boost fused with SWAR tint blend in one pass. */
    uint32_t t_a = tint_alpha;
    uint32_t t_inv = 256u - t_a;
    uint32_t t_rb_a = (tint_rgb & 0x00FF00FFu) * t_a;
    uint32_t t_g_a = ((tint_rgb >> 8) & 0xFFu) * t_a;
    if (ds_shift >= 2u) {
      for (uint32_t i = 0u; i < bw * bh; ++i) {
        uint32_t p = slot->pixels[i];
        uint32_t out_rb = (((p & 0x00FF00FFu) * t_inv + t_rb_a) >> 8) & 0x00FF00FFu;
        uint32_t out_g = ((((p >> 8) & 0xFFu) * t_inv + t_g_a) >> 8) & 0xFFu;
        slot->pixels[i] = out_rb | (out_g << 8);
      }
    } else {
      for (uint32_t y = 0u; y < bh; ++y) {
        if ((y & 31u) == 0u) comp_service_pump();
        uint32_t *row_px = slot->pixels + (size_t)y * bw;
        for (uint32_t x = 0u; x < bw; ++x) {
          uint32_t p = row_px[x];
          int32_t pr = (int32_t)((p >> 16) & 0xFFu);
          int32_t pg = (int32_t)((p >> 8) & 0xFFu);
          int32_t pb = (int32_t)(p & 0xFFu);
          int32_t luma = (pr * 77 + pg * 150 + pb * 29) >> 8;
          int32_t nr = luma + (((pr - luma) * 154) >> 7);
          int32_t ng = luma + (((pg - luma) * 154) >> 7);
          int32_t nb = luma + (((pb - luma) * 154) >> 7);
          if (nr < 0) nr = 0; else if (nr > 255) nr = 255;
          if (ng < 0) ng = 0; else if (ng > 255) ng = 255;
          if (nb < 0) nb = 0; else if (nb > 255) nb = 255;
          uint32_t rb = ((uint32_t)nr << 16) | (uint32_t)nb;
          uint32_t out_rb = ((rb * t_inv + t_rb_a) >> 8) & 0x00FF00FFu;
          uint32_t out_g = (((uint32_t)ng * t_inv + t_g_a) >> 8) & 0xFFu;
          row_px[x] = out_rb | (out_g << 8);
        }
      }
    }
    slot->x = bounds.x;
    slot->y = bounds.y;
    slot->w = bounds.width;
    slot->h = bounds.height;
    slot->bw = bw;
    slot->bh = bh;
    slot->ds_shift = ds_shift;
    slot->radius = radius;
    slot->tint_rgb = tint_rgb;
    slot->tint_alpha = tint_alpha;
    slot->scene_gen = gen;
    slot->last_use = g_blur_lru_tick++;
    slot->valid = 1;
  }

  /* Blit cached blurred+tinted glass panel into dst, respecting clip & SDF radius */
  struct gui_rect area;
  if (!comp2_surface_clip(dst, clip, rect, &area)) return;
  uint32_t pitch_px = dst->pitch / 4u;
  uint32_t r = corner_radius;
  uint32_t max_r = (rect->width < rect->height ? rect->width : rect->height) / 2u;
  if (r > max_r) r = max_r;

  if (slot->ds_shift == 0u) {
    for (uint32_t row = 0u; row < area.height; ++row) {
      if ((row & 31u) == 0u) comp_service_pump();
      int32_t gy = area.y + (int32_t)row;
      int32_t ly = gy - rect->y;
      uint32_t sy = (uint32_t)(gy - bounds.y);
      uint32_t *dline = dst->pixels + (size_t)gy * pitch_px;
      const uint32_t *sline = slot->pixels + (size_t)sy * slot->bw;
      if (r == 0u || (ly >= (int32_t)r && ly < (int32_t)(rect->height - r))) {
        comp_copy_pixels(dline + area.x, sline + (uint32_t)(area.x - bounds.x),
                         area.width);
        continue;
      }
      for (uint32_t col = 0u; col < area.width; ++col) {
        int32_t gx = area.x + (int32_t)col;
        int32_t lx = gx - rect->x;
        uint32_t sx = (uint32_t)(gx - bounds.x);
        if (lx >= (int32_t)r && lx < (int32_t)(rect->width - r)) {
          dline[gx] = sline[sx];
          continue;
        }
        uint32_t d2 = corner_sdf_dist_sq(lx, ly, (int32_t)rect->width,
                                         (int32_t)rect->height, (int32_t)r);
        if (d2 <= r * r) dline[gx] = sline[sx];
      }
    }
  } else if (slot->ds_shift == 3u && r == 0u) {
    (void)comp2_tiles_upsample_blur_ds3(dst->pixels, pitch_px, &area, bounds.x,
                                        bounds.y, slot->pixels, slot->bw,
                                        slot->bh);
  } else {
    uint32_t sh_ds = slot->ds_shift;
    uint32_t ds_mask = (1u << sh_ds) - 1u;
    uint32_t frac_shift = 8u - sh_ds;
    uint32_t sbw = slot->bw;
    uint32_t sbh = slot->bh;
    int ds2_mid_done = 0;
    int32_t ds2_mid_y0 = 0, ds2_mid_y1 = 0;
    if (slot->ds_shift == 2u || slot->ds_shift == 3u) {
      int32_t area_y1 = area.y + (int32_t)area.height;
      ds2_mid_y0 = rect->y + (int32_t)r;
      if (ds2_mid_y0 < area.y) ds2_mid_y0 = area.y;
      ds2_mid_y1 = rect->y + (int32_t)(rect->height - r);
      if (ds2_mid_y1 > area_y1) ds2_mid_y1 = area_y1;
      if (ds2_mid_y1 > ds2_mid_y0 &&
          (uint64_t)area.width * (uint64_t)(ds2_mid_y1 - ds2_mid_y0) >= 32768u &&
          (uint32_t)(ds2_mid_y1 - ds2_mid_y0) >= 64u) {
        struct gui_rect mid_area = {area.x, ds2_mid_y0, area.width,
                                    (uint32_t)(ds2_mid_y1 - ds2_mid_y0)};
        if (slot->ds_shift == 3u) {
          (void)comp2_tiles_upsample_blur_ds3(dst->pixels, pitch_px, &mid_area,
                                              bounds.x, bounds.y, slot->pixels,
                                              sbw, sbh);
        } else {
          (void)comp2_tiles_upsample_blur_ds2(dst->pixels, pitch_px, &mid_area,
                                              bounds.x, bounds.y, slot->pixels,
                                              sbw, sbh);
        }
        ds2_mid_done = 1;
      }
    }
    for (uint32_t row = 0u; row < area.height; ++row) {
      int32_t gy = area.y + (int32_t)row;
      if (ds2_mid_done && gy >= ds2_mid_y0 && gy < ds2_mid_y1) {
        row = (uint32_t)(ds2_mid_y1 - area.y) - 1u;
        continue;
      }
      if ((row & 31u) == 0u) comp_service_pump();
      int32_t ly = gy - rect->y;
      uint32_t sy = (uint32_t)(gy - bounds.y);
      uint32_t y0 = sy >> sh_ds;
      if (y0 >= sbh) y0 = sbh - 1u;
      uint32_t y1 = (y0 + 1u < sbh) ? (y0 + 1u) : (sbh - 1u);
      uint32_t fy = (sy & ds_mask) << frac_shift;
      const uint32_t *s0 = slot->pixels + (size_t)y0 * sbw;
      const uint32_t *s1 = slot->pixels + (size_t)y1 * sbw;
      uint32_t *dline = dst->pixels + (size_t)gy * pitch_px;
      uint32_t ify = 256u - fy;
      int row_mid = (r == 0u || (ly >= (int32_t)r && ly < (int32_t)(rect->height - r)));
      for (uint32_t col = 0u; col < area.width; ++col) {
        int32_t gx = area.x + (int32_t)col;
        int32_t lx = gx - rect->x;
        uint32_t sx = (uint32_t)(gx - bounds.x);
        if (sh_ds == 3u &&
            (row_mid || (lx >= (int32_t)r && lx + 8 <= (int32_t)(rect->width - r))) &&
            (sx & 7u) == 0u && col + 8u <= area.width) {
          uint32_t x0 = sx >> 3;
          if (x0 >= sbw) x0 = sbw - 1u;
          uint32_t x1 = (x0 + 1u < sbw) ? (x0 + 1u) : (sbw - 1u);
          uint32_t l_rb, l_g, r_rb, r_g;
          v_lerp_swar(s0[x0], s1[x0], ify, fy, &l_rb, &l_g);
          v_lerp_swar(s0[x1], s1[x1], ify, fy, &r_rb, &r_g);
          dline[gx] = l_rb | (l_g << 8);
          dline[gx + 1] =
              (((l_rb * 7u + r_rb) >> 3) & 0x00FF00FFu) |
              ((((l_g * 7u + r_g) >> 3) & 0xFFu) << 8);
          dline[gx + 2] =
              (((l_rb * 3u + r_rb) >> 2) & 0x00FF00FFu) |
              ((((l_g * 3u + r_g) >> 2) & 0xFFu) << 8);
          dline[gx + 3] =
              (((l_rb * 5u + r_rb * 3u) >> 3) & 0x00FF00FFu) |
              ((((l_g * 5u + r_g * 3u) >> 3) & 0xFFu) << 8);
          dline[gx + 4] =
              (((l_rb + r_rb) >> 1) & 0x00FF00FFu) |
              ((((l_g + r_g) >> 1) & 0xFFu) << 8);
          dline[gx + 5] =
              (((l_rb * 3u + r_rb * 5u) >> 3) & 0x00FF00FFu) |
              ((((l_g * 3u + r_g * 5u) >> 3) & 0xFFu) << 8);
          dline[gx + 6] =
              (((l_rb + r_rb * 3u) >> 2) & 0x00FF00FFu) |
              ((((l_g + r_g * 3u) >> 2) & 0xFFu) << 8);
          dline[gx + 7] =
              (((l_rb + r_rb * 7u) >> 3) & 0x00FF00FFu) |
              ((((l_g + r_g * 7u) >> 3) & 0xFFu) << 8);
          col += 7u;
          continue;
        }
        if (sh_ds == 2u &&
            (row_mid || (lx >= (int32_t)r && lx + 4 <= (int32_t)(rect->width - r))) &&
            (sx & 3u) == 0u && col + 4u <= area.width) {
          uint32_t x0 = sx >> 2;
          if (x0 >= sbw) x0 = sbw - 1u;
          uint32_t x1 = (x0 + 1u < sbw) ? (x0 + 1u) : (sbw - 1u);
          uint32_t l_rb, l_g, r_rb, r_g;
          v_lerp_swar(s0[x0], s1[x0], ify, fy, &l_rb, &l_g);
          v_lerp_swar(s0[x1], s1[x1], ify, fy, &r_rb, &r_g);
          dline[gx] = l_rb | (l_g << 8);
          dline[gx + 1] =
              (((l_rb * 3u + r_rb) >> 2) & 0x00FF00FFu) |
              ((((l_g * 3u + r_g) >> 2) & 0xFFu) << 8);
          dline[gx + 2] =
              (((l_rb + r_rb) >> 1) & 0x00FF00FFu) |
              ((((l_g + r_g) >> 1) & 0xFFu) << 8);
          dline[gx + 3] =
              (((l_rb + r_rb * 3u) >> 2) & 0x00FF00FFu) |
              ((((l_g + r_g * 3u) >> 2) & 0xFFu) << 8);
          col += 3u;
          continue;
        }
        if (sh_ds == 1u &&
            (row_mid || (lx >= (int32_t)r && lx + 2 <= (int32_t)(rect->width - r))) &&
            (sx & 1u) == 0u && col + 2u <= area.width) {
          uint32_t x0 = sx >> 1;
          if (x0 >= sbw) x0 = sbw - 1u;
          uint32_t x1 = (x0 + 1u < sbw) ? (x0 + 1u) : (sbw - 1u);
          uint32_t l_rb, l_g, r_rb, r_g;
          v_lerp_swar(s0[x0], s1[x0], ify, fy, &l_rb, &l_g);
          v_lerp_swar(s0[x1], s1[x1], ify, fy, &r_rb, &r_g);
          dline[gx] = l_rb | (l_g << 8);
          dline[gx + 1] =
              (((l_rb + r_rb) >> 1) & 0x00FF00FFu) |
              ((((l_g + r_g) >> 1) & 0xFFu) << 8);
          col += 1u;
          continue;
        }
        if (!row_mid && !(lx >= (int32_t)r && lx < (int32_t)(rect->width - r))) {
          uint32_t d2 = corner_sdf_dist_sq(lx, ly, (int32_t)rect->width,
                                           (int32_t)rect->height, (int32_t)r);
          if (d2 > r * r) continue;
        }
        uint32_t x0 = sx >> sh_ds;
        if (x0 >= sbw) x0 = sbw - 1u;
        uint32_t x1 = (x0 + 1u < sbw) ? (x0 + 1u) : (sbw - 1u);
        uint32_t fx = (sx & ds_mask) << frac_shift;
        dline[gx] = sample_bilinear_slot(s0, s1, x0, x1, fx, fy);
      }
    }
  }
  if (border_alpha > 0u) {
    comp2_stroke_rounded_rect(dst, clip, rect, corner_radius, 1u, border_rgb,
                              border_alpha);
  }
}

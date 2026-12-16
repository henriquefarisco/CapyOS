#include "gui/core/internal/compositor_v2_internal.h"
#ifndef UNIT_TEST
#include "arch/x86_64/smp.h"
#include "kernel/container.h"
#include "kernel/scheduler_work.h"
#include "memory/pmm.h"
#endif

#if defined(__SSE2__) && !defined(__AVX2__)
#include <emmintrin.h>
#endif

#define TILE_WORKERS_MAX 4u
#define TILE_SIZE_PX 64u

struct tile_job_args {
  uint32_t *dst;
  const uint32_t *src;
  uint32_t stride_px;
  struct gui_rect area;
  uint32_t fill_rgb;
  int use_src;
};

struct blur_ds3_job_args {
  uint32_t *dst;
  uint32_t dst_stride_px;
  struct gui_rect stripe;
  int32_t bounds_x;
  int32_t bounds_y;
  const uint32_t *src;
  uint32_t sbw;
  uint32_t sbh;
};

struct scaled_blend_job_args {
  uint32_t *dst;
  uint32_t dst_stride_px;
  struct gui_rect stripe;
  int32_t dst_origin_x;
  int32_t dst_origin_y;
  const uint32_t *src;
  uint32_t sw;
  uint32_t sh;
  uint32_t x_step_q16;
  uint32_t y_step_q16;
  uint32_t alpha;
  uint32_t src_skip_top;
};

static void compose_rect_sse2(uint32_t *dst, const uint32_t *src,
                              uint32_t stride_px, const struct gui_rect *area,
                              uint32_t fill_rgb, int use_src,
                              int pump_service) {
  if (!dst || !area || area->width == 0u || area->height == 0u) return;
  for (uint32_t r = 0u; r < area->height; ++r) {
    if (pump_service && (r & 15u) == 0u) comp_service_pump();
    size_t row_off =
        (size_t)(area->y + (int32_t)r) * stride_px + (size_t)area->x;
    uint32_t *d = dst + row_off;
    if (use_src && src) {
      comp2_copy_pixels_sse2(d, src + row_off, area->width);
    } else {
      uint32_t val = fill_rgb & 0x00FFFFFFu;
      uint32_t c = 0u;
#if defined(__SSE2__) && !defined(__AVX2__)
      __m128i v = _mm_set1_epi32((int)val);
      while (c + 16u <= area->width) {
        _mm_storeu_si128((__m128i *)(d + c), v);
        _mm_storeu_si128((__m128i *)(d + c + 4u), v);
        _mm_storeu_si128((__m128i *)(d + c + 8u), v);
        _mm_storeu_si128((__m128i *)(d + c + 12u), v);
        c += 16u;
      }
      while (c + 4u <= area->width) {
        _mm_storeu_si128((__m128i *)(d + c), v);
        c += 4u;
      }
#endif
      while (c < area->width) {
        d[c] = val;
        c++;
      }
    }
  }
}

#ifndef UNIT_TEST
static struct scheduler_work g_tile_works[TILE_WORKERS_MAX];
static struct tile_job_args g_tile_args[TILE_WORKERS_MAX];
static uint8_t *g_tile_stacks[TILE_WORKERS_MAX];
static int g_tile_stacks_ready = 0;

static void tile_worker_entry(void *arg) {
  struct tile_job_args *job = (struct tile_job_args *)arg;
  if (!job) return;
  compose_rect_sse2(job->dst, job->src, job->stride_px, &job->area,
                    job->fill_rgb, job->use_src, 0);
}

static int ensure_tile_stacks(void) {
  if (g_tile_stacks_ready) return 1;
  size_t pages_per_stack =
      (SCHED_WORK_STACK_BYTES + PMM_PAGE_SIZE - 1u) / PMM_PAGE_SIZE;
  if (!pmm_tier_has_headroom(PMM_TIER_DESKTOP_INTERACTIVE,
                             pages_per_stack * TILE_WORKERS_MAX)) {
    return 0;
  }
  for (uint32_t i = 0u; i < TILE_WORKERS_MAX; ++i) {
    uint64_t phys = pmm_alloc_pages(pages_per_stack);
    if (!phys) return 0;
    g_tile_stacks[i] = (uint8_t *)(uintptr_t)phys;
  }
  g_tile_stacks_ready = 1;
  return 1;
}
#endif

uint32_t comp2_tiles_compose_solid_or_copy(uint32_t *dst, const uint32_t *src,
                                           uint32_t stride_px,
                                           const struct gui_rect *rect,
                                           uint32_t fill_rgb, int use_src) {
  if (!dst || !rect || rect->width == 0u || rect->height == 0u ||
      stride_px == 0u) {
    return 0u;
  }

#ifndef UNIT_TEST
  uint32_t cpus = smp_online_count();
  if (cpus > 1u &&
      (uint64_t)rect->width * (uint64_t)rect->height >= 65536u &&
      rect->height >= 64u && ensure_tile_stacks()) {
    uint32_t stripes = cpus < TILE_WORKERS_MAX ? cpus : TILE_WORKERS_MAX;
    if (stripes > rect->height / 32u) stripes = rect->height / 32u;
    if (stripes > 1u) {
      uint32_t dispatched = 0u;
      uint32_t stripe_h = rect->height / stripes;
      uint32_t rem = rect->height % stripes;
      int32_t cur_y = rect->y;

      for (uint32_t i = 0u; i < stripes - 1u; ++i) {
        uint32_t h = stripe_h + (i < rem ? 1u : 0u);
        g_tile_args[i].dst = dst;
        g_tile_args[i].src = src;
        g_tile_args[i].stride_px = stride_px;
        g_tile_args[i].area.x = rect->x;
        g_tile_args[i].area.y = cur_y;
        g_tile_args[i].area.width = rect->width;
        g_tile_args[i].area.height = h;
        g_tile_args[i].fill_rgb = fill_rgb;
        g_tile_args[i].use_src = use_src;
        if (scheduler_work_submit_idle_ap(&g_tile_works[i], g_tile_stacks[i],
                                          tile_worker_entry, &g_tile_args[i],
                                          CAPY_TIER_DESKTOP_INTERACTIVE) == 0) {
          dispatched |= (1u << i);
          g_metrics_v2.smp_tile_jobs++;
        } else {
          compose_rect_sse2(dst, src, stride_px, &g_tile_args[i].area, fill_rgb,
                            use_src, 1);
        }
        cur_y += (int32_t)h;
      }

      /* BSP handles final stripe in parallel with APs. */
      struct gui_rect tail = {
          rect->x, cur_y, rect->width,
          (uint32_t)((rect->y + (int32_t)rect->height) - cur_y),
      };
      compose_rect_sse2(dst, src, stride_px, &tail, fill_rgb, use_src, 1);

      for (uint32_t i = 0u; i < stripes - 1u; ++i) {
        if (!(dispatched & (1u << i))) continue;
        while (!scheduler_work_done(&g_tile_works[i])) {
          __asm__ volatile("pause");
        }
      }
      return stripes;
    }
  }
#endif

  compose_rect_sse2(dst, src, stride_px, rect, fill_rgb, use_src, 1);
  return 1u;
}

static inline void ds3_v_lerp(uint32_t c0, uint32_t c1, uint32_t ify,
                              uint32_t fy, uint32_t *out_rb, uint32_t *out_g) {
  *out_rb =
      (((c0 & 0x00FF00FFu) * ify + (c1 & 0x00FF00FFu) * fy) >> 8) & 0x00FF00FFu;
  *out_g =
      ((((c0 >> 8) & 0xFFu) * ify + ((c1 >> 8) & 0xFFu) * fy) >> 8) & 0xFFu;
}

static void upsample_blur_ds3_stripe(uint32_t *dst, uint32_t dst_stride_px,
                                     const struct gui_rect *stripe,
                                     int32_t bounds_x, int32_t bounds_y,
                                     const uint32_t *src, uint32_t sbw,
                                     uint32_t sbh) {
  if (!dst || !stripe || !src || sbw == 0u || sbh == 0u ||
      stripe->width == 0u || stripe->height == 0u) {
    return;
  }
  for (uint32_t r = 0u; r < stripe->height; ++r) {
    int32_t gy = stripe->y + (int32_t)r;
    uint32_t sy = (uint32_t)(gy - bounds_y);
    uint32_t y0 = sy >> 3;
    if (y0 >= sbh) y0 = sbh - 1u;
    uint32_t y1 = (y0 + 1u < sbh) ? (y0 + 1u) : (sbh - 1u);
    uint32_t fy = (sy & 7u) << 5;
    uint32_t ify = 256u - fy;
    const uint32_t *s0 = src + (size_t)y0 * sbw;
    const uint32_t *s1 = src + (size_t)y1 * sbw;
    uint32_t *dline = dst + (size_t)gy * dst_stride_px;

    uint32_t prev_x = 0xFFFFFFFFu, prev_rb = 0u, prev_g = 0u;
    for (uint32_t col = 0u; col < stripe->width; ++col) {
      int32_t gx = stripe->x + (int32_t)col;
      uint32_t sx = (uint32_t)(gx - bounds_x);
      uint32_t x0 = sx >> 3;
      if (x0 >= sbw) x0 = sbw - 1u;
      uint32_t x1 = (x0 + 1u < sbw) ? (x0 + 1u) : (sbw - 1u);
      uint32_t l_rb, l_g, r_rb, r_g;
      if (x0 == prev_x) {
        l_rb = prev_rb;
        l_g = prev_g;
      } else {
        ds3_v_lerp(s0[x0], s1[x0], ify, fy, &l_rb, &l_g);
      }
      ds3_v_lerp(s0[x1], s1[x1], ify, fy, &r_rb, &r_g);
      prev_x = x1;
      prev_rb = r_rb;
      prev_g = r_g;

      if ((sx & 7u) == 0u && col + 8u <= stripe->width) {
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

      uint32_t fx = (sx & 7u) << 5;
      uint32_t ifx = 256u - fx;
      uint32_t rb = ((l_rb * ifx + r_rb * fx) >> 8) & 0x00FF00FFu;
      uint32_t g = ((l_g * ifx + r_g * fx) >> 8) & 0xFFu;
      dline[gx] = rb | (g << 8);
    }
  }
}

#ifndef UNIT_TEST
static struct blur_ds3_job_args g_blur_ds3_args[TILE_WORKERS_MAX];

static void blur_ds3_worker_entry(void *arg) {
  struct blur_ds3_job_args *job = (struct blur_ds3_job_args *)arg;
  if (!job) return;
  upsample_blur_ds3_stripe(job->dst, job->dst_stride_px, &job->stripe,
                           job->bounds_x, job->bounds_y, job->src, job->sbw,
                           job->sbh);
}
#endif

uint32_t comp2_tiles_upsample_blur_ds3(uint32_t *dst, uint32_t dst_stride_px,
                                       const struct gui_rect *area,
                                       int32_t bounds_x, int32_t bounds_y,
                                       const uint32_t *src, uint32_t sbw,
                                       uint32_t sbh) {
  if (!dst || !area || !src || dst_stride_px == 0u ||
      area->width == 0u || area->height == 0u || sbw == 0u || sbh == 0u) {
    return 0u;
  }

#ifndef UNIT_TEST
  uint32_t cpus = smp_online_count();
  if (cpus > 1u &&
      (uint64_t)area->width * (uint64_t)area->height >= 65536u &&
      area->height >= 64u && ensure_tile_stacks()) {
    uint32_t stripes = cpus < TILE_WORKERS_MAX ? cpus : TILE_WORKERS_MAX;
    if (stripes > area->height / 32u) stripes = area->height / 32u;
    if (stripes > 1u) {
      uint32_t dispatched = 0u;
      uint32_t stripe_h = area->height / stripes;
      uint32_t rem = area->height % stripes;
      int32_t cur_y = area->y;

      for (uint32_t i = 0u; i < stripes - 1u; ++i) {
        uint32_t h = stripe_h + (i < rem ? 1u : 0u);
        g_blur_ds3_args[i].dst = dst;
        g_blur_ds3_args[i].dst_stride_px = dst_stride_px;
        g_blur_ds3_args[i].stripe =
            (struct gui_rect){area->x, cur_y, area->width, h};
        g_blur_ds3_args[i].bounds_x = bounds_x;
        g_blur_ds3_args[i].bounds_y = bounds_y;
        g_blur_ds3_args[i].src = src;
        g_blur_ds3_args[i].sbw = sbw;
        g_blur_ds3_args[i].sbh = sbh;
        if (scheduler_work_submit_idle_ap(&g_tile_works[i], g_tile_stacks[i],
                                          blur_ds3_worker_entry,
                                          &g_blur_ds3_args[i],
                                          CAPY_TIER_DESKTOP_INTERACTIVE) == 0) {
          dispatched |= (1u << i);
          g_metrics_v2.smp_tile_jobs++;
        } else {
          upsample_blur_ds3_stripe(dst, dst_stride_px,
                                   &g_blur_ds3_args[i].stripe, bounds_x,
                                   bounds_y, src, sbw, sbh);
        }
        cur_y += (int32_t)h;
      }

      struct gui_rect tail = {
          area->x, cur_y, area->width,
          (uint32_t)((area->y + (int32_t)area->height) - cur_y),
      };
      upsample_blur_ds3_stripe(dst, dst_stride_px, &tail, bounds_x, bounds_y,
                               src, sbw, sbh);

      for (uint32_t i = 0u; i < stripes - 1u; ++i) {
        if (!(dispatched & (1u << i))) continue;
        while (!scheduler_work_done(&g_tile_works[i])) {
          __asm__ volatile("pause");
        }
      }
      return stripes;
    }
  }
#endif

  upsample_blur_ds3_stripe(dst, dst_stride_px, area, bounds_x, bounds_y, src,
                           sbw, sbh);
  return 1u;
}

void comp2_copy_pixels_sse2(uint32_t *dst, const uint32_t *src, size_t pixels) {
  size_t c = 0u;
#if defined(__SSE2__) && !defined(__AVX2__)
  while (c + 16u <= pixels) {
    __m128i v0 = _mm_loadu_si128((const __m128i *)(src + c));
    __m128i v1 = _mm_loadu_si128((const __m128i *)(src + c + 4u));
    __m128i v2 = _mm_loadu_si128((const __m128i *)(src + c + 8u));
    __m128i v3 = _mm_loadu_si128((const __m128i *)(src + c + 12u));
    _mm_storeu_si128((__m128i *)(dst + c), v0);
    _mm_storeu_si128((__m128i *)(dst + c + 4u), v1);
    _mm_storeu_si128((__m128i *)(dst + c + 8u), v2);
    _mm_storeu_si128((__m128i *)(dst + c + 12u), v3);
    c += 16u;
  }
  while (c + 4u <= pixels) {
    __m128i v = _mm_loadu_si128((const __m128i *)(src + c));
    _mm_storeu_si128((__m128i *)(dst + c), v);
    c += 4u;
  }
#endif
  while (c < pixels) {
    dst[c] = src[c];
    c++;
  }
}

static void upsample_blur_ds2_stripe(uint32_t *dst, uint32_t dst_stride_px,
                                     const struct gui_rect *stripe,
                                     int32_t bounds_x, int32_t bounds_y,
                                     const uint32_t *src, uint32_t sbw,
                                     uint32_t sbh) {
  if (!dst || !stripe || !src || sbw == 0u || sbh == 0u ||
      stripe->width == 0u || stripe->height == 0u) {
    return;
  }
  for (uint32_t r = 0u; r < stripe->height; ++r) {
    int32_t gy = stripe->y + (int32_t)r;
    uint32_t sy = (uint32_t)(gy - bounds_y);
    uint32_t y0 = sy >> 2;
    if (y0 >= sbh) y0 = sbh - 1u;
    uint32_t y1 = (y0 + 1u < sbh) ? (y0 + 1u) : (sbh - 1u);
    uint32_t fy = (sy & 3u) << 6;
    uint32_t ify = 256u - fy;
    const uint32_t *s0 = src + (size_t)y0 * sbw;
    const uint32_t *s1 = src + (size_t)y1 * sbw;
    uint32_t *dline = dst + (size_t)gy * dst_stride_px;

    uint32_t prev_x = 0xFFFFFFFFu, prev_rb = 0u, prev_g = 0u;
    for (uint32_t col = 0u; col < stripe->width; ++col) {
      int32_t gx = stripe->x + (int32_t)col;
      uint32_t sx = (uint32_t)(gx - bounds_x);
      uint32_t x0 = sx >> 2;
      if (x0 >= sbw) x0 = sbw - 1u;
      uint32_t x1 = (x0 + 1u < sbw) ? (x0 + 1u) : (sbw - 1u);
      uint32_t l_rb, l_g, r_rb, r_g;
      if (x0 == prev_x) {
        l_rb = prev_rb;
        l_g = prev_g;
      } else {
        ds3_v_lerp(s0[x0], s1[x0], ify, fy, &l_rb, &l_g);
      }
      ds3_v_lerp(s0[x1], s1[x1], ify, fy, &r_rb, &r_g);
      prev_x = x1;
      prev_rb = r_rb;
      prev_g = r_g;

      if ((sx & 3u) == 0u && col + 4u <= stripe->width) {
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

      uint32_t fx = (sx & 3u) << 6;
      uint32_t ifx = 256u - fx;
      uint32_t rb = ((l_rb * ifx + r_rb * fx) >> 8) & 0x00FF00FFu;
      uint32_t g = ((l_g * ifx + r_g * fx) >> 8) & 0xFFu;
      dline[gx] = rb | (g << 8);
    }
  }
}

#ifndef UNIT_TEST
static void blur_ds2_worker_entry(void *arg) {
  struct blur_ds3_job_args *job = (struct blur_ds3_job_args *)arg;
  if (!job) return;
  upsample_blur_ds2_stripe(job->dst, job->dst_stride_px, &job->stripe,
                           job->bounds_x, job->bounds_y, job->src, job->sbw,
                           job->sbh);
}
#endif

uint32_t comp2_tiles_upsample_blur_ds2(uint32_t *dst, uint32_t dst_stride_px,
                                       const struct gui_rect *area,
                                       int32_t bounds_x, int32_t bounds_y,
                                       const uint32_t *src, uint32_t sbw,
                                       uint32_t sbh) {
  if (!dst || !area || !src || dst_stride_px == 0u ||
      area->width == 0u || area->height == 0u || sbw == 0u || sbh == 0u) {
    return 0u;
  }

#ifndef UNIT_TEST
  uint32_t cpus = smp_online_count();
  if (cpus > 1u &&
      (uint64_t)area->width * (uint64_t)area->height >= 32768u &&
      area->height >= 64u && ensure_tile_stacks()) {
    uint32_t stripes = cpus < TILE_WORKERS_MAX ? cpus : TILE_WORKERS_MAX;
    if (stripes > area->height / 32u) stripes = area->height / 32u;
    if (stripes > 1u) {
      uint32_t dispatched = 0u;
      uint32_t stripe_h = area->height / stripes;
      uint32_t rem = area->height % stripes;
      int32_t cur_y = area->y;

      for (uint32_t i = 0u; i < stripes - 1u; ++i) {
        uint32_t h = stripe_h + (i < rem ? 1u : 0u);
        g_blur_ds3_args[i].dst = dst;
        g_blur_ds3_args[i].dst_stride_px = dst_stride_px;
        g_blur_ds3_args[i].stripe =
            (struct gui_rect){area->x, cur_y, area->width, h};
        g_blur_ds3_args[i].bounds_x = bounds_x;
        g_blur_ds3_args[i].bounds_y = bounds_y;
        g_blur_ds3_args[i].src = src;
        g_blur_ds3_args[i].sbw = sbw;
        g_blur_ds3_args[i].sbh = sbh;
        if (scheduler_work_submit_idle_ap(&g_tile_works[i], g_tile_stacks[i],
                                          blur_ds2_worker_entry,
                                          &g_blur_ds3_args[i],
                                          CAPY_TIER_DESKTOP_INTERACTIVE) == 0) {
          dispatched |= (1u << i);
          g_metrics_v2.smp_tile_jobs++;
        } else {
          upsample_blur_ds2_stripe(dst, dst_stride_px,
                                   &g_blur_ds3_args[i].stripe, bounds_x,
                                   bounds_y, src, sbw, sbh);
        }
        cur_y += (int32_t)h;
      }

      struct gui_rect tail = {
          area->x, cur_y, area->width,
          (uint32_t)((area->y + (int32_t)area->height) - cur_y),
      };
      upsample_blur_ds2_stripe(dst, dst_stride_px, &tail, bounds_x, bounds_y,
                               src, sbw, sbh);

      for (uint32_t i = 0u; i < stripes - 1u; ++i) {
        if (!(dispatched & (1u << i))) continue;
        while (!scheduler_work_done(&g_tile_works[i])) {
          __asm__ volatile("pause");
        }
      }
      return stripes;
    }
  }
#endif

  upsample_blur_ds2_stripe(dst, dst_stride_px, area, bounds_x, bounds_y, src,
                           sbw, sbh);
  return 1u;
}

static void blend_scaled_stripe(uint32_t *dst, uint32_t dst_stride_px,
                                const struct gui_rect *stripe,
                                int32_t dst_origin_x, int32_t dst_origin_y,
                                const uint32_t *src, uint32_t sw, uint32_t sh,
                                uint32_t x_step_q16, uint32_t y_step_q16,
                                uint32_t alpha, uint32_t src_skip_top) {
  if (!dst || !stripe || !src || sw == 0u || sh == 0u ||
      stripe->width == 0u || stripe->height == 0u || alpha == 0u) {
    return;
  }
  uint32_t x0_q16 = (stripe->x > dst_origin_x)
                        ? (uint32_t)(stripe->x - dst_origin_x) * x_step_q16
                        : 0u;
  uint32_t inv = 256u - alpha;
  for (uint32_t row = 0u; row < stripe->height; ++row) {
    int32_t gy = stripe->y + (int32_t)row;
    int32_t py_off = gy - dst_origin_y;
    uint32_t sy = (py_off > 0) ? (((uint32_t)py_off * y_step_q16) >> 16) : 0u;
    uint32_t by = (sy > src_skip_top) ? (sy - src_skip_top) : 0u;
    if (by >= sh) by = sh - 1u;
    const uint32_t *srow = src + (size_t)by * sw;
    uint32_t *dline = dst + (size_t)gy * dst_stride_px + (size_t)stripe->x;
    uint32_t sx_q16 = x0_q16;
    uint32_t col = 0u;
#if defined(__SSE2__) && !defined(__AVX2__)
    if (alpha < 254u && stripe->width >= 4u) {
      __m128i v_zero = _mm_setzero_si128();
      __m128i v_a = _mm_set1_epi16((short)(uint16_t)alpha);
      __m128i v_inv = _mm_set1_epi16((short)(uint16_t)inv);
      __m128i v_mask = _mm_set1_epi32(0x00FFFFFF);
      for (; col + 4u <= stripe->width; col += 4u) {
        uint32_t i0 = sx_q16 >> 16; sx_q16 += x_step_q16; if (i0 >= sw) i0 = sw - 1u;
        uint32_t i1 = sx_q16 >> 16; sx_q16 += x_step_q16; if (i1 >= sw) i1 = sw - 1u;
        uint32_t i2 = sx_q16 >> 16; sx_q16 += x_step_q16; if (i2 >= sw) i2 = sw - 1u;
        uint32_t i3 = sx_q16 >> 16; sx_q16 += x_step_q16; if (i3 >= sw) i3 = sw - 1u;
        __m128i s4 = _mm_set_epi32((int)srow[i3], (int)srow[i2],
                                   (int)srow[i1], (int)srow[i0]);
        __m128i d4 = _mm_loadu_si128((const __m128i *)(dline + col));
        __m128i slo = _mm_mullo_epi16(_mm_unpacklo_epi8(s4, v_zero), v_a);
        __m128i shi = _mm_mullo_epi16(_mm_unpackhi_epi8(s4, v_zero), v_a);
        __m128i dlo = _mm_mullo_epi16(_mm_unpacklo_epi8(d4, v_zero), v_inv);
        __m128i dhi = _mm_mullo_epi16(_mm_unpackhi_epi8(d4, v_zero), v_inv);
        __m128i lo = _mm_srli_epi16(_mm_add_epi16(dlo, slo), 8);
        __m128i hi = _mm_srli_epi16(_mm_add_epi16(dhi, shi), 8);
        _mm_storeu_si128((__m128i *)(dline + col),
                         _mm_and_si128(_mm_packus_epi16(lo, hi), v_mask));
      }
    }
#endif
    for (; col < stripe->width; ++col) {
      uint32_t sx = sx_q16 >> 16;
      sx_q16 += x_step_q16;
      if (sx >= sw) sx = sw - 1u;
      uint32_t sp = srow[sx];
      if (alpha >= 254u) {
        dline[col] = sp & 0x00FFFFFFu;
      } else {
        uint32_t d = dline[col];
        uint32_t rb =
            (((d & 0x00FF00FFu) * inv + (sp & 0x00FF00FFu) * alpha) >> 8) &
            0x00FF00FFu;
        uint32_t g =
            ((((d >> 8) & 0xFFu) * inv + ((sp >> 8) & 0xFFu) * alpha) >> 8) &
            0xFFu;
        dline[col] = rb | (g << 8);
      }
    }
  }
}

#ifndef UNIT_TEST
static struct scaled_blend_job_args g_scaled_args[TILE_WORKERS_MAX];

static void scaled_blend_worker_entry(void *arg) {
  struct scaled_blend_job_args *job = (struct scaled_blend_job_args *)arg;
  if (!job) return;
  blend_scaled_stripe(job->dst, job->dst_stride_px, &job->stripe,
                      job->dst_origin_x, job->dst_origin_y, job->src, job->sw,
                      job->sh, job->x_step_q16, job->y_step_q16, job->alpha,
                      job->src_skip_top);
}
#endif

uint32_t comp2_tiles_blend_scaled(uint32_t *dst, uint32_t dst_stride_px,
                                  const struct gui_rect *area,
                                  int32_t dst_origin_x, int32_t dst_origin_y,
                                  const uint32_t *src, uint32_t sw, uint32_t sh,
                                  uint32_t x_step_q16, uint32_t y_step_q16,
                                  uint32_t alpha, uint32_t src_skip_top) {
  if (!dst || !area || !src || dst_stride_px == 0u ||
      area->width == 0u || area->height == 0u || sw == 0u || sh == 0u ||
      alpha == 0u) {
    return 0u;
  }

#ifndef UNIT_TEST
  uint32_t cpus = smp_online_count();
  if (cpus > 1u &&
      (uint64_t)area->width * (uint64_t)area->height >= 65536u &&
      area->height >= 64u && ensure_tile_stacks()) {
    uint32_t stripes = cpus < TILE_WORKERS_MAX ? cpus : TILE_WORKERS_MAX;
    if (stripes > area->height / 32u) stripes = area->height / 32u;
    if (stripes > 1u) {
      uint32_t dispatched = 0u;
      uint32_t stripe_h = area->height / stripes;
      uint32_t rem = area->height % stripes;
      int32_t cur_y = area->y;

      for (uint32_t i = 0u; i < stripes - 1u; ++i) {
        uint32_t h = stripe_h + (i < rem ? 1u : 0u);
        g_scaled_args[i].dst = dst;
        g_scaled_args[i].dst_stride_px = dst_stride_px;
        g_scaled_args[i].stripe =
            (struct gui_rect){area->x, cur_y, area->width, h};
        g_scaled_args[i].dst_origin_x = dst_origin_x;
        g_scaled_args[i].dst_origin_y = dst_origin_y;
        g_scaled_args[i].src = src;
        g_scaled_args[i].sw = sw;
        g_scaled_args[i].sh = sh;
        g_scaled_args[i].x_step_q16 = x_step_q16;
        g_scaled_args[i].y_step_q16 = y_step_q16;
        g_scaled_args[i].alpha = alpha;
        g_scaled_args[i].src_skip_top = src_skip_top;
        if (scheduler_work_submit_idle_ap(&g_tile_works[i], g_tile_stacks[i],
                                          scaled_blend_worker_entry,
                                          &g_scaled_args[i],
                                          CAPY_TIER_DESKTOP_INTERACTIVE) == 0) {
          dispatched |= (1u << i);
          g_metrics_v2.smp_tile_jobs++;
        } else {
          blend_scaled_stripe(dst, dst_stride_px, &g_scaled_args[i].stripe,
                              dst_origin_x, dst_origin_y, src, sw, sh,
                              x_step_q16, y_step_q16, alpha, src_skip_top);
        }
        cur_y += (int32_t)h;
      }

      struct gui_rect tail = {
          area->x, cur_y, area->width,
          (uint32_t)((area->y + (int32_t)area->height) - cur_y),
      };
      blend_scaled_stripe(dst, dst_stride_px, &tail, dst_origin_x, dst_origin_y,
                          src, sw, sh, x_step_q16, y_step_q16, alpha,
                          src_skip_top);

      for (uint32_t i = 0u; i < stripes - 1u; ++i) {
        if (!(dispatched & (1u << i))) continue;
        while (!scheduler_work_done(&g_tile_works[i])) {
          __asm__ volatile("pause");
        }
      }
      return stripes;
    }
  }
#endif

  blend_scaled_stripe(dst, dst_stride_px, area, dst_origin_x, dst_origin_y, src,
                      sw, sh, x_step_q16, y_step_q16, alpha, src_skip_top);
  return 1u;
}

struct glass_body_job_args {
  uint32_t *dst;
  uint32_t dst_stride_px;
  struct gui_rect stripe;
  const uint32_t *src;
  uint32_t src_stride_px;
  int32_t win_x;
  int32_t win_y;
  uint32_t win_w;
  uint32_t total_h;
  uint32_t title_h;
  uint32_t corner_r;
  uint32_t primary_bg;
  uint32_t c_card;
  uint32_t c_side;
  uint32_t c_panel;
  uint32_t bg_alpha;
  int use_glass;
  int is_dark;
};

static inline int tiles_glass_dark_extra(uint32_t rgb) {
  if ((rgb & 0x00E0C0C0u) != 0u) return 0;
  return rgb == 0x000E1F2Eu || rgb == 0x00102226u || rgb == 0x0009101Bu ||
         rgb == 0x000A1622u || rgb == 0x000E2328u || rgb == 0x000A222Eu ||
         rgb == 0x00173B3Fu || rgb == 0x000B131Eu || rgb == 0x00111A24u ||
         rgb == 0x0016212Cu || rgb == 0x000C1622u || rgb == 0x000E1624u ||
         rgb == 0x00142F32u || rgb == 0x000B1D24u;
}

static inline uint32_t tiles_swar_blend(uint32_t d, uint32_t s, uint32_t a) {
  uint32_t inv = 256u - a;
  uint32_t rb =
      (((d & 0x00FF00FFu) * inv + (s & 0x00FF00FFu) * a) >> 8) & 0x00FF00FFu;
  uint32_t g =
      ((((d >> 8) & 0xFFu) * inv + ((s >> 8) & 0xFFu) * a) >> 8) & 0xFFu;
  return rb | (g << 8);
}

static void blit_glass_body_stripe(const struct glass_body_job_args *job,
                                   int pump_service) {
  const struct gui_rect *area = &job->stripe;
  uint32_t r_cr = job->corner_r;
  uint32_t w = job->win_w;
  uint32_t th = job->total_h;
  int has_primary = (job->primary_bg != 0u);
  uint32_t prim = job->primary_bg & 0x00FFFFFFu;

  for (uint32_t r_idx = 0u; r_idx < area->height; ++r_idx) {
    if (pump_service && (r_idx & 31u) == 0u) comp_service_pump();
    int32_t py = area->y + (int32_t)r_idx;
    uint32_t row = (uint32_t)(py - job->win_y);
    uint32_t col_start = (uint32_t)(area->x - job->win_x);
    uint32_t win_row = row + job->title_h;
    int check_corner =
        (r_cr != 0u) && (win_row < r_cr || win_row + r_cr >= th);
    uint32_t *dline =
        job->dst + (size_t)py * job->dst_stride_px + (size_t)area->x;
    const uint32_t *sline =
        job->src + (size_t)row * job->src_stride_px + col_start;

    if (!job->use_glass) {
      if (!check_corner) {
        comp2_copy_pixels_sse2(dline, sline, area->width);
      } else {
        for (uint32_t c = 0u; c < area->width; ++c) {
          if (comp_window_pixel_inside(col_start + c, win_row, w, th, r_cr)) {
            dline[c] = sline[c];
          }
        }
      }
      continue;
    }

    if (!check_corner) {
      if (!job->is_dark) {
        for (uint32_t c = 0u; c < area->width; ++c) {
          uint32_t spx = sline[c] & 0x00FFFFFFu;
          if (has_primary && spx == prim) {
            continue;
          }
          if (spx == job->c_side) {
            dline[c] = tiles_swar_blend(dline[c], spx, job->bg_alpha);
          } else {
            dline[c] = spx;
          }
        }
      } else {
        for (uint32_t c = 0u; c < area->width; ++c) {
          uint32_t spx = sline[c] & 0x00FFFFFFu;
          if (has_primary && spx == prim) continue;
          dline[c] = tiles_glass_dark_extra(spx)
                         ? tiles_swar_blend(dline[c], spx, job->bg_alpha)
                         : spx;
        }
      }
    } else {
      for (uint32_t c = 0u; c < area->width; ++c) {
        if (!comp_window_pixel_inside(col_start + c, win_row, w, th, r_cr)) {
          continue;
        }
        uint32_t spx = sline[c] & 0x00FFFFFFu;
        if (has_primary && spx == prim) continue;
        if (!job->is_dark) {
          dline[c] = (spx == job->c_side)
                         ? tiles_swar_blend(dline[c], spx, job->bg_alpha)
                         : spx;
        } else {
          dline[c] = tiles_glass_dark_extra(spx)
                         ? tiles_swar_blend(dline[c], spx, job->bg_alpha)
                         : spx;
        }
      }
    }
  }
}

#ifndef UNIT_TEST
static struct glass_body_job_args g_glass_args[TILE_WORKERS_MAX];
static void glass_body_worker_entry(void *arg) {
  if (arg) blit_glass_body_stripe((const struct glass_body_job_args *)arg, 0);
}
#endif

uint32_t comp2_tiles_blit_glass_body(
    uint32_t *dst, uint32_t dst_stride_px, const struct gui_rect *area,
    const uint32_t *src, uint32_t src_stride_px, int32_t win_x, int32_t win_y,
    uint32_t win_w, uint32_t total_h, uint32_t title_h, uint32_t corner_r,
    uint32_t primary_bg, uint32_t c_card, uint32_t c_side, uint32_t c_panel,
    uint32_t bg_alpha, int use_glass, int is_dark) {
  struct glass_body_job_args base = {
      dst,     dst_stride_px, *area, src,      src_stride_px, win_x,
      win_y,   win_w,         total_h, title_h,  corner_r,      primary_bg,
      c_card,  c_side,        c_panel, bg_alpha, use_glass,     is_dark};
  if (!dst || !area || !src || area->width == 0u || area->height == 0u)
    return 0u;
#ifndef UNIT_TEST
  uint32_t cpus = smp_online_count();
  if (cpus > 1u &&
      (uint64_t)area->width * (uint64_t)area->height >= 65536u &&
      area->height >= 64u && ensure_tile_stacks()) {
    uint32_t stripes = cpus < TILE_WORKERS_MAX ? cpus : TILE_WORKERS_MAX;
    if (stripes > area->height / 32u) stripes = area->height / 32u;
    if (stripes > 1u) {
      uint32_t dispatched = 0u;
      uint32_t stripe_h = area->height / stripes;
      uint32_t rem = area->height % stripes;
      int32_t cur_y = area->y;
      for (uint32_t i = 0u; i < stripes - 1u; ++i) {
        uint32_t h = stripe_h + (i < rem ? 1u : 0u);
        g_glass_args[i] = base;
        g_glass_args[i].stripe = (struct gui_rect){area->x, cur_y, area->width, h};
        if (scheduler_work_submit_idle_ap(&g_tile_works[i], g_tile_stacks[i],
                                          glass_body_worker_entry,
                                          &g_glass_args[i],
                                          CAPY_TIER_DESKTOP_INTERACTIVE) == 0) {
          dispatched |= (1u << i);
          g_metrics_v2.smp_tile_jobs++;
        } else {
          blit_glass_body_stripe(&g_glass_args[i], 1);
        }
        cur_y += (int32_t)h;
      }
      base.stripe = (struct gui_rect){
          area->x, cur_y, area->width,
          (uint32_t)((area->y + (int32_t)area->height) - cur_y)};
      blit_glass_body_stripe(&base, 1);
      for (uint32_t i = 0u; i < stripes - 1u; ++i) {
        if (!(dispatched & (1u << i))) continue;
        while (!scheduler_work_done(&g_tile_works[i])) __asm__ volatile("pause");
      }
      return stripes;
    }
  }
#endif
  blit_glass_body_stripe(&base, 1);
  return 1u;
}

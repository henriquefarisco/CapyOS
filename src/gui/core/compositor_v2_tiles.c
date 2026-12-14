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

static void compose_rect_sse2(uint32_t *dst, const uint32_t *src,
                              uint32_t stride_px, const struct gui_rect *area,
                              uint32_t fill_rgb, int use_src) {
  if (!dst || !area || area->width == 0u || area->height == 0u) return;
  for (uint32_t r = 0u; r < area->height; ++r) {
    size_t row_off =
        (size_t)(area->y + (int32_t)r) * stride_px + (size_t)area->x;
    uint32_t *d = dst + row_off;
    uint32_t c = 0u;
    if (use_src && src) {
      const uint32_t *s = src + row_off;
#if defined(__SSE2__) && !defined(__AVX2__)
      while (c + 4u <= area->width) {
        __m128i v = _mm_loadu_si128((const __m128i *)(s + c));
        _mm_storeu_si128((__m128i *)(d + c), v);
        c += 4u;
      }
#endif
      while (c < area->width) {
        d[c] = s[c];
        c++;
      }
    } else {
      uint32_t val = fill_rgb & 0x00FFFFFFu;
#if defined(__SSE2__) && !defined(__AVX2__)
      __m128i v = _mm_set1_epi32((int)val);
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
                    job->fill_rgb, job->use_src);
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
                            use_src);
        }
        cur_y += (int32_t)h;
      }

      /* BSP handles final stripe in parallel with APs. */
      struct gui_rect tail = {
          rect->x, cur_y, rect->width,
          (uint32_t)((rect->y + (int32_t)rect->height) - cur_y),
      };
      compose_rect_sse2(dst, src, stride_px, &tail, fill_rgb, use_src);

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

  compose_rect_sse2(dst, src, stride_px, rect, fill_rgb, use_src);
  return 1u;
}

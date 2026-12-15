#include "capyos/benchmark.h"
#include "capyos/container.h"
#include "capyos/sys.h"

static size_t append_str(char *out, size_t cap, size_t pos, const char *s) {
  if (!s) return pos;
  while (*s && pos + 1u < cap) {
    out[pos++] = *s++;
  }
  return pos;
}

static size_t append_u64(char *out, size_t cap, size_t pos, uint64_t v) {
  char tmp[24];
  size_t n = 0u;
  if (v == 0u) {
    if (pos + 1u < cap) out[pos++] = '0';
    return pos;
  }
  while (v > 0u && n < sizeof(tmp)) {
    tmp[n++] = (char)('0' + (v % 10u));
    v /= 10u;
  }
  while (n > 0u && pos + 1u < cap) {
    out[pos++] = tmp[--n];
  }
  return pos;
}

static size_t append_i64(char *out, size_t cap, size_t pos, int64_t v) {
  uint64_t mag;
  if (v < 0) {
    if (pos + 1u < cap) out[pos++] = '-';
    mag = (uint64_t)(-(v + 1)) + 1u;
  } else {
    mag = (uint64_t)v;
  }
  return append_u64(out, cap, pos, mag);
}

void capyos_bench_begin(struct capyos_bench_window *w) {
  size_t i;
  uint8_t *p = (uint8_t *)w;
  if (!w) return;
  for (i = 0u; i < sizeof(*w); ++i) p[i] = 0u;
  w->start_us = capy_clock_monotonic_us();
  w->min_frame_us = ~0ULL;
}

void capyos_bench_record_frame(struct capyos_bench_window *w,
                               uint64_t frame_us) {
  if (!w) return;
  w->frames++;
  w->total_frame_us += frame_us;
  if (frame_us < w->min_frame_us) w->min_frame_us = frame_us;
  if (frame_us > w->max_frame_us) w->max_frame_us = frame_us;
}

void capyos_bench_finish(struct capyos_bench_window *w) {
  struct capy_container_info_abi info;
  if (!w) return;
  w->end_us = capy_clock_monotonic_us();
  if (w->frames == 0u) w->min_frame_us = 0u;
  if (capy_container_self(&info) == 0) {
    w->container_id = info.id;
    w->container_tier = info.tier;
    w->rss_pages = info.rss_pages;
  }
}

size_t capyos_bench_format_line(const char *name,
                                const struct capyos_bench_window *w,
                                int64_t checksum, char *out, size_t cap) {
  uint64_t elapsed_us = 0u;
  uint64_t avg_us = 0u;
  size_t pos = 0u;
  if (!w || !out || cap == 0u) return 0u;
  if (w->end_us >= w->start_us) elapsed_us = w->end_us - w->start_us;
  if (w->frames > 0u) avg_us = w->total_frame_us / w->frames;
  pos = append_str(out, cap, pos, "[capy-bench] name=");
  pos = append_str(out, cap, pos, name ? name : "unnamed");
  pos = append_str(out, cap, pos, " frames=");
  pos = append_u64(out, cap, pos, w->frames);
  pos = append_str(out, cap, pos, " elapsed_us=");
  pos = append_u64(out, cap, pos, elapsed_us);
  pos = append_str(out, cap, pos, " avg_frame_us=");
  pos = append_u64(out, cap, pos, avg_us);
  pos = append_str(out, cap, pos, " max_frame_us=");
  pos = append_u64(out, cap, pos, w->max_frame_us);
  pos = append_str(out, cap, pos, " checksum=");
  pos = append_i64(out, cap, pos, checksum);
  pos = append_str(out, cap, pos, " container=");
  pos = append_u64(out, cap, pos, w->container_id);
  pos = append_str(out, cap, pos, " tier=");
  pos = append_u64(out, cap, pos, w->container_tier);
  pos = append_str(out, cap, pos, " rss_pages=");
  pos = append_u64(out, cap, pos, w->rss_pages);
  pos = append_str(out, cap, pos, "\n");
  out[pos < cap ? pos : cap - 1u] = '\0';
  return pos;
}

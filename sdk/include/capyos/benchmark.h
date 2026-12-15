#ifndef CAPYOS_SDK_BENCHMARK_H
#define CAPYOS_SDK_BENCHMARK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct capyos_bench_window {
  uint64_t start_us;
  uint64_t end_us;
  uint64_t total_frame_us;
  uint64_t min_frame_us;
  uint64_t max_frame_us;
  uint32_t frames;
  uint32_t container_id;
  uint32_t container_tier;
  uint64_t rss_pages;
};

void capyos_bench_begin(struct capyos_bench_window *w);
void capyos_bench_record_frame(struct capyos_bench_window *w,
                               uint64_t frame_us);
void capyos_bench_finish(struct capyos_bench_window *w);
size_t capyos_bench_format_line(const char *name,
                                const struct capyos_bench_window *w,
                                int64_t checksum, char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* CAPYOS_SDK_BENCHMARK_H */

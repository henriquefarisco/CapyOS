#include "capyos/capyos.h"

static size_t str_len(const char *s) {
  size_t n = 0u;
  while (s && s[n]) n++;
  return n;
}

int main(int rank) {
  (void)rank;
  static uint32_t fb[32u * 32u];
  struct capyos_surface surf = {fb, 32u, 32u};
  struct capyos_bench_window win;
  char line[192];
  size_t n;

  capyos_bench_begin(&win);
  capyos_surface_clear(&surf, 0xFF0A3D45u);
  capyos_surface_draw_rounded_rect(&surf, 2, 2, 28, 28, 6, 0xFF006B60u, 220u);
  capyos_surface_draw_text_8x8(&surf, 4, 12, "OK", 0xFFF6FAF8u);
  capyos_bench_record_frame(&win, 420u);
  capyos_bench_finish(&win);

  capy_write(1, "CapyOS Native SDK v1 hello\n",
             str_len("CapyOS Native SDK v1 hello\n"));
  n = capyos_bench_format_line("native-hello", &win, (int64_t)fb[16u * 32u + 16u],
                               line, sizeof(line));
  if (n > 0u) capy_write(1, line, n);
  return fb[0] != 0u ? 0 : 1;
}

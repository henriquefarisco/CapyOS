#include <capylibc/capy_gfx.h>
#include <capylibc/capylibc.h>
#include <stdint.h>

static volatile uint64_t g_sink;

static int mode_cpu_burn(void) {
  uint64_t x = 0x123456789ABCDEF0ULL;
  uint64_t iter = 0u;
  for (;;) {
    for (unsigned i = 0; i < 65536u; ++i) {
      x = x * 6364136223846793005ULL + 1442695040888963407ULL + i;
    }
    g_sink = x;
    if ((++iter & 0x3Fu) == 0u) {
      (void)capy_getpid();
    }
  }
}

static int mode_ram_bomb(void) {
  const size_t chunk = 1024u * 1024u;
  for (uint64_t round = 0u; round < 64u; ++round) {
    uint8_t *p = (uint8_t *)capy_mmap(
        NULL, chunk, CAPY_PROT_READ | CAPY_PROT_WRITE, 0u);
    if (p == (uint8_t *)(intptr_t)-1 || p == NULL) {
      /* Quota denied cleanly; wait briefly or exit as OOM-contained. */
      capy_exit(137);
    }
    for (size_t off = 0u; off < chunk; off += 4096u) {
      p[off] = (uint8_t)(round + off);
      g_sink = p[off];
    }
  }
  capy_exit(137);
}

static int mode_hung_window(void) {
  int h = capy_window_create("StressHung", 220u, 140u);
  if (h <= 0) capy_exit(2);
  for (unsigned i = 0u; i < 16u; ++i) {
    uint32_t color = (i & 1u) ? 0x00CC4444u : 0x004466CCu;
    (void)capy_surface_fill(h, 0u, 0u, 220u, 140u, color);
    (void)capy_window_present(h);
  }
  /* Intentionally stop calling SYS_WINDOW_POLL_EVENT and SYS_WINDOW_PRESENT
   * while spinning so the Heartbeat Watchdog flags [HUNG] UNRESPONSIVE. */
  return mode_cpu_burn();
}

int main(int mode) {
  if (mode == 2) return mode_ram_bomb();
  if (mode == 3) return mode_hung_window();
  return mode_cpu_burn();
}

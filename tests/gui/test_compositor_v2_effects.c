#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "capy_display_list.h"
#include "gui/capyui_display_adapter.h"
#include "gui/compositor.h"
#include "gui/compositor_v2.h"
#include "gui/font.h"
#include "kernel/scheduler.h"

/* Host stubs required by compositor.c under UNIT_TEST. */
void scheduler_preempt_disable(void) {}
void scheduler_preempt_enable(void) {}
void *kalloc(size_t size) { return calloc(1u, size ? size : 1u); }
void kfree(void *ptr) { free(ptr); }

static uint8_t chan_r(uint32_t c) { return (uint8_t)((c >> 16) & 0xFFu); }
static uint8_t chan_g(uint32_t c) { return (uint8_t)((c >> 8) & 0xFFu); }
static uint8_t chan_b(uint32_t c) { return (uint8_t)(c & 0xFFu); }

static void test_linear_alpha(void) {
  uint32_t mid = comp2_blend_over_argb(0x00000000u, 0x00FFFFFFu, 128u);
  assert(chan_r(mid) >= 186u && chan_r(mid) <= 190u);
  assert(chan_r(mid) == chan_g(mid) && chan_g(mid) == chan_b(mid));

  uint32_t zero = comp2_blend_over_argb(0x00123456u, 0x00ABCDEFu, 0u);
  assert(zero == 0x00123456u);

  uint32_t full = comp2_blend_over_argb(0x00123456u, 0x00ABCDEFu, 255u);
  assert(full == 0x00ABCDEFu);

  uint32_t rb = comp2_blend_over_argb(0x000000FFu, 0x00FF0000u, 128u);
  assert(chan_r(rb) >= 184u && chan_r(rb) <= 192u);
  assert(chan_g(rb) == 0u);
  assert(chan_b(rb) >= 184u && chan_b(rb) <= 192u);
  printf("  [ok] linear_alpha (50%% white->%u, red+blue->%u,%u,%u)\n",
         chan_r(mid), chan_r(rb), chan_g(rb), chan_b(rb));
}

static void test_sdf_rounded_rect_and_shadow(void) {
  uint32_t pixels[96 * 96];
  memset(pixels, 0, sizeof(pixels));
  struct gui_surface surf = {pixels, 96u, 96u, 96u * 4u};
  struct gui_rect r = {16, 16, 64u, 64u};

  comp2_draw_shadow(&surf, NULL, &r, 12u, 4, 10u, 0x00081D28u, 64u);
  comp2_fill_rounded_rect(&surf, NULL, &r, 12u, 0x00F6FAF8u, 255u);
  comp2_stroke_rounded_rect(&surf, NULL, &r, 12u, 1u, 0x00006B60u, 220u);

  /* Corner exterior at (16,16) stays outside shape (shadow only, not fill). */
  assert(pixels[16 * 96 + 16] != 0x00F6FAF8u);
  /* Interior center is crisp paper fill. */
  assert(pixels[48 * 96 + 48] == 0x00F6FAF8u);
  printf("  [ok] sdf_rounded_rect_and_shadow\n");
}

static void test_blur_cache_and_partial_equivalence(void) {
  const uint32_t W = 256u, H = 160u;
  uint32_t *full_px = (uint32_t *)calloc(W * H, sizeof(uint32_t));
  uint32_t *part_px = (uint32_t *)calloc(W * H, sizeof(uint32_t));
  assert(full_px && part_px);

  for (uint32_t y = 0; y < H; ++y) {
    for (uint32_t x = 0; x < W; ++x) {
      uint32_t checker = (((x / 8u) + (y / 8u)) & 1u) ? 0x000876BDu : 0x00CEF2E2u;
      full_px[y * W + x] = checker;
      part_px[y * W + x] = checker;
    }
  }

  comp2_apply_theme_tokens("aguas-claro");
  comp2_blur_cache_invalidate_all();

  struct gui_surface sfull = {full_px, W, H, W * 4u};
  struct gui_surface spart = {part_px, W, H, W * 4u};
  struct gui_rect panel = {24, 24, 180u, 96u};
  struct gui_rect p1 = {24, 24, 90u, 96u};
  struct gui_rect p2 = {114, 24, 90u, 96u};

  comp2_backdrop_blur_region(&sfull, NULL, &panel, 12u, 0x00F6FAF8u, 214u,
                             0x00C6DDD7u, 200u, 14u);
  struct compositor_v2_metrics m_before;
  comp2_metrics_get(&m_before);

  /* Same scene generation: partial tiles p1+p2 must match full redraw pixel-for-pixel. */
  comp2_backdrop_blur_region(&spart, &p1, &panel, 12u, 0x00F6FAF8u, 214u,
                             0x00C6DDD7u, 200u, 14u);
  comp2_backdrop_blur_region(&spart, &p2, &panel, 12u, 0x00F6FAF8u, 214u,
                             0x00C6DDD7u, 200u, 14u);

  struct compositor_v2_metrics m_after;
  comp2_metrics_get(&m_after);
  assert(m_after.blur_cache_hits >= m_before.blur_cache_hits + 2u);
  assert(memcmp(full_px, part_px, W * H * sizeof(uint32_t)) == 0);

  /* Reduce transparency renders opaque solid card matching border/fill. */
  comp2_set_visual_prefs(0u, CAPY_WALLPAPER_IGARAPE, 1u, 0u, 0u, 0u, 100u);
  comp2_backdrop_blur_region(&sfull, NULL, &panel, 12u, 0x00F6FAF8u, 214u,
                             0x00C6DDD7u, 200u, 14u);
  assert(full_px[72 * W + 110] == 0x00F6FAF8u);

  free(full_px);
  free(part_px);
  comp2_blur_cache_invalidate_all();
  printf("  [ok] blur_cache_and_partial_equivalence (A6 exact match)\n");
}

static void test_assets_fonts_and_cursors(void) {
  assert(comp2_font_available() == 1);
  uint32_t w1 = comp2_measure_text(CAPY_FONT_BODY, "Configurações");
  uint32_t w2 = comp2_measure_text(CAPY_FONT_HEADING, "Forçar encerramento");
  uint32_t w3 = comp2_measure_text(CAPY_FONT_TITLE, "Próxima música • Águas");
  assert(w1 > 40u && w2 > 80u && w3 > 100u);

  uint32_t cw = 0u, ch = 0u;
  int32_t hx = 0, hy = 0;
  const uint8_t *cpix = NULL;
  assert(comp2_cursor_sample(COMP_CURSOR_ARROW, &cw, &ch, &hx, &hy, &cpix) == 1);
  assert(cw == 32u && ch == 32u && hx == 9 && hy == 5 && cpix != NULL);
  assert(comp2_cursor_sample(COMP_CURSOR_HAND, &cw, &ch, &hx, &hy, &cpix) == 1);
  assert(hx == 9 && hy == 6);

  /* Test cursor rendering with negative origin & right/bottom edge clipping (A7). */
  uint32_t *fb = (uint32_t *)calloc(800u * 600u, sizeof(uint32_t));
  assert(fb);
  compositor_init(fb, 800u, 600u, 800u * 4u);
  compositor_render();
  uint32_t corner_before = fb[0];
  compositor_render_cursor(0, 0); /* Origin = (-9, -5): negative clipping test */
  compositor_render_cursor(799, 599); /* Bottom-right edge clipping test */
  compositor_render_cursor(200, 200);
  /* Origin (0,0) must have been cleanly restored to pre-cursor background. */
  assert(fb[0] == corner_before);

  /* Render icons & app plaques + Noto Sans onto a surface and verify non-empty output. */
  struct gui_surface s = {fb, 800u, 600u, 800u * 4u};
  comp2_draw_icon(&s, NULL, 40, 40, 20u, CAPY_ICON_CAPYBARA, 0x00102F31u, 255u);
  comp2_draw_app_plaque(&s, NULL, 80, 40, 52u, CAPY_PLAQUE_FILES, 255u);
  comp2_draw_text(&s, NULL, 150, 50, CAPY_FONT_TITLE, "Águas do Brasil",
                  0x00102F31u, 255u);
  assert(fb[66 * 800u + 106] != 0u);

  compositor_shutdown();
  free(fb);
  printf("  [ok] assets_fonts_and_cursors (w1=%u, w2=%u, w3=%u, A7 clip ok)\n",
         w1, w2, w3);
}

static void test_adapter_capabilities_and_plugin_ops(void) {
  uint32_t caps = capyui_display_adapter_capabilities();
  assert((caps & CAPY_COMP_CAP_LINEAR_ALPHA) != 0u);
  assert((caps & CAPY_COMP_CAP_SDF_ROUNDED_RECT) != 0u);
  assert((caps & CAPY_COMP_CAP_PROPORTIONAL_FONT) != 0u);

  uint32_t px[128 * 128];
  memset(px, 0, sizeof(px));
  struct gui_surface surf = {px, 128u, 128u, 128u * 4u};

  struct capy_dl_cmd cmds[4];
  char text_buf[64] = "CapyOS";
  struct capy_display_list dl;
  capy_display_list_init(&dl, cmds, 4u, text_buf, sizeof(text_buf));
  memset(cmds, 0, sizeof(cmds));

  /* Valid plugin rounded rect */
  cmds[0].op = CAPY_DL_PLUGIN_OP;
  cmds[0].image_id = CAPY_DL_PLUGIN_ROUNDED_RECT;
  cmds[0].rect = (struct capy_ui_rect){8, 8, 64u, 40u};
  cmds[0].color = 0x00006B60u;
  cmds[0].font_id = 10u;
  cmds[0].font_size = 255u;

  /* Valid CC0 icon ref */
  cmds[1].op = CAPY_DL_IMAGE_REF;
  cmds[1].image_id = CAPY_ICON_FOLDER;
  cmds[1].rect = (struct capy_ui_rect){16, 16, 20u, 20u};
  cmds[1].color = 0x00FFFFFFu;

  /* Unknown plugin op MUST increment unsupported_ops (never silent drop) */
  cmds[2].op = CAPY_DL_PLUGIN_OP;
  cmds[2].image_id = 0x99999999u;
  cmds[2].rect = (struct capy_ui_rect){0, 0, 10u, 10u};
  dl.count = 3u;

  struct capyui_display_adapter_stats stats;
  int rc = capyui_display_adapter_render(&dl, &surf, NULL, &stats);
  assert(rc == CAPYUI_DISPLAY_ADAPTER_OK);
  assert(stats.commands_seen == 3u);
  assert(stats.commands_rendered == 2u);
  assert(stats.unsupported_ops == 1u);
  assert(px[28 * 128u + 40] == 0x00006B60u);
  printf("  [ok] adapter_capabilities_and_plugin_ops (unsupported=%u)\n",
         stats.unsupported_ops);
}

int main(void) {
  printf("[test_compositor_v2_effects] starting...\n");
  comp2_apply_theme_tokens("aguas-claro");
  comp2_font_init();
  comp2_assets_init();
  test_linear_alpha();
  test_sdf_rounded_rect_and_shadow();
  test_blur_cache_and_partial_equivalence();
  test_assets_fonts_and_cursors();
  test_adapter_capabilities_and_plugin_ops();
  printf("[test_compositor_v2_effects] ALL PASSED\n");
  return 0;
}

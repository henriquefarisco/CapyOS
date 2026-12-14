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

static uint32_t count_ink_pixels(const uint32_t *px, uint32_t w, uint32_t h,
                                 uint32_t y0, uint32_t y1) {
  uint32_t hits = 0u;
  for (uint32_t y = y0; y < y1 && y < h; ++y) {
    for (uint32_t x = 0u; x < w; ++x) {
      if (px[y * w + x] != 0u) hits++;
    }
  }
  return hits;
}

static void test_vector_icons_and_fonts_v2(void) {
  uint32_t *buf = (uint32_t *)calloc(96u * 96u, sizeof(uint32_t));
  assert(buf != NULL);
  struct gui_surface surf = {buf, 96u, 96u, 96u * 4u};

  static const uint16_t test_icons[] = {
      CAPY_ICON_CAPYBARA, CAPY_ICON_HOME, CAPY_ICON_VIDEO,
      CAPY_ICON_SHIELD, CAPY_ICON_PLUS};
  static const uint32_t test_sizes[] = {12u, 24u, 48u, 72u};
  for (size_t i = 0u; i < 5u; ++i) {
    uint32_t prev_hits = 0u;
    for (size_t s = 0u; s < 4u; ++s) {
      memset(buf, 0, 96u * 96u * sizeof(uint32_t));
      comp2_draw_icon(&surf, NULL, 8, 8, test_sizes[s], test_icons[i],
                      0x00FFFFFFu, 255u);
      uint32_t hits = count_ink_pixels(buf, 96u, 96u, 0u, 96u);
      assert(hits > 0u);
      assert(hits > prev_hits);
      prev_hits = hits;
    }
  }

  /* Verify CPYF v2 accented Portuguese caps sit cleanly within [y, y + lh). */
  uint32_t *tbuf = (uint32_t *)calloc(320u * 64u, sizeof(uint32_t));
  assert(tbuf != NULL);
  struct gui_surface tsurf = {tbuf, 320u, 64u, 320u * 4u};
  uint32_t lh = comp2_text_line_height(CAPY_FONT_HEADING);
  uint32_t tw =
      comp2_measure_text(CAPY_FONT_HEADING, "Águas • Configurações • ÇÕÃ");
  assert(tw > 100u && lh >= 14u);
  comp2_draw_text(&tsurf, NULL, 8, 12, CAPY_FONT_HEADING,
                  "Águas • ÇÕÃ • ÉÍÓÚ", 0x00FFFFFFu, 255u);
  assert(count_ink_pixels(tbuf, 320u, 64u, 0u, 12u) == 0u);
  assert(count_ink_pixels(tbuf, 320u, 64u, 12u, 12u + lh) > 50u);
  assert(count_ink_pixels(tbuf, 320u, 64u, 12u + lh, 64u) == 0u);

  uint32_t cw = 0u, ch = 0u;
  int32_t hx = 0, hy = 0;
  const uint8_t *cpix = NULL;
  uint8_t bpp = 0u;
  assert(comp2_cursor_sample_ex(COMP_CURSOR_ARROW, &cw, &ch, &hx, &hy, &cpix,
                                &bpp) == 1);
  assert(cw == 32u && ch == 32u && bpp == 2u && cpix != NULL);

  free(tbuf);
  free(buf);
  printf("  [ok] vector_icons_and_fonts_v2 (tw=%u, lh=%u, bpp=%u)\n", tw, lh,
         bpp);
}

static void test_orthogonal_themes_gradients_and_resize(void) {
  comp2_set_visual_prefs(0x002B6CB0u, CAPY_WALLPAPER_BURITI, 0u, 0u, 0u,
                         CAPY_SHELL_AGUAS, 100u);
  comp2_set_dark_mode(1);
  assert(comp2_theme()->dark_mode == 1u);
  assert(comp2_theme()->wallpaper_id == CAPY_WALLPAPER_BURITI);
  assert(comp2_theme()->accent == 0x002B6CB0u);

  comp2_set_dark_mode(0);
  assert(comp2_theme()->dark_mode == 0u);
  assert(comp2_theme()->wallpaper_id == CAPY_WALLPAPER_BURITI);
  assert(comp2_theme()->accent == 0x002B6CB0u);

  uint32_t px[64 * 64];
  memset(px, 0, sizeof(px));
  struct gui_surface surf = {px, 64u, 64u, 64u * 4u};
  struct gui_rect box = {4, 4, 56u, 56u};
  comp2_fill_rounded_rect_vgrad(&surf, NULL, &box, 10u, 0x00FFFFFFu,
                                0x00102030u, 255u);
  assert((px[10 * 64u + 32] & 0xFFu) > (px[52 * 64u + 32] & 0xFFu));

  uint32_t *fb1 = (uint32_t *)calloc(1280u * 720u, sizeof(uint32_t));
  uint32_t *fb2 = (uint32_t *)calloc(800u * 600u, sizeof(uint32_t));
  assert(fb1 && fb2);
  compositor_init(fb1, 1280u, 720u, 1280u * 4u);
  struct gui_window *w =
      compositor_create_window("Janela", 1100, 600, 300u, 200u);
  assert(w != NULL);
  assert(compositor_resize_display(fb2, 800u, 600u, 800u * 4u) == 0);
  assert(w->frame.x + (int32_t)w->frame.width <= 800);
  assert(w->frame.y + (int32_t)w->frame.height <= 600);
  compositor_shutdown();
  free(fb2);
  free(fb1);
  comp2_set_visual_prefs(0x00006B60u, CAPY_WALLPAPER_IGARAPE, 0u, 0u, 0u,
                         CAPY_SHELL_AGUAS, 100u);
  printf("  [ok] orthogonal_themes_gradients_and_resize\n");
}

static void test_animations_60fps(void) {
  assert(comp2_anim_ease_out_q10(0u) == 0u);
  assert(comp2_anim_ease_out_q10(512u) == 896u);
  assert(comp2_anim_ease_out_q10(1024u) == 1024u);

  uint32_t *fb = (uint32_t *)calloc(800u * 600u, sizeof(uint32_t));
  assert(fb != NULL);
  compositor_init(fb, 800u, 600u, 800u * 4u);
  compositor_apply_theme("aguas-claro", 800u, 600u);
  comp2_anim_set_enabled_for_test(1);

  struct gui_window *w = compositor_create_window("Anim", 120, 120, 240u, 180u);
  assert(w != NULL);
  compositor_show_window(w->id);
  assert(comp2_anim_has_active() == 1);
  compositor_render();
  comp2_anim_advance_test_us(170000ULL);
  compositor_render();
  assert(comp2_anim_has_active() == 0);

  compositor_minimize_window(w->id);
  assert(comp2_anim_has_active() == 1);
  compositor_render();
  comp2_anim_advance_test_us(160000ULL);
  compositor_render();
  assert(comp2_anim_has_active() == 0);

  compositor_show_window(w->id);
  comp2_anim_advance_test_us(170000ULL);
  compositor_render();
  compositor_destroy_window(w->id);
  assert(comp2_anim_has_active() == 1);
  compositor_render();
  comp2_anim_advance_test_us(160000ULL);
  compositor_render();
  assert(comp2_anim_has_active() == 0);

  compositor_set_active_workspace(1u);
  assert(comp2_anim_has_active() == 1);
  assert(comp2_anim_workspace_offset_x() > 0);
  comp2_anim_advance_test_us(230000ULL);
  assert(comp2_anim_workspace_offset_x() == 0);
  assert(comp2_anim_has_active() == 0);

  comp2_set_visual_prefs(0u, CAPY_WALLPAPER_IGARAPE, 0u, 1u, 0u,
                         CAPY_SHELL_AGUAS, 100u);
  compositor_set_active_workspace(0u);
  assert(comp2_anim_has_active() == 0);

  comp2_anim_set_enabled_for_test(0);
  compositor_shutdown();
  free(fb);
  comp2_set_visual_prefs(0u, CAPY_WALLPAPER_IGARAPE, 0u, 0u, 0u,
                         CAPY_SHELL_AGUAS, 100u);
  printf("  [ok] animations_60fps\n");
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
  test_vector_icons_and_fonts_v2();
  test_orthogonal_themes_gradients_and_resize();
  test_animations_60fps();
  printf("[test_compositor_v2_effects] ALL PASSED\n");
  return 0;
}

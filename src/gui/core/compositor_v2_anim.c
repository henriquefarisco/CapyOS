#include "gui/core/internal/compositor_v2_internal.h"
#ifndef UNIT_TEST
#include "arch/x86_64/timebase.h"
#endif

#if defined(__SSE2__) && !defined(__AVX2__)
#include <emmintrin.h>
#endif

#define ANIM_OPEN_US        160000ULL
#define ANIM_GHOST_US       150000ULL
#define ANIM_WS_SLIDE_US    220000ULL
#define ANIM_FRAME_PACE_US  15000ULL
#define ANIM_OPEN_SLOTS     8u
#define ANIM_GHOST_SLOTS    1u
#define ANIM_GHOST_MAX_W    160u
#define ANIM_GHOST_MAX_H    120u

enum anim_ghost_kind {
  ANIM_GHOST_CLOSE = 0,
  ANIM_GHOST_MINIMIZE = 1
};

struct anim_open_entry {
  uint32_t win_id;
  uint64_t start_us;
  uint8_t active;
};

struct anim_ghost_entry {
  uint8_t active;
  uint8_t kind;
  int32_t src_x;
  int32_t src_y;
  uint32_t src_w;
  uint32_t src_h;
  uint32_t cap_w;
  uint32_t cap_h;
  uint64_t start_us;
  uint32_t pixels[ANIM_GHOST_MAX_W * ANIM_GHOST_MAX_H];
};

struct anim_ws_entry {
  uint8_t active;
  int8_t dir;
  uint64_t start_us;
};

static struct anim_open_entry g_open_anims[ANIM_OPEN_SLOTS];
static struct anim_ghost_entry g_ghosts[ANIM_GHOST_SLOTS];
static struct anim_ws_entry g_ws_anim;
static uint64_t g_last_step_us = 0u;
static uint8_t g_anim_settle_pending = 0u;
static uint32_t g_press_win_id = 0u;
static int g_press_btn = -1;
#ifdef UNIT_TEST
static int g_test_anim_enabled = 0;
static uint64_t g_test_now_us = 1000000ULL;
#endif

static uint64_t anim_clock_us(void) {
#ifdef UNIT_TEST
  return g_test_now_us;
#else
  return x64_timebase_now_us();
#endif
}

static int anim_is_enabled(void) {
  const struct gui_theme_v2 *t2 = comp2_theme();
  if (t2->reduce_motion || t2->max_performance) return 0;
#ifdef UNIT_TEST
  return g_test_anim_enabled ? 1 : 0;
#else
  return (comp_width >= 640u && t2->shell_mode != CAPY_SHELL_CLASSIC) ? 1 : 0;
#endif
}

uint32_t comp2_anim_ease_out_q10(uint32_t t_q10) {
  if (t_q10 == 0u) return 0u;
  if (t_q10 >= 1024u) return 1024u;
  uint32_t inv = 1024u - t_q10;
  uint64_t inv3 = ((uint64_t)inv * (uint64_t)inv * (uint64_t)inv) >> 20;
  return (inv3 >= 1024ULL) ? 0u : (uint32_t)(1024ULL - inv3);
}

void comp2_set_titlebar_press(uint32_t win_id, int btn_idx) {
  g_press_win_id = win_id;
  g_press_btn = btn_idx;
}

void comp2_anim_set_enabled_for_test(int enabled) {
#ifdef UNIT_TEST
  g_test_anim_enabled = enabled ? 1 : 0;
#else
  (void)enabled;
#endif
}

void comp2_anim_advance_test_us(uint64_t delta_us) {
#ifdef UNIT_TEST
  g_test_now_us += delta_us;
  comp2_anim_step(g_test_now_us);
#else
  (void)delta_us;
#endif
}

void comp2_anim_reset(void) {
  for (uint32_t i = 0u; i < ANIM_OPEN_SLOTS; ++i) {
    g_open_anims[i].active = 0u;
    g_open_anims[i].win_id = 0u;
    g_open_anims[i].start_us = 0u;
  }
  for (uint32_t i = 0u; i < ANIM_GHOST_SLOTS; ++i) {
    g_ghosts[i].active = 0u;
  }
  g_ws_anim.active = 0u;
  g_ws_anim.dir = 0;
  g_ws_anim.start_us = 0u;
  g_last_step_us = 0u;
  g_anim_settle_pending = 0u;
  g_press_win_id = 0u;
  g_press_btn = -1;
}

void comp2_anim_step(uint64_t now_us) {
  g_anim_settle_pending = 0u;
  if (now_us == 0u) now_us = anim_clock_us();
  if (!anim_is_enabled()) {
    for (uint32_t i = 0u; i < ANIM_OPEN_SLOTS; ++i) g_open_anims[i].active = 0u;
    for (uint32_t i = 0u; i < ANIM_GHOST_SLOTS; ++i) g_ghosts[i].active = 0u;
    g_ws_anim.active = 0u;
    g_last_step_us = 0u;
    return;
  }
  int any = 0;
  int expired = 0;
  for (uint32_t i = 0u; i < ANIM_OPEN_SLOTS; ++i) {
    if (!g_open_anims[i].active) continue;
    if (now_us >= g_open_anims[i].start_us + ANIM_OPEN_US ||
        !comp_find_window(g_open_anims[i].win_id)) {
      g_open_anims[i].active = 0u;
      expired = 1;
    } else {
      any = 1;
    }
  }
  for (uint32_t i = 0u; i < ANIM_GHOST_SLOTS; ++i) {
    if (!g_ghosts[i].active) continue;
    if (now_us >= g_ghosts[i].start_us + ANIM_GHOST_US) {
      g_ghosts[i].active = 0u;
      expired = 1;
    } else {
      any = 1;
    }
  }
  if (g_ws_anim.active) {
    if (now_us >= g_ws_anim.start_us + ANIM_WS_SLIDE_US) {
      g_ws_anim.active = 0u;
      expired = 1;
    } else {
      any = 1;
    }
  }
  if (expired) comp_request_scene_redraw();
  g_last_step_us = any ? now_us : 0u;
}

int comp2_anim_has_active(void) {
  if (!anim_is_enabled()) return 0;
  uint64_t now = anim_clock_us();
  int any = 0;
  int expired = 0;
  for (uint32_t i = 0u; i < ANIM_OPEN_SLOTS; ++i) {
    if (!g_open_anims[i].active) continue;
    if (now >= g_open_anims[i].start_us + ANIM_OPEN_US ||
        !comp_find_window(g_open_anims[i].win_id)) {
      g_open_anims[i].active = 0u;
      expired = 1;
    } else {
      any = 1;
    }
  }
  for (uint32_t i = 0u; i < ANIM_GHOST_SLOTS; ++i) {
    if (!g_ghosts[i].active) continue;
    if (now >= g_ghosts[i].start_us + ANIM_GHOST_US) {
      g_ghosts[i].active = 0u;
      expired = 1;
    } else {
      any = 1;
    }
  }
  if (g_ws_anim.active) {
    if (now >= g_ws_anim.start_us + ANIM_WS_SLIDE_US) {
      g_ws_anim.active = 0u;
      expired = 1;
    } else {
      any = 1;
    }
  }
  if (expired) {
    g_anim_settle_pending = 1u;
    comp_request_scene_redraw();
  }
  return any;
}

int comp2_anim_needs_frame(void) {
  if (!comp2_anim_has_active()) return g_anim_settle_pending ? 1 : 0;
#ifndef UNIT_TEST
  uint64_t now = anim_clock_us();
  if (g_last_step_us != 0u && now - g_last_step_us < ANIM_FRAME_PACE_US) {
    return 0;
  }
#endif
  return 1;
}

void comp2_anim_start_open(uint32_t win_id) {
  if (!anim_is_enabled() || win_id == 0u) return;
  uint32_t slot = 0u;
  for (uint32_t i = 0u; i < ANIM_OPEN_SLOTS; ++i) {
    if (g_open_anims[i].win_id == win_id || !g_open_anims[i].active) {
      slot = i;
      break;
    }
  }
  g_open_anims[slot].win_id = win_id;
  g_open_anims[slot].start_us = anim_clock_us();
  g_open_anims[slot].active = 1u;
  g_last_step_us = 0u;
}

static void capture_window_ghost(const struct gui_window *win, uint8_t kind) {
  if (!anim_is_enabled() || !win || !win->decorated || !win->visible ||
      !win->surface.pixels || win->frame.width < 16u || win->frame.height < 16u) {
    return;
  }
  uint32_t th = comp_window_title_height();
  uint32_t total_w = win->frame.width;
  uint32_t total_h = win->frame.height + th;
  uint32_t slot = 0u;
  struct anim_ghost_entry *g = &g_ghosts[slot];

  uint32_t cw = total_w < ANIM_GHOST_MAX_W ? total_w : ANIM_GHOST_MAX_W;
  uint32_t ch = total_h < ANIM_GHOST_MAX_H ? total_h : ANIM_GHOST_MAX_H;
  g->src_x = win->frame.x;
  g->src_y = win->frame.y - (int32_t)th;
  g->src_w = total_w;
  g->src_h = total_h;
  g->cap_w = cw;
  g->cap_h = ch;
  g->kind = kind;
  g->start_us = anim_clock_us();
  g->active = 1u;
  g_last_step_us = 0u;

  uint32_t hdr_col = comp2_theme()->panel_bg;
  uint32_t sw = win->surface.width;
  uint32_t gx_step_q16 = (total_w << 16) / cw;
  uint32_t gy_step_q16 = (total_h << 16) / ch;
  uint32_t sy_q16 = 0u;
  for (uint32_t y = 0u; y < ch; ++y) {
    uint32_t sy = sy_q16 >> 16;
    sy_q16 += gy_step_q16;
    if (sy >= total_h) sy = total_h - 1u;
    uint32_t sx_q16 = 0u;
    uint32_t *drow = &g->pixels[(size_t)y * cw];
    if (sy < th) {
      for (uint32_t x = 0u; x < cw; ++x) drow[x] = hdr_col;
    } else {
      uint32_t by = sy - th;
      if (by >= win->surface.height) by = win->surface.height - 1u;
      const uint32_t *srow = win->surface.pixels + (size_t)by * sw;
      for (uint32_t x = 0u; x < cw; ++x) {
        uint32_t sx = sx_q16 >> 16;
        sx_q16 += gx_step_q16;
        if (sx >= sw) sx = sw - 1u;
        drow[x] = srow[sx];
      }
    }
  }
}

void comp2_anim_start_close(const struct gui_window *win) {
  capture_window_ghost(win, ANIM_GHOST_CLOSE);
}

void comp2_anim_start_minimize(const struct gui_window *win) {
  capture_window_ghost(win, ANIM_GHOST_MINIMIZE);
}

void comp2_anim_start_workspace_slide(uint8_t old_ws, uint8_t new_ws) {
  if (!anim_is_enabled() || old_ws == new_ws) return;
  g_ws_anim.dir = (new_ws > old_ws) ? 1 : -1;
  g_ws_anim.start_us = anim_clock_us();
  g_ws_anim.active = 1u;
  g_last_step_us = 0u;
}

int32_t comp2_anim_workspace_offset_x(void) {
  if (!g_ws_anim.active || !anim_is_enabled()) return 0;
  uint64_t now = anim_clock_us();
  if (now >= g_ws_anim.start_us + ANIM_WS_SLIDE_US) return 0;
  uint32_t t_q10 =
      (uint32_t)(((now - g_ws_anim.start_us) * 1024ULL) / ANIM_WS_SLIDE_US);
  uint32_t ease = comp2_anim_ease_out_q10(t_q10);
  int32_t span = (int32_t)(comp_width / 4u);
  return (int32_t)(((int64_t)g_ws_anim.dir * (int64_t)span *
                    (int64_t)(1024u - ease)) >>
                   10);
}

static const char *chrome_resolve_window_visual(const struct gui_window *win,
                                                uint16_t *out_icon,
                                                uint8_t *out_plaque,
                                                int *out_use_plaque,
                                                uint32_t *out_badge_rgb) {
  *out_icon = CAPY_ICON_APP_WINDOW;
  *out_plaque = CAPY_PLAQUE_FILES;
  *out_use_plaque = 0;
  *out_badge_rgb = 0u;
  if (!win) return "";
  if (win->gfx_owner_pid != 0u || comp_streq(win->title, "CapyBrowser") ||
      comp_streq(win->title, "Navegador Capy")) {
    *out_icon = CAPY_ICON_GLOBE;
    *out_plaque = CAPY_PLAQUE_BROWSER;
    return "Navegador Capy";
  }
  if (comp_streq(win->title, "Terminal")) {
    *out_plaque = CAPY_PLAQUE_TERMINAL;
    *out_use_plaque = 1;
    return "Terminal";
  }
  if (comp_streq(win->title, "File Manager")) {
    *out_plaque = CAPY_PLAQUE_FILES;
    *out_use_plaque = 1;
    return "Gerenciador de Arquivos";
  }
  if (comp_streq(win->title, "Text Editor")) {
    *out_icon = CAPY_ICON_FILE_TEXT;
    *out_plaque = CAPY_PLAQUE_EDITOR;
    *out_badge_rgb = 0x0024466Bu;
    return "Editor de Texto";
  }
  if (comp_streq(win->title, "Media Player")) {
    *out_icon = CAPY_ICON_MUSIC;
    *out_plaque = CAPY_PLAQUE_MEDIA;
    *out_badge_rgb = 0x00137C6Eu;
    return "Reprodutor de M\xc3\xad" "dia";
  }
  if (comp_streq(win->title, "Task Manager")) {
    *out_plaque = CAPY_PLAQUE_TASKS;
    *out_use_plaque = 1;
    return "Gerenciador de Tarefas";
  }
  if (comp_streq(win->title, "Settings")) {
    *out_icon = CAPY_ICON_SETTINGS;
    *out_plaque = CAPY_PLAQUE_SETTINGS;
    return "Configura\xc3\xa7\xc3\xb5" "es";
  }
  if (comp_streq(win->title, "Calculator")) {
    *out_icon = CAPY_ICON_CALCULATOR;
    *out_plaque = CAPY_PLAQUE_CALCULATOR;
    return "Calculadora";
  }
  if (comp_streq(win->title, "CapyAI")) {
    *out_icon = CAPY_ICON_CAPYBARA;
    *out_plaque = CAPY_PLAQUE_CAPYAI;
    return "CapyAI";
  }
  if (comp_streq(win->title, "Software Center")) {
    *out_plaque = CAPY_PLAQUE_SOFTWARE;
    *out_use_plaque = 1;
    return "Central de Programas";
  }
  return win->title;
}

void comp2_render_window_chrome(struct gui_window *win, struct gui_surface *dst,
                                const struct gui_rect *clip, uint32_t title_h) {
  uint32_t w = win->frame.width;
  uint32_t corner_r = win->corner_radius;
  if (corner_r != 0u &&
      (w < corner_r * 2u || title_h + win->frame.height < corner_r * 2u)) {
    corner_r = 0u;
  }
  const struct gui_theme_v2 *t2 = comp2_theme();
  int32_t origin_y = win->frame.y - (int32_t)title_h;
  uint16_t icon_id = CAPY_ICON_APP_WINDOW;
  uint8_t plaque_id = CAPY_PLAQUE_FILES;
  int use_plaque = 0;
  uint32_t badge_rgb = 0u;
  const char *display_title = chrome_resolve_window_visual(
      win, &icon_id, &plaque_id, &use_plaque, &badge_rgb);

  int is_terminal = comp_streq(win->title, "Terminal");
  int is_emerald_dark = comp_streq(win->title, "Calculator") ||
                        comp_streq(win->title, "CapyAI");
  int is_editor = comp_streq(win->title, "Text Editor");
  int is_capyai = comp_streq(win->title, "CapyAI");
  int is_dark_chrome =
      t2->dark_mode || is_editor || is_emerald_dark ||
      (win->glass_style == CAPY_GLASS_DARK && !is_terminal);

  struct gui_rect full_box = {win->frame.x, origin_y, w,
                              title_h + win->frame.height};
  struct gui_rect hdr_rect = {win->frame.x, origin_y, w, title_h + corner_r};
  struct gui_rect hdr_clip = {win->frame.x, origin_y, w, title_h};
  struct gui_rect eff_clip = hdr_clip;
  int have_clip = 1;
  if (clip) {
    int32_t x0 = hdr_clip.x > clip->x ? hdr_clip.x : clip->x;
    int32_t y0 = hdr_clip.y > clip->y ? hdr_clip.y : clip->y;
    int32_t x1 = (hdr_clip.x + (int32_t)hdr_clip.width) <
                         (clip->x + (int32_t)clip->width)
                     ? (hdr_clip.x + (int32_t)hdr_clip.width)
                     : (clip->x + (int32_t)clip->width);
    int32_t y1 = (hdr_clip.y + (int32_t)hdr_clip.height) <
                         (clip->y + (int32_t)clip->height)
                     ? (hdr_clip.y + (int32_t)hdr_clip.height)
                     : (clip->y + (int32_t)clip->height);
    if (x0 < x1 && y0 < y1) {
      eff_clip.x = x0;
      eff_clip.y = y0;
      eff_clip.width = (uint32_t)(x1 - x0);
      eff_clip.height = (uint32_t)(y1 - y0);
    } else {
      have_clip = 0;
    }
  }

  if (have_clip) {
    uint32_t glaze_rgb;
    uint8_t glaze_a;
    if (is_emerald_dark) {
      glaze_rgb = win->focused ? 0x00174B47u : 0x00113638u;
      glaze_a = 190u;
    } else if (is_editor) {
      glaze_rgb = win->focused ? 0x000D1720u : 0x000A131Bu;
      glaze_a = 200u;
    } else if (is_dark_chrome) {
      glaze_rgb = win->focused ? 0x00162334u : 0x00101A28u;
      glaze_a = 174u;
    } else if (is_terminal) {
      glaze_rgb = win->focused ? 0x00E4F1ECu : 0x00D8E8E3u;
      glaze_a = 160u;
    } else {
      glaze_rgb = win->focused ? 0x00F2FAF8u : 0x00E6F0EEu;
      glaze_a = 148u;
    }

    if (win->focused && !t2->reduce_transparency && !t2->max_performance &&
        g_metrics_v2.degradation_level < 2u) {
      uint32_t b_tint = 0u;
      uint8_t b_alpha = 198u;
      comp2_window_glass_backdrop_params(win, &b_tint, &b_alpha);
      comp2_backdrop_blur_region(dst, &eff_clip, &full_box, 12u, b_tint, b_alpha,
                                 0u, 0u, corner_r);
      comp2_fill_rounded_rect(dst, &eff_clip, &hdr_rect, corner_r, glaze_rgb,
                              glaze_a);
    } else if (!t2->reduce_transparency && !t2->max_performance &&
               g_metrics_v2.degradation_level < 2u) {
      comp2_fill_rounded_rect(dst, &eff_clip, &hdr_rect, corner_r, glaze_rgb,
                              232u);
    } else {
      comp2_fill_rounded_rect(dst, &eff_clip, &hdr_rect, corner_r, glaze_rgb,
                              255u);
    }
  }

  struct gui_rect sheen = {win->frame.x + (int32_t)corner_r, origin_y + 1,
                           w > corner_r * 2u ? (w - corner_r * 2u) : w, 1u};
  comp2_fill_rect_alpha(dst, clip, &sheen, 0x00FFFFFFu,
                        is_dark_chrome ? 48u : 135u);
  if (!is_capyai) {
    struct gui_rect sep = {win->frame.x + 1, win->frame.y - 1,
                           w > 2u ? w - 2u : 0u, 1u};
    comp2_fill_rect_alpha(dst, clip, &sep,
                          is_dark_chrome ? 0x00335264u : t2->border_subtle,
                          is_dark_chrome ? 150u : 180u);
  }

  uint32_t title_fg = is_dark_chrome
                          ? (win->focused ? 0x00EFFAF8u : 0x00A6C0CCu)
                          : (win->focused ? t2->text_primary : t2->text_secondary);
  int32_t tx = win->frame.x + 14;
  if (!is_capyai && w > 170u) {
    int32_t iy = origin_y + ((int32_t)title_h - 22) / 2;
    if (use_plaque) {
      comp2_draw_app_plaque(dst, clip, win->frame.x + 12, iy, 22u, plaque_id,
                            255u);
    } else if (badge_rgb != 0u) {
      struct gui_rect bdg = {win->frame.x + 12, iy, 22u, 22u};
      comp2_fill_rounded_rect(dst, clip, &bdg, 6u, badge_rgb, 255u);
      comp2_draw_icon(dst, clip, win->frame.x + 16, iy + 4, 14u, icon_id,
                      0x00FFFFFFu, 255u);
    } else {
      comp2_draw_icon(dst, clip, win->frame.x + 13, origin_y + ((int32_t)title_h - 18) / 2,
                      18u, icon_id, title_fg, 255u);
    }
    tx = win->frame.x + 42;
  }

  uint32_t max_tw = w > 164u ? (w - 164u) : 0u;
  uint32_t lh = comp2_text_line_height(CAPY_FONT_HEADING);
  int32_t ty = origin_y + ((int32_t)title_h - (int32_t)lh) / 2;
  if (!is_capyai && max_tw > 16u) {
    comp2_draw_text_ellipsized(dst, clip, tx, ty, max_tw, CAPY_FONT_HEADING,
                               display_title, title_fg, 255u);
  }

  /* Frosted control capsule for Terminal (image1) & Editor (image4). */
  if (is_terminal || is_editor) {
    int32_t bx0 = 0, by0 = 0, bs0 = 0, bx2 = 0, by2 = 0, bs2 = 0;
    comp_window_button_rect(win, 0, &bx0, &by0, &bs0);
    comp_window_button_rect(win, 2, &bx2, &by2, &bs2);
    if (bx0 > bx2 && bs0 > 0) {
      struct gui_rect cap = {bx2 - 6, by2 - 2,
                             (uint32_t)(bx0 + bs0 - bx2 + 12),
                             (uint32_t)(bs0 + 4)};
      comp2_fill_rounded_rect(dst, clip, &cap, cap.height / 2u,
                              is_dark_chrome ? 0x001D2E3Du : 0x00102A28u,
                              is_dark_chrome ? 150u : 28u);
      comp2_stroke_rounded_rect(dst, clip, &cap, cap.height / 2u, 1u,
                                is_dark_chrome ? 0x00648A9Cu : 0x00FFFFFFu,
                                is_dark_chrome ? 120u : 110u);
    }
  }

  struct gui_window *under =
      comp_cursor_valid ? compositor_window_at(comp_cursor_x, comp_cursor_y)
                        : NULL;
  for (int b = 0; b < 3; ++b) {
    int32_t bx = 0, by = 0, bs = 0;
    comp_window_button_rect(win, b, &bx, &by, &bs);
    int hovered = (under == win && comp_cursor_x >= bx &&
                   comp_cursor_x < bx + bs && comp_cursor_y >= by &&
                   comp_cursor_y < by + bs);
    int pressed = (g_press_win_id == win->id && g_press_btn == b);
    uint32_t icon_fg = title_fg;
    if (hovered || pressed) {
      struct gui_rect br = {bx, by, (uint32_t)bs, (uint32_t)bs};
      uint32_t pill =
          (b == 0) ? 0x00D9424Bu : (is_dark_chrome ? 0x002B4358u : 0x00D2E6E2u);
      if (pressed) pill = comp2_adjust_brightness(pill, 84u);
      comp2_fill_rounded_rect(dst, clip, &br, (uint32_t)bs / 2u, pill, 235u);
      if (b == 0) icon_fg = 0x00FFFFFFu;
    }
    int32_t cx = bx + bs / 2;
    int32_t cy = by + bs / 2;
    if (b == 0) {
      comp2_draw_line_aa(dst, clip, cx - 4, cy - 4, cx + 4, cy + 4, icon_fg,
                         255u);
      comp2_draw_line_aa(dst, clip, cx - 4, cy + 4, cx + 4, cy - 4, icon_fg,
                         255u);
    } else if (b == 1) {
      if (win->maximized) {
        struct gui_rect r1 = {cx - 3, cy - 5, 8u, 8u};
        struct gui_rect r2 = {cx - 5, cy - 3, 8u, 8u};
        comp2_stroke_rounded_rect(dst, clip, &r1, 2u, 1u, icon_fg, 255u);
        comp2_stroke_rounded_rect(dst, clip, &r2, 2u, 1u, icon_fg, 255u);
      } else {
        struct gui_rect mx = {cx - 5, cy - 5, 10u, 10u};
        comp2_stroke_rounded_rect(dst, clip, &mx, 2u, 1u, icon_fg, 255u);
      }
    } else {
      struct gui_rect mn = {cx - 5, cy, 10u, 2u};
      comp2_fill_rect_alpha(dst, clip, &mn, icon_fg, 255u);
    }
  }
}

static void blend_scaled_row(uint32_t *dline, const uint32_t *srow, uint32_t sw,
                             uint32_t x0_q16, uint32_t x_step_q16,
                             uint32_t count, uint32_t a) {
  uint32_t col = 0u;
  uint32_t sx_q16 = x0_q16;
  uint32_t inv = 256u - a;
#if defined(__SSE2__) && !defined(__AVX2__)
  if (a < 254u && count >= 4u) {
    __m128i v_zero = _mm_setzero_si128();
    __m128i v_a = _mm_set1_epi16((short)(uint16_t)a);
    __m128i v_inv = _mm_set1_epi16((short)(uint16_t)inv);
    __m128i v_mask = _mm_set1_epi32(0x00FFFFFF);
    for (; col + 4u <= count; col += 4u) {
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
  for (; col < count; ++col) {
    uint32_t sx = sx_q16 >> 16;
    sx_q16 += x_step_q16;
    if (sx >= sw) sx = sw - 1u;
    uint32_t sp = srow[sx];
    if (a >= 254u) {
      dline[col] = sp & 0x00FFFFFFu;
    } else {
      uint32_t d = dline[col];
      uint32_t rb =
          (((d & 0x00FF00FFu) * inv + (sp & 0x00FF00FFu) * a) >> 8) & 0x00FF00FFu;
      uint32_t g =
          ((((d >> 8) & 0xFFu) * inv + ((sp >> 8) & 0xFFu) * a) >> 8) & 0xFFu;
      dline[col] = rb | (g << 8);
    }
  }
}

static void blit_scaled_window(const struct gui_window *win, uint32_t *buf,
                               uint32_t buf_stride, const struct gui_rect *clip,
                               int32_t dst_x, int32_t dst_y, uint32_t dst_w,
                               uint32_t dst_h, uint8_t alpha) {
  if (dst_w == 0u || dst_h == 0u || alpha == 0u) return;
  uint32_t th = win->decorated ? comp_window_title_height() : 0u;
  uint32_t total_w = win->frame.width;
  uint32_t total_h = win->frame.height + th;
  uint32_t hdr_col =
      (win->glass_style == CAPY_GLASS_DARK && !comp_streq(win->title, "Terminal"))
          ? (win->bg_color ? (win->bg_color & 0x00FFFFFFu) : 0x000D1720u)
          : (win->focused ? comp2_theme()->panel_bg : comp2_theme()->sidebar_bg);
  uint32_t sw = win->surface.width;
  uint32_t sh = win->surface.height;
  uint32_t r = win->corner_radius;
  struct gui_surface dsurf = {buf, comp_width, comp_height, buf_stride * 4u};
  struct gui_rect raw = {dst_x, dst_y, dst_w, dst_h};
  struct gui_rect area;
  if (!comp2_surface_clip(&dsurf, clip, &raw, &area)) return;

  uint32_t x_step_q16 = (total_w << 16) / dst_w;
  uint32_t y_step_q16 = (total_h << 16) / dst_h;
  uint32_t x0_q16 = (uint32_t)(area.x - dst_x) * x_step_q16;
  uint32_t sy_q16 = (uint32_t)(area.y - dst_y) * y_step_q16;
  uint32_t a = alpha;
  uint32_t inv = 256u - a;
  uint32_t min_sy = (th > r) ? th : r;
  uint32_t max_sy = (total_h > r) ? (total_h - r) : total_h;
  int smp_body_done = 0;
  int32_t body_y0 = 0, body_y1 = 0;
  if (a < 254u && min_sy < max_sy) {
    int32_t area_y1 = area.y + (int32_t)area.height;
    body_y0 = dst_y + (int32_t)(((min_sy << 16) + y_step_q16 - 1u) / y_step_q16);
    if (body_y0 < area.y) body_y0 = area.y;
    while (body_y0 > area.y &&
           (((uint32_t)(body_y0 - 1 - dst_y) * y_step_q16) >> 16) >= min_sy) {
      body_y0--;
    }
    while (body_y0 < area_y1 &&
           (((uint32_t)(body_y0 - dst_y) * y_step_q16) >> 16) < min_sy) {
      body_y0++;
    }
    body_y1 = dst_y + (int32_t)((max_sy << 16) / y_step_q16);
    if (body_y1 > area_y1) body_y1 = area_y1;
    while (body_y1 > body_y0 &&
           (((uint32_t)(body_y1 - 1 - dst_y) * y_step_q16) >> 16) >= max_sy) {
      body_y1--;
    }
    while (body_y1 < area_y1 &&
           (((uint32_t)(body_y1 - dst_y) * y_step_q16) >> 16) < max_sy) {
      body_y1++;
    }
    if (body_y1 > body_y0 && (uint32_t)(body_y1 - body_y0) >= 64u &&
        (uint64_t)area.width * (uint64_t)(body_y1 - body_y0) >= 65536u) {
      struct gui_rect body_area = {area.x, body_y0, area.width,
                                   (uint32_t)(body_y1 - body_y0)};
      (void)comp2_tiles_blend_scaled(buf, buf_stride, &body_area, dst_x, dst_y,
                                     win->surface.pixels, sw, sh, x_step_q16,
                                     y_step_q16, a, th);
      smp_body_done = 1;
    }
  }

  for (uint32_t row = 0u; row < area.height; ++row) {
    int32_t py = area.y + (int32_t)row;
    if (smp_body_done && py >= body_y0 && py < body_y1) {
      row = (uint32_t)(body_y1 - area.y) - 1u;
      sy_q16 = (uint32_t)(area.y + (int32_t)row + 1 - dst_y) * y_step_q16;
      continue;
    }
    if ((row & 31u) == 0u) comp_service_pump();
    uint32_t sy = sy_q16 >> 16;
    sy_q16 += y_step_q16;
    if (sy >= total_h) sy = total_h - 1u;
    int check_corner = (r != 0u) && (sy < r || sy >= total_h - r);
    const uint32_t *srow = NULL;
    if (sy >= th) {
      uint32_t by = sy - th;
      if (by >= sh) by = sh - 1u;
      srow = win->surface.pixels + (size_t)by * sw;
    }
    uint32_t *dline = buf + (size_t)py * buf_stride + (size_t)area.x;
    uint32_t sx_q16 = x0_q16;

    if (!check_corner) {
      if (!srow) {
        comp2_blend_scanline(dline, hdr_col, (uint8_t)(a >= 254u ? 255u : a),
                             area.width);
        continue;
      }
      if (a < 254u) {
        blend_scaled_row(dline, srow, sw, x0_q16, x_step_q16, area.width, a);
        continue;
      }
      for (uint32_t col = 0u; col < area.width; ++col) {
        uint32_t sx = sx_q16 >> 16;
        sx_q16 += x_step_q16;
        if (sx >= sw) sx = sw - 1u;
        dline[col] = srow[sx];
      }
      continue;
    }

    for (uint32_t col = 0u; col < area.width; ++col) {
      uint32_t sx = sx_q16 >> 16;
      sx_q16 += x_step_q16;
      if (sx >= total_w) sx = total_w - 1u;
      if (check_corner && (sx < r || sx >= total_w - r) &&
          !comp_window_pixel_inside(sx, sy, total_w, total_h, r)) {
        continue;
      }
      uint32_t src_px = srow ? srow[sx < sw ? sx : (sw - 1u)] : hdr_col;
      if (a >= 254u) {
        dline[col] = src_px;
      } else {
        uint32_t d = dline[col];
        uint32_t rb =
            (((d & 0x00FF00FFu) * inv + (src_px & 0x00FF00FFu) * a) >> 8) &
            0x00FF00FFu;
        uint32_t g =
            ((((d >> 8) & 0xFFu) * inv + ((src_px >> 8) & 0xFFu) * a) >> 8) &
            0xFFu;
        dline[col] = rb | (g << 8);
      }
    }
  }
}

int comp2_anim_render_window(struct gui_window *win, uint32_t *buf,
                             uint32_t buf_stride, const struct gui_rect *clip) {
  if (!win || !win->surface.pixels || !anim_is_enabled()) return 0;
  uint64_t now = anim_clock_us();
  int32_t ws_dx = comp2_anim_workspace_offset_x();
  uint32_t th = win->decorated ? comp_window_title_height() : 0u;
  uint32_t total_w = win->frame.width;
  uint32_t total_h = win->frame.height + th;

  for (uint32_t i = 0u; i < ANIM_OPEN_SLOTS; ++i) {
    if (g_open_anims[i].active && g_open_anims[i].win_id == win->id) {
      if (now >= g_open_anims[i].start_us + ANIM_OPEN_US) {
        g_open_anims[i].active = 0u;
        break;
      }
      uint32_t t_q10 =
          (uint32_t)(((now - g_open_anims[i].start_us) * 1024ULL) / ANIM_OPEN_US);
      uint32_t ease = comp2_anim_ease_out_q10(t_q10);
      uint32_t scale_q10 = 942u + ((82u * ease) >> 10);
      uint32_t sw = (total_w * scale_q10) >> 10;
      uint32_t sh = (total_h * scale_q10) >> 10;
      int32_t ox = win->frame.x + ws_dx + ((int32_t)total_w - (int32_t)sw) / 2;
      int32_t oy = (win->frame.y - (int32_t)th) +
                   ((int32_t)total_h - (int32_t)sh) / 2 +
                   (int32_t)(((12 * (int64_t)(1024u - ease))) >> 10);
      uint8_t a = (uint8_t)((ease * 255u) >> 10);
      blit_scaled_window(win, buf, buf_stride, clip, ox, oy, sw, sh, a);
      return 1;
    }
  }

  if (ws_dx != 0) {
    uint64_t elapsed = now - g_ws_anim.start_us;
    uint32_t t_q10 = (uint32_t)((elapsed * 1024ULL) / ANIM_WS_SLIDE_US);
    uint32_t ease = comp2_anim_ease_out_q10(t_q10);
    uint8_t a = (uint8_t)(160u + ((95u * ease) >> 10));
    blit_scaled_window(win, buf, buf_stride, clip, win->frame.x + ws_dx,
                       win->frame.y - (int32_t)th, total_w, total_h, a);
    return 1;
  }
  return 0;
}

void comp2_anim_render_ghosts(uint32_t *buf, uint32_t buf_stride,
                              const struct gui_rect *clip) {
  if (!anim_is_enabled()) return;
  uint64_t now = anim_clock_us();
  struct gui_surface dsurf = {buf, comp_width, comp_height, buf_stride * 4u};
  for (uint32_t i = 0u; i < ANIM_GHOST_SLOTS; ++i) {
    struct anim_ghost_entry *g = &g_ghosts[i];
    if (!g->active) continue;
    if (now >= g->start_us + ANIM_GHOST_US) {
      g->active = 0u;
      continue;
    }
    uint32_t t_q10 =
        (uint32_t)(((now - g->start_us) * 1024ULL) / ANIM_GHOST_US);
    uint32_t ease = comp2_anim_ease_out_q10(t_q10);
    uint8_t alpha = (uint8_t)(((1024u - ease) * 255u) >> 10);
    uint32_t end_scale = (g->kind == ANIM_GHOST_MINIMIZE) ? 204u : 900u;
    uint32_t scale_q10 = 1024u - (((1024u - end_scale) * ease) >> 10);
    uint32_t dw = (g->src_w * scale_q10) >> 10;
    uint32_t dh = (g->src_h * scale_q10) >> 10;
    if (dw == 0u || dh == 0u || alpha == 0u) continue;

    int32_t cx0 = g->src_x + (int32_t)(g->src_w / 2u);
    int32_t cy0 = g->src_y + (int32_t)(g->src_h / 2u);
    int32_t cx = cx0;
    int32_t cy = cy0;
    if (g->kind == ANIM_GHOST_MINIMIZE) {
      int32_t tx = (int32_t)(comp_width / 2u);
      int32_t ty = (int32_t)(comp_height > 32u ? comp_height - 32u : comp_height);
      cx = cx0 + (int32_t)(((int64_t)(tx - cx0) * (int64_t)ease) >> 10);
      cy = cy0 + (int32_t)(((int64_t)(ty - cy0) * (int64_t)ease) >> 10);
    }
    int32_t dx = cx - (int32_t)(dw / 2u);
    int32_t dy = cy - (int32_t)(dh / 2u);
    struct gui_rect raw = {dx, dy, dw, dh};
    struct gui_rect area;
    if (!comp2_surface_clip(&dsurf, clip, &raw, &area)) continue;

    uint32_t gx_step_q16 = (g->cap_w << 16) / dw;
    uint32_t gy_step_q16 = (g->cap_h << 16) / dh;
    (void)comp2_tiles_blend_scaled(buf, buf_stride, &area, dx, dy, g->pixels,
                                   g->cap_w, g->cap_h, gx_step_q16, gy_step_q16,
                                   (uint32_t)alpha, 0u);
  }
}

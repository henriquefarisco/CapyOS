#include "internal/compositor_internal.h"
#include "gui/compositor_v2.h"
#include "gui/font.h"
#include "gui/compositor_smoke.h"

static void (*render_service_hook)(void);
void compositor_set_service_hook(void (*hook)(void)) { render_service_hook = hook; }
static void render_service(void) { if (render_service_hook) render_service_hook(); }

#ifndef UNIT_TEST
#include "arch/x86_64/timebase.h"
static uint64_t g_last_present_us = 0;
void comp_record_present_tick(void) {
  uint64_t now_us = x64_timebase_now_us();
  if (now_us != 0u && g_last_present_us != 0u && now_us > g_last_present_us) {
    uint64_t delta = now_us - g_last_present_us;
    comp_stats.last_frame_delta_us = delta;
    if (delta > comp_stats.max_frame_delta_us) {
      comp_stats.max_frame_delta_us = delta;
    }
    if (delta > 50000ULL) {
      comp_stats.frame_stalls_over_50ms++;
    }
  }
  g_last_present_us = now_us;
}
#else
void comp_record_present_tick(void) {}
#endif

static int render_clip_enabled = 0;
static int render_skip_window_paint = 0;
static struct gui_rect render_clip = {0, 0, 0u, 0u};
static int render_deferred_dirty = 0;
static struct gui_rect render_deferred_rect = {0, 0, 0u, 0u};
#ifndef UNIT_TEST
static uint64_t render_frame_t0 = 0u;
#endif
const struct gui_rect *comp2_render_clip(void) { return render_clip_enabled ? &render_clip : NULL; }

static int render_point_in_clip(int32_t x, int32_t y) {
  if (!render_clip_enabled) return 1;
  return x >= render_clip.x && y >= render_clip.y &&
         x < render_clip.x + (int32_t)render_clip.width &&
         y < render_clip.y + (int32_t)render_clip.height;
}

static int render_rects_intersect(int32_t x, int32_t y, uint32_t w,
                                  uint32_t h, const struct gui_rect *rect) {
  if (!rect || w == 0u || h == 0u || rect->width == 0u || rect->height == 0u)
    return 0;
  int64_t x1 = (int64_t)x + (int64_t)w;
  int64_t y1 = (int64_t)y + (int64_t)h;
  int64_t rx1 = (int64_t)rect->x + (int64_t)rect->width;
  int64_t ry1 = (int64_t)rect->y + (int64_t)rect->height;
  return (int64_t)x < rx1 && (int64_t)rect->x < x1 &&
         (int64_t)y < ry1 && (int64_t)rect->y < y1;
}

static int render_rect_intersects_clip(int32_t x, int32_t y, uint32_t w,
                                       uint32_t h) {
  if (!render_clip_enabled) return 1;
  return render_rects_intersect(x, y, w, h, &render_clip);
}

int compositor_current_render_clip(struct gui_rect *out) {
  if (!render_clip_enabled || !out) return 0;
  *out = render_clip;
  return 1;
}

static int use_aguas_v2(void) {
  return comp_width >= 640u && comp2_theme()->shell_mode == CAPY_SHELL_AGUAS;
}

static void render_fill_wallpaper_rect(uint32_t *buf, uint32_t buf_stride,
                                       const struct gui_rect *rect) {
  if (!buf || buf_stride == 0u || !rect) return;
  if (use_aguas_v2()) {
    struct gui_surface surf = {buf, comp_width, comp_height, buf_stride * 4u};
    comp2_wallpaper_blit(&surf, rect);
    return;
  }
  int64_t x0 = rect->x < 0 ? 0 : rect->x;
  int64_t y0 = rect->y < 0 ? 0 : rect->y;
  int64_t x1 = (int64_t)rect->x + (int64_t)rect->width;
  int64_t y1 = (int64_t)rect->y + (int64_t)rect->height;
  if (x1 > (int64_t)comp_width) x1 = (int64_t)comp_width;
  if (y1 > (int64_t)comp_height) y1 = (int64_t)comp_height;
  if (x0 >= x1 || y0 >= y1) return;
  for (int32_t y = (int32_t)y0; y < (int32_t)y1; ++y) {
    if ((y & 31u) == 0u) render_service();
    comp_memset32(buf + (uint32_t)y * buf_stride + (uint32_t)x0,
                  comp_wallpaper, (size_t)(x1 - x0));
  }
}

static int render_window_intersects_damage(struct gui_window *win) {
  if (!win) return 0;
  uint32_t title_h = win->decorated ? comp_window_title_height() : 0u;
  int32_t pad = use_aguas_v2() ? 24 : 0;
  int32_t x = win->frame.x - pad;
  int32_t y = win->frame.y - (int32_t)title_h - pad;
  uint32_t w = win->frame.width + (uint32_t)(pad * 2);
  uint32_t h = win->frame.height + title_h + (uint32_t)(pad * 2) + 8u;
  for (uint32_t i = 0u; i < comp_dirty_rect_count; ++i) {
    if (render_rects_intersect(x, y, w, h, &comp_dirty_rects[i])) return 1;
  }
  return 0;
}

static void render_note_deferred(const struct gui_window *win) {
  int32_t wx0 = win->frame.x;
  int32_t wy0 = win->frame.y;
  int32_t wx1 = wx0 + (int32_t)win->frame.width;
  int32_t wy1 = wy0 + (int32_t)win->frame.height;
  if (win->frame.width == 0u || win->frame.height == 0u) return;
  if (!render_deferred_dirty) {
    render_deferred_rect = win->frame;
    render_deferred_dirty = 1;
    return;
  }
  int32_t rx0 = render_deferred_rect.x;
  int32_t ry0 = render_deferred_rect.y;
  int32_t rx1 = rx0 + (int32_t)render_deferred_rect.width;
  int32_t ry1 = ry0 + (int32_t)render_deferred_rect.height;
  if (wx0 < rx0) rx0 = wx0;
  if (wy0 < ry0) ry0 = wy0;
  if (wx1 > rx1) rx1 = wx1;
  if (wy1 > ry1) ry1 = ry1;
  render_deferred_rect.x = rx0;
  render_deferred_rect.y = ry0;
  render_deferred_rect.width = (uint32_t)(rx1 - rx0);
  render_deferred_rect.height = (uint32_t)(ry1 - ry0);
}

static void render_paint_dirty_aguas(uint32_t max_z, int check_damage) {
  uint32_t painted = 0u;
  for (int i = 0; i < COMPOSITOR_MAX_WINDOWS; i++) {
    struct gui_window *win = &comp_windows[i];
    if (!win->id || !win->visible || !win->surface.pixels || !win->on_paint) continue;
    if (!win->content_dirty || !win->focused) continue;
    if (check_damage && !render_window_intersects_damage(win)) continue;
    render_service();
    win->on_paint(win);
    win->content_dirty = 0u;
    render_service();
    painted++;
  }
  for (uint32_t z = max_z + 1u; z > 0u; z--) {
    uint32_t cur_z = z - 1u;
    for (int i = 0; i < COMPOSITOR_MAX_WINDOWS; i++) {
      struct gui_window *win = &comp_windows[i];
      if (!win->id || !win->visible || win->z_order != cur_z) continue;
      if (!win->surface.pixels || !win->on_paint || !win->content_dirty) continue;
      if (win->focused) continue;
      if (check_damage && !render_window_intersects_damage(win)) continue;
      int within_budget = (painted < 3u);
#ifndef UNIT_TEST
      if (within_budget && painted > 0u &&
          x64_timebase_now_us() - render_frame_t0 >= 4500u)
        within_budget = 0;
#endif
      if (within_budget) {
        render_service();
        win->on_paint(win);
        win->content_dirty = 0u;
        render_service();
        painted++;
      } else {
        render_note_deferred(win);
      }
    }
  }
}

static void current_cursor_box(struct gui_rect *out) {
  comp_cursor_drawn_bounds(out);
  if (out->width == 0u || out->height == 0u) {
    out->x = comp_cursor_x;
    out->y = comp_cursor_y;
    out->width = COMP_CURSOR_WIDTH;
    out->height = COMP_CURSOR_HEIGHT;
  }
}

static int render_cursor_overlaps_damage(void) {
  struct gui_rect cbox;
  current_cursor_box(&cbox);
  for (uint32_t i = 0u; i < comp_dirty_rect_count; ++i) {
    if (render_rects_intersect(cbox.x, cbox.y, cbox.width, cbox.height,
                               &comp_dirty_rects[i])) {
      return 1;
    }
  }
  return 0;
}

static void render_window_outline(struct gui_window *win, uint32_t *buf,
                                  uint32_t buf_stride) {
  uint32_t total_w = win->frame.width;
  uint32_t title_h = win->decorated ? comp_window_title_height() : 0u;
  uint32_t total_h = title_h + win->frame.height;
  if (total_w == 0u || total_h == 0u) return;

  int32_t origin_x = win->frame.x;
  int32_t origin_y = win->frame.y - (int32_t)title_h;
  uint32_t corner_r = win->corner_radius;
  if (corner_r != 0u && (total_w < corner_r * 2u || total_h < corner_r * 2u))
    corner_r = 0u;
  if (corner_r == 0u && !win->decorated) return;

  if (use_aguas_v2()) {
    struct gui_surface surf = {buf, comp_width, comp_height, buf_stride * 4u};
    struct gui_rect bounds = {origin_x, origin_y, total_w, total_h};
    const struct gui_rect *clip = render_clip_enabled ? &render_clip : NULL;
    const struct gui_theme_v2 *t2 = comp2_theme();
    uint32_t border_col = win->focused ? t2->border_strong : t2->border_subtle;
    if (win->border_color != 0u && !win->decorated) {
      border_col = win->border_color;
    }
    comp2_stroke_rounded_rect(&surf, clip, &bounds, corner_r, 1u, border_col,
                              win->focused ? 235u : 185u);
    return;
  }

  uint32_t color = g_theme.window_border;
  if (win->border_color != 0u) color = win->border_color;
  if (win->focused) color = g_theme.title_active;

  for (uint32_t row = 0; row < total_h; row++) {
    if ((row & 31u) == 0u) render_service();
    int32_t py = origin_y + (int32_t)row;
    if (py < 0 || (uint32_t)py >= comp_height) continue;
    if (render_clip_enabled &&
        (py < render_clip.y || py >= render_clip.y + (int32_t)render_clip.height))
      continue;
    if (row > corner_r && row + corner_r + 1u < total_h) {
      int32_t right = origin_x + (int32_t)total_w - 1;
      if ((uint32_t)origin_x < comp_width && render_point_in_clip(origin_x, py))
        buf[py * buf_stride + origin_x] = color;
      if ((uint32_t)right < comp_width && render_point_in_clip(right, py))
        buf[py * buf_stride + right] = color;
      continue;
    }
    for (uint32_t col = 0; col < total_w; col++) {
      int rounded = (corner_r != 0u);
      int inside =
          rounded ? comp_window_pixel_inside(col, row, total_w, total_h, corner_r)
                  : 1;
      if (!inside) continue;
      int n_left = (col == 0u) ||
                   (rounded && !comp_window_pixel_inside(col - 1u, row, total_w,
                                                         total_h, corner_r));
      int n_right =
          (col + 1u >= total_w) ||
          (rounded && !comp_window_pixel_inside(col + 1u, row, total_w, total_h,
                                                corner_r));
      int n_top = (row == 0u) ||
                  (rounded && !comp_window_pixel_inside(col, row - 1u, total_w,
                                                        total_h, corner_r));
      int n_bot =
          (row + 1u >= total_h) ||
          (rounded && !comp_window_pixel_inside(col, row + 1u, total_w, total_h,
                                                corner_r));
      if (!(n_left || n_right || n_top || n_bot)) continue;
      int32_t px = origin_x + (int32_t)col;
      if (px < 0 || (uint32_t)px >= comp_width) continue;
      if (!render_point_in_clip(px, py)) continue;
      buf[py * buf_stride + px] = color;
    }
  }
}

static uint32_t render_mix_color(uint32_t color, uint32_t target,
                                 uint8_t amount) {
  uint32_t r = (color >> 16) & 0xFFu;
  uint32_t g = (color >> 8) & 0xFFu;
  uint32_t b = color & 0xFFu;
  uint32_t tr = (target >> 16) & 0xFFu;
  uint32_t tg = (target >> 8) & 0xFFu;
  uint32_t tb = target & 0xFFu;
  r = r + ((tr > r) ? ((tr - r) * amount) / 255u
                    : -((r - tr) * amount) / 255u);
  g = g + ((tg > g) ? ((tg - g) * amount) / 255u
                    : -((g - tg) * amount) / 255u);
  b = b + ((tb > b) ? ((tb - b) * amount) / 255u
                    : -((b - tb) * amount) / 255u);
  return (r << 16) | (g << 8) | b;
}

static uint32_t render_lerp_color(uint32_t a, uint32_t b, uint8_t amount) {
  uint32_t ar = (a >> 16) & 0xFFu;
  uint32_t ag = (a >> 8) & 0xFFu;
  uint32_t ab = a & 0xFFu;
  uint32_t br = (b >> 16) & 0xFFu;
  uint32_t bg = (b >> 8) & 0xFFu;
  uint32_t bb = b & 0xFFu;
  uint32_t r = ar + ((br > ar) ? ((br - ar) * amount) / 255u
                               : -((ar - br) * amount) / 255u);
  uint32_t g = ag + ((bg > ag) ? ((bg - ag) * amount) / 255u
                               : -((ag - bg) * amount) / 255u);
  uint32_t bl = ab + ((bb > ab) ? ((bb - ab) * amount) / 255u
                                : -((ab - bb) * amount) / 255u);
  return (r << 16) | (g << 8) | bl;
}

static void render_fill_rect_clip(uint32_t *buf, uint32_t buf_stride,
                                  int32_t x, int32_t y, uint32_t w,
                                  uint32_t h, uint32_t color) {
  for (uint32_t row = 0; row < h; row++) {
    if ((row & 31u) == 0u) render_service();
    int32_t py = y + (int32_t)row;
    if (py < 0 || (uint32_t)py >= comp_height) continue;
    for (uint32_t col = 0; col < w; col++) {
      int32_t px = x + (int32_t)col;
      if (px < 0 || (uint32_t)px >= comp_width) continue;
      if (!render_point_in_clip(px, py)) continue;
      buf[py * buf_stride + px] = color;
    }
  }
}

static void render_fit_title(const struct font *f, const char *src,
                             uint32_t max_width, char *out, uint32_t out_len) {
  uint32_t len = 0;
  if (!out || out_len == 0u) return;
  out[0] = '\0';
  if (!f || !src || f->glyph_width == 0u || max_width == 0u) return;
  uint32_t max_chars = max_width / f->glyph_width;
  if (max_chars == 0u) return;
  while (src[len] && len + 1u < out_len) len++;
  if (len <= max_chars) {
    for (uint32_t i = 0; i < len; i++) out[i] = src[i];
    out[len] = '\0';
    return;
  }
  if (max_chars <= 3u) {
    uint32_t n = max_chars < out_len ? max_chars : out_len - 1u;
    for (uint32_t i = 0; i < n; i++) out[i] = '.';
    out[n] = '\0';
    return;
  }
  uint32_t copy = max_chars - 3u;
  if (copy > out_len - 4u) copy = out_len - 4u;
  for (uint32_t i = 0; i < copy; i++) out[i] = src[i];
  out[copy] = '.';
  out[copy + 1u] = '.';
  out[copy + 2u] = '.';
  out[copy + 3u] = '\0';
}

enum window_button_kind {
  WINDOW_BUTTON_CLOSE = 0,
  WINDOW_BUTTON_MAXIMIZE = 1,
  WINDOW_BUTTON_RESTORE = 2,
  WINDOW_BUTTON_MINIMIZE = 3
};

static void render_window_button_stroke(uint32_t *buf, uint32_t buf_stride,
                                        int32_t x, int32_t y, int32_t w,
                                        int32_t h, uint32_t color) {
  if (w <= 0 || h <= 0) return;
  render_fill_rect_clip(buf, buf_stride, x, y, (uint32_t)w, 1u, color);
  render_fill_rect_clip(buf, buf_stride, x, y + h - 1, (uint32_t)w, 1u, color);
  render_fill_rect_clip(buf, buf_stride, x, y, 1u, (uint32_t)h, color);
  render_fill_rect_clip(buf, buf_stride, x + w - 1, y, 1u, (uint32_t)h, color);
}

static void render_window_button_icon(uint32_t *buf, uint32_t buf_stride,
                                      int32_t x, int32_t y, int32_t size,
                                      uint32_t color,
                                      enum window_button_kind kind) {
  int32_t cx = x + size / 2;
  int32_t cy = y + size / 2;
  int32_t r = size >= 18 ? 5 : 4;
  if (kind == WINDOW_BUTTON_CLOSE) {
    for (int32_t i = -r; i <= r; i++) {
      render_fill_rect_clip(buf, buf_stride, cx + i, cy + i, 1u, 1u, color);
      render_fill_rect_clip(buf, buf_stride, cx + i, cy - i, 1u, 1u, color);
    }
    return;
  }
  if (kind == WINDOW_BUTTON_MINIMIZE) {
    render_fill_rect_clip(buf, buf_stride, cx - r, cy + r - 1,
                          (uint32_t)(r * 2 + 1), 2u, color);
    return;
  }
  if (kind == WINDOW_BUTTON_RESTORE) {
    render_window_button_stroke(buf, buf_stride, cx - 3, cy - 5, 8, 8, color);
    render_window_button_stroke(buf, buf_stride, cx - 6, cy - 2, 8, 8, color);
    return;
  }
  render_window_button_stroke(buf, buf_stride, cx - r, cy - r, r * 2 + 1,
                              r * 2 + 1, color);
}

static void render_window_button(uint32_t *buf, uint32_t buf_stride,
                                 int32_t x, int32_t y, int32_t size,
                                 uint32_t bg, uint32_t fg,
                                 enum window_button_kind kind) {
  if (size <= 0) return;
  render_fill_rect_clip(buf, buf_stride, x, y, (uint32_t)size,
                        (uint32_t)size, render_mix_color(bg, 0x00000000, 80u));
  if (size > 2) {
    render_fill_rect_clip(buf, buf_stride, x + 1, y + 1,
                          (uint32_t)(size - 2), (uint32_t)(size - 2), bg);
  }
  if (size > 4) {
    render_fill_rect_clip(buf, buf_stride, x + 2, y + 2,
                          (uint32_t)(size - 4), 1u,
                          render_mix_color(bg, 0x00FFFFFF, 70u));
  }
  render_window_button_icon(buf, buf_stride, x, y, size, fg, kind);
}

static void render_window_decoration_aguas(struct gui_window *win,
                                           uint32_t *buf, uint32_t buf_stride) {
  uint32_t title_h = comp_window_title_height();
  uint32_t w = win->frame.width;
  uint32_t corner_r = win->corner_radius;
  if (corner_r != 0u && (w < corner_r * 2u || title_h + win->frame.height < corner_r * 2u))
    corner_r = 0u;

  struct gui_surface surf = {buf, comp_width, comp_height, buf_stride * 4u};
  const struct gui_rect *clip = render_clip_enabled ? &render_clip : NULL;
  const struct gui_theme_v2 *t2 = comp2_theme();

  uint32_t hdr_bg = win->focused ? t2->panel_bg : t2->sidebar_bg;
  int32_t origin_y = win->frame.y - (int32_t)title_h;
  /* Fill rounded header strip cleanly */
  struct gui_rect hdr_rect = {win->frame.x, origin_y, w, title_h + corner_r};
  struct gui_rect hdr_clip = {win->frame.x, origin_y, w, title_h};
  struct gui_rect eff_clip;
  if (render_clip_enabled) {
    int32_t x0 = hdr_clip.x > render_clip.x ? hdr_clip.x : render_clip.x;
    int32_t y0 = hdr_clip.y > render_clip.y ? hdr_clip.y : render_clip.y;
    int32_t x1 = (hdr_clip.x + (int32_t)hdr_clip.width) <
                         (render_clip.x + (int32_t)render_clip.width)
                     ? (hdr_clip.x + (int32_t)hdr_clip.width)
                     : (render_clip.x + (int32_t)render_clip.width);
    int32_t y1 = (hdr_clip.y + (int32_t)hdr_clip.height) <
                         (render_clip.y + (int32_t)render_clip.height)
                     ? (hdr_clip.y + (int32_t)hdr_clip.height)
                     : (render_clip.y + (int32_t)render_clip.height);
    if (x0 < x1 && y0 < y1) {
      eff_clip.x = x0;
      eff_clip.y = y0;
      eff_clip.width = (uint32_t)(x1 - x0);
      eff_clip.height = (uint32_t)(y1 - y0);
      comp2_fill_rounded_rect(&surf, &eff_clip, &hdr_rect, corner_r, hdr_bg, 255u);
    }
  } else {
    comp2_fill_rounded_rect(&surf, &hdr_clip, &hdr_rect, corner_r, hdr_bg, 255u);
  }

  /* Subtle bottom separator inside header */
  struct gui_rect sep = {win->frame.x + 1, win->frame.y - 1,
                         w > 2u ? w - 2u : 0u, 1u};
  comp2_fill_rect_alpha(&surf, clip, &sep, t2->border_subtle, 220u);

  /* Optional subtle app plaque glyph + proportional title */
  int32_t tx = win->frame.x + 16;
  uint32_t max_tw = w > 120u ? (w - 120u) : 0u;
  uint32_t lh = comp2_text_line_height(CAPY_FONT_HEADING);
  int32_t ty = origin_y + ((int32_t)title_h - (int32_t)lh) / 2;
  if (max_tw > 16u) {
    comp2_draw_text_ellipsized(
        &surf, clip, tx, ty, max_tw, CAPY_FONT_HEADING, win->title,
        win->focused ? t2->text_primary : t2->text_secondary, 255u);
  }

  /* Subtle circular/pill controls (Close, Max, Min) */
  uint32_t fg = win->focused ? t2->text_primary : t2->text_secondary;
  for (int b = 0; b < 3; ++b) {
    int32_t bx = 0, by = 0, bs = 0;
    comp_window_button_rect(win, b, &bx, &by, &bs);
    struct gui_rect br = {bx, by, (uint32_t)bs, (uint32_t)bs};
    uint32_t pill = (b == 0 && win->focused) ? t2->danger_bg : t2->card_bg;
    uint32_t icon_fg = (b == 0 && win->focused) ? t2->danger_fg : fg;
    uint8_t pill_a = (b == 0 && win->focused) ? 235u : 190u;
    comp2_fill_rounded_rect(&surf, clip, &br, (uint32_t)bs / 2u, pill, pill_a);
    comp2_stroke_rounded_rect(&surf, clip, &br, (uint32_t)bs / 2u, 1u,
                              t2->border_subtle, 140u);
    int32_t cx = bx + bs / 2;
    int32_t cy = by + bs / 2;
    if (b == 0) {
      comp2_draw_line_aa(&surf, clip, cx - 4, cy - 4, cx + 4, cy + 4, icon_fg, 255u);
      comp2_draw_line_aa(&surf, clip, cx - 4, cy + 4, cx + 4, cy - 4, icon_fg, 255u);
    } else if (b == 1) {
      struct gui_rect box = {cx - 4, cy - 4, 9u, 9u};
      comp2_stroke_rounded_rect(&surf, clip, &box, 2u, 1u, icon_fg, 255u);
    } else {
      comp2_draw_line_aa(&surf, clip, cx - 4, cy + 2, cx + 4, cy + 2, icon_fg, 255u);
    }
  }
}

static void render_window_decoration(struct gui_window *win, uint32_t *buf,
                                     uint32_t buf_stride) {
  if (!win->decorated) return;
  if (use_aguas_v2()) {
    render_window_decoration_aguas(win, buf, buf_stride);
    return;
  }

  int32_t x = win->frame.x;
  int32_t y = win->frame.y;
  uint32_t w = win->frame.width;
  uint32_t title_base = win->focused ? g_theme.title_active : g_theme.title_inactive;
  uint32_t title_top =
      render_mix_color(title_base, 0x00FFFFFF, win->focused ? 38u : 18u);
  uint32_t title_bottom =
      render_mix_color(title_base, 0x00000000, win->focused ? 32u : 44u);
  uint32_t title_h = comp_window_title_height();
  uint32_t total_h = title_h + win->frame.height;
  uint32_t corner_r = win->corner_radius;
  if (corner_r != 0u && (w < corner_r * 2u || total_h < corner_r * 2u))
    corner_r = 0u;

  for (uint32_t row = 0; row < title_h; row++) {
    if ((row & 31u) == 0u) render_service();
    uint8_t amount =
        (title_h > 1u) ? (uint8_t)((row * 255u) / (title_h - 1u)) : 0u;
    uint32_t row_color = render_lerp_color(title_top, title_bottom, amount);
    int32_t py = y - (int32_t)title_h + (int32_t)row;
    if (py < 0 || (uint32_t)py >= comp_height) continue;
    for (uint32_t col = 0; col < w; col++) {
      int32_t px = x + (int32_t)col;
      if (px < 0 || (uint32_t)px >= comp_width) continue;
      if (!render_point_in_clip(px, py)) continue;
      if (corner_r != 0u &&
          !comp_window_pixel_inside(col, row, w, total_h, corner_r))
        continue;
      buf[py * buf_stride + px] = row_color;
    }
  }

  if (title_h > 2u) {
    const uint32_t rows[2] = {0u, title_h - 1u};
    const uint32_t colors[2] = {
        render_mix_color(title_base, 0x00FFFFFF, win->focused ? 82u : 42u),
        render_mix_color(title_base, 0x00000000, win->focused ? 85u : 120u)};
    for (uint32_t edge = 0; edge < 2u; edge++) {
      uint32_t row = rows[edge];
      int32_t py = y - (int32_t)title_h + (int32_t)row;
      if (py < 0 || (uint32_t)py >= comp_height) continue;
      for (uint32_t col = 0; col < w; col++) {
        int32_t px = x + (int32_t)col;
        if (px < 0 || (uint32_t)px >= comp_width) continue;
        if (!render_point_in_clip(px, py)) continue;
        if (corner_r != 0u &&
            !comp_window_pixel_inside(col, row, w, total_h, corner_r))
          continue;
        buf[py * buf_stride + px] = colors[edge];
      }
    }
  }

  const struct font *f = font_default();
  if (f) {
    struct gui_surface title_surf = {buf, comp_width, comp_height, buf_stride * 4};
    int32_t btn_size = (int32_t)title_h - 6;
    int32_t btn_y = y - (int32_t)title_h + 3;
    uint32_t control_w = (btn_size > 0) ? (uint32_t)(3 * btn_size + 16) : 0u;
    uint32_t text_max = (w > control_w + 12u) ? (w - control_w - 12u) : 0u;
    char title_fit[64];
    render_fit_title(f, win->title, text_max, title_fit, sizeof(title_fit));
    if (title_fit[0] && !render_clip_enabled) {
      font_draw_string(&title_surf, f, x + 6, y - (int32_t)title_h + 4,
                       title_fit,
                       win->focused ? g_theme.accent_text : g_theme.text_muted);
    }
    const struct {
      int32_t offset;
      uint32_t bg;
      enum window_button_kind kind;
    } btns[3] = {
        {1,
         win->focused
             ? 0x00B91C1Cu
             : render_mix_color(g_theme.title_inactive, 0x00000000, 44u),
         WINDOW_BUTTON_CLOSE},
        {2,
         win->focused ? g_theme.accent_alt
                      : render_mix_color(g_theme.title_inactive,
                                         g_theme.window_bg, 80u),
         win->maximized ? WINDOW_BUTTON_RESTORE : WINDOW_BUTTON_MAXIMIZE},
        {3,
         win->focused ? g_theme.accent_alt
                      : render_mix_color(g_theme.title_inactive,
                                         g_theme.window_bg, 80u),
         WINDOW_BUTTON_MINIMIZE}};
    for (int b = 0; b < 3; b++) {
      int32_t btn_x =
          x + (int32_t)w - btns[b].offset * btn_size - btns[b].offset * 4;
      render_window_button(buf, buf_stride, btn_x, btn_y, btn_size, btns[b].bg,
                           win->focused ? g_theme.accent_text : g_theme.text_muted,
                           btns[b].kind);
    }
  }
}

static void blit_window_body(struct gui_window *win, uint32_t *buf,
                             uint32_t buf_stride) {
  int32_t wx = win->frame.x;
  int32_t wy = win->frame.y;
  uint32_t sw = win->surface.width;
  uint32_t title_h = win->decorated ? comp_window_title_height() : 0u;
  uint32_t total_h = title_h + win->frame.height;
  uint32_t corner_r = win->corner_radius;
  if (corner_r != 0u &&
      (win->frame.width < corner_r * 2u || total_h < corner_r * 2u))
    corner_r = 0u;

  for (uint32_t row = 0; row < win->frame.height; row++) {
    if ((row & 31u) == 0u) render_service();
    int32_t py = wy + (int32_t)row;
    if (py < 0 || (uint32_t)py >= comp_height) continue;
    int32_t px_start = wx < 0 ? 0 : wx;
    int32_t px_end = wx + (int32_t)win->frame.width;
    if (px_end > (int32_t)comp_width) px_end = (int32_t)comp_width;
    if (render_clip_enabled) {
      if (py < render_clip.y || py >= render_clip.y + (int32_t)render_clip.height)
        continue;
      if (px_start < render_clip.x) px_start = render_clip.x;
      if (px_end > render_clip.x + (int32_t)render_clip.width)
        px_end = render_clip.x + (int32_t)render_clip.width;
    }
    if (px_start >= px_end) continue;
    uint32_t col_start = (uint32_t)(px_start - wx);
    uint32_t copy_len = (uint32_t)(px_end - px_start);
    uint32_t win_row = row + title_h;
    int row_in_top = (corner_r != 0u) && (win_row < corner_r);
    int row_in_bot = (corner_r != 0u) && (win_row + corner_r >= total_h);
    if (corner_r == 0u || (!row_in_top && !row_in_bot)) {
      comp_copy_pixels(&buf[py * buf_stride + px_start],
                       &win->surface.pixels[row * sw + col_start], copy_len);
    } else {
      for (uint32_t c = 0; c < copy_len; c++) {
        uint32_t win_col = col_start + c;
        if (!comp_window_pixel_inside(win_col, win_row, win->frame.width,
                                      total_h, corner_r))
          continue;
        buf[py * buf_stride + px_start + (int32_t)c] =
            win->surface.pixels[row * sw + col_start + c];
      }
    }
  }
}

static int render_window_occluded(const struct gui_window *win) {
  uint32_t th = win->decorated ? comp_window_title_height() : 0u;
  int32_t pad = use_aguas_v2() ? 20 : 0;
  int32_t wx0 = win->frame.x - pad, wy0 = win->frame.y - (int32_t)th - pad;
  int32_t wx1 = win->frame.x + (int32_t)win->frame.width + pad;
  int32_t wy1 = win->frame.y + (int32_t)win->frame.height + pad + 8;
  for (int i = 0; i < COMPOSITOR_MAX_WINDOWS; i++) {
    const struct gui_window *top = &comp_windows[i];
    if (top == win || !top->id || !top->visible || top->z_order <= win->z_order || !top->surface.pixels) continue;
    uint32_t tth = top->decorated ? comp_window_title_height() : 0u;
    int32_t r = (int32_t)top->corner_radius;
    if ((int32_t)top->frame.width <= r * 2 || (int32_t)(top->frame.height + tth) <= r * 2) continue;
    if (wx0 >= top->frame.x + r && wx1 <= top->frame.x + (int32_t)top->frame.width - r &&
        wy0 >= top->frame.y - (int32_t)tth + r && wy1 <= top->frame.y + (int32_t)top->frame.height - r) return 1;
  }
  return 0;
}

static void compose_scene(uint32_t *buf, uint32_t buf_stride) {
  uint32_t max_z = 0;
  if (!buf || buf_stride == 0) return;

  if (!render_clip_enabled) {
    struct gui_rect full = {0, 0, comp_width, comp_height};
    render_fill_wallpaper_rect(buf, buf_stride, &full);
  } else {
    render_fill_wallpaper_rect(buf, buf_stride, &render_clip);
  }

  if (comp_desktop_paint_cb) {
    struct gui_surface desktop = {buf, comp_width, comp_height, buf_stride * 4u};
    render_service();
    comp_desktop_paint_cb(&desktop);
    render_service();
  }

  for (int i = 0; i < COMPOSITOR_MAX_WINDOWS; i++) {
    if (comp_windows[i].id && comp_windows[i].visible &&
        comp_windows[i].z_order > max_z) {
      max_z = comp_windows[i].z_order;
    }
  }

  if (use_aguas_v2() && !render_skip_window_paint) {
    render_paint_dirty_aguas(max_z, 0);
  }

  for (uint32_t z = 0; z <= max_z; z++) {
    for (int i = 0; i < COMPOSITOR_MAX_WINDOWS; i++) {
      struct gui_window *win = &comp_windows[i];
      if (!win->id || !win->visible || win->z_order != z) continue;
      if (!win->surface.pixels) continue;
      uint32_t th = win->decorated ? comp_window_title_height() : 0u;
      int32_t pad = use_aguas_v2() ? 20 : 0;
      if (!render_rect_intersects_clip(win->frame.x - pad,
                                       win->frame.y - (int32_t)th - pad,
                                       win->frame.width + (uint32_t)(pad * 2),
                                       win->frame.height + th + (uint32_t)(pad * 2) + 8u)) {
        continue;
      }
      if (render_window_occluded(win)) continue;
      render_service();
      if (!render_skip_window_paint && win->on_paint && !use_aguas_v2()) {
        win->on_paint(win);
        win->content_dirty = 0u;
      }
      render_service();

      if (use_aguas_v2() && win->decorated &&
          (win->focused || win->z_order + 2u >= max_z)) {
        struct gui_surface surf = {buf, comp_width, comp_height, buf_stride * 4u};
        struct gui_rect wbox = {win->frame.x, win->frame.y - (int32_t)th,
                                win->frame.width, win->frame.height + th};
        const struct gui_rect *clip = render_clip_enabled ? &render_clip : NULL;
        const struct gui_theme_v2 *t2 = comp2_theme();
        comp2_draw_shadow(&surf, clip, &wbox, win->corner_radius,
                          win->focused ? 6 : 4, win->focused ? 18u : 12u,
                          t2->shadow_rgb, win->focused ? 46u : 25u);
      }

      render_window_decoration(win, buf, buf_stride);
      blit_window_body(win, buf, buf_stride);
      if (win->decorated || win->corner_radius != 0u) {
        render_window_outline(win, buf, buf_stride);
      }
    }
  }

  /* Paint translucent floating shell overlays (Menu Bar, Dock, Dock Preview,
   * Capy Menu, Control Center, CapySearch, Workspaces) over desktop + windows
   * so backdrop blur samples real content behind them. */
  if (comp_shell_overlay_paint_cb) {
    struct gui_surface shell = {buf, comp_width, comp_height, buf_stride * 4u};
    render_service();
    comp_shell_overlay_paint_cb(&shell);
    render_service();
  }
}

static void compose_scene_rect(uint32_t *buf, uint32_t buf_stride,
                               const struct gui_rect *rect) {
  if (!rect || rect->width == 0u || rect->height == 0u) return;
  render_clip = *rect;
  render_clip_enabled = 1;
  compose_scene(buf, buf_stride);
  render_clip_enabled = 0;
}

static void present_row(uint32_t *dst, const uint32_t *src, size_t count) {
#if defined(__x86_64__)
  while (count >= 4u) {
    __asm__ volatile("movdqu (%0), %%xmm0; movdqu %%xmm0, (%1)"
                     :
                     : "r"(src), "r"(dst)
                     : "xmm0", "memory");
    dst += 4;
    src += 4;
    count -= 4;
  }
#endif
  while (count--) *dst++ = *src++;
}

static void present_backbuffer_rect(const struct gui_rect *rect) {
  int32_t x0 = rect->x;
  int32_t y0 = rect->y;
  int32_t x1 = x0 + (int32_t)rect->width;
  int32_t y1 = y0 + (int32_t)rect->height;
  const uint32_t front_stride = comp_pitch / 4u;
  struct gui_rect cbox;
  current_cursor_box(&cbox);

  if (x0 < 0) x0 = 0;
  if (y0 < 0) y0 = 0;
  if (x1 > (int32_t)comp_width) x1 = (int32_t)comp_width;
  if (y1 > (int32_t)comp_height) y1 = (int32_t)comp_height;
  if (x0 >= x1 || y0 >= y1) return;

  for (int32_t y = y0; y < y1;) {
    render_service();
    int32_t end = y + 16 < y1 ? y + 16 : y1;
    int cursor_overlaps = comp_cursor_valid &&
        cbox.x < x1 && (int64_t)cbox.x + (int64_t)cbox.width > x0 &&
        cbox.y < end && (int64_t)cbox.y + (int64_t)cbox.height > y;
    if (cursor_overlaps) comp_cursor_erase();
    for (; y < end; ++y) {
      present_row(comp_fb + (size_t)y * front_stride + x0,
                  comp_backbuffer + (size_t)y * comp_backbuffer_stride + x0,
                  (size_t)(x1 - x0));
    }
    if (cursor_overlaps) comp_cursor_draw();
  }
}

void compositor_render(void) {
  uint32_t front_stride = comp_pitch / 4u;
  uint32_t smoke_dirty_rect_count = 0u;
  int smoke_partial_frame = 0;
  if (!comp_fb || front_stride == 0u) return;
  if (!comp_scene_dirty) return;

#ifndef UNIT_TEST
  uint64_t t0 = x64_timebase_now_us();
  render_frame_t0 = t0;
#endif
  render_deferred_dirty = 0;

  if (comp_backbuffer) {
    int full_present = comp_full_redraw_pending || comp_dirty_rect_count == 0u;
    if (full_present) {
      render_skip_window_paint = 0;
      compose_scene(comp_backbuffer, comp_backbuffer_stride);
      const struct gui_rect screen = {0, 0, comp_width, comp_height};
      present_backbuffer_rect(&screen);
      comp2_buffers_present(&screen, 1u, 1);
      comp_stats.full_frames_presented++;
    } else {
      smoke_partial_frame = 1;
      smoke_dirty_rect_count = comp_dirty_rect_count;
      comp_stats.partial_frames_presented++;
      comp_stats.dirty_rects_presented += comp_dirty_rect_count;
      render_skip_window_paint = 0;
      if (use_aguas_v2()) {
        uint32_t max_z = 0u;
        for (int i = 0; i < COMPOSITOR_MAX_WINDOWS; i++) {
          if (comp_windows[i].id && comp_windows[i].visible &&
              comp_windows[i].z_order > max_z) {
            max_z = comp_windows[i].z_order;
          }
        }
        render_paint_dirty_aguas(max_z, 1);
      } else {
        for (int i = 0; i < COMPOSITOR_MAX_WINDOWS; i++) {
          struct gui_window *win = &comp_windows[i];
          if (win->id && win->visible && win->surface.pixels && win->on_paint &&
              render_window_intersects_damage(win)) {
            render_service();
            win->on_paint(win);
            win->content_dirty = 0u;
            render_service();
          }
        }
      }
      render_skip_window_paint = 1;
      if (comp_cursor_valid && render_cursor_overlaps_damage())
        ++comp_stats.cursor_erases_partial;
      for (uint32_t i = 0u; i < comp_dirty_rect_count; ++i) {
        compose_scene_rect(comp_backbuffer, comp_backbuffer_stride,
                           &comp_dirty_rects[i]);
        present_backbuffer_rect(&comp_dirty_rects[i]);
      }
      comp2_buffers_present(comp_dirty_rects, comp_dirty_rect_count, 0);
      render_skip_window_paint = 0;
    }
  } else {
    render_skip_window_paint = 0;
    comp_cursor_suspend();
    compose_scene(comp_fb, front_stride);
    comp_cursor_resume();
    comp_stats.full_frames_presented++;
  }

  comp_scene_dirty = 0;
  comp_dirty_rect_count = 0;
  comp_full_redraw_pending = 0;
  if (render_deferred_dirty) {
    render_deferred_dirty = 0;
    comp_dirty_append_rect(&render_deferred_rect);
  }
  comp_stats.frames_rendered++;
  comp_record_present_tick();
#ifndef UNIT_TEST
  uint64_t paint_us = x64_timebase_now_us() - t0;
  comp2_metrics_record_paint(paint_us, paint_us > 16667u ? 1 : 0);
#endif
  if (compositor_damage_smoke_try_latch_global(smoke_dirty_rect_count,
                                               smoke_partial_frame)) {
    compositor_damage_smoke_emit_marker();
  }
}

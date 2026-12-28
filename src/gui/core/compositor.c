/*
 * src/gui/core/compositor.c
 *
 * Window lifecycle owner + storage definitions for the shared
 * compositor state. Theme palette is in `compositor_theme.c`;
 * scene composition + cursor rendering is in `compositor_render.c`.
 * The split happened on 2026-05-02 (Etapa 2 audit) when the
 * original monolithic file crossed the 900-line layout-audit cap.
 *
 * This TU owns:
 *   - All shared state (`comp_fb`, `comp_backbuffer`, palette,
 *     `comp_windows[]`, etc.) - defined here, declared `extern`
 *     in `internal/compositor_internal.h`.
 *   - Window CRUD: create / destroy / show / hide / focus / move
 *     / resize / set_title / invalidate.
 *   - Hit-testing helpers: `compositor_window_at`,
 *     `compositor_focused_window`, `compositor_hit_close_button`.
 *   - Stats accessor and wallpaper setter.
 *   - Lifecycle: init / shutdown.
 */

#include "internal/compositor_internal.h"
#include "gui/core/internal/compositor_v2_internal.h"
#include "gui/compositor_v2.h"
#include "gui/event.h"
#include "gui/compositor_smoke.h"
#include "kernel/scheduler.h"
#include "memory/kmem.h"
#include "util/kstring.h"
#include <stddef.h>

/* === Shared state storage (definitions for extern in internal hdr) ===== */
uint32_t *comp_fb = NULL;
uint32_t *comp_backbuffer = NULL;
uint32_t  comp_width = 0;
uint32_t  comp_height = 0;
uint32_t  comp_pitch = 0;
uint32_t  comp_backbuffer_stride = 0;
uint32_t  comp_wallpaper = 0x002244;
struct gui_window comp_windows[COMPOSITOR_MAX_WINDOWS];
struct compositor_stats comp_stats;
struct gui_theme_palette g_theme = {
  0x000A1713, 0x00111B18, 0x00213A31, 0x0000A651, 0x00314F44, 0x00E9F8E7,
  0x0092B7A6, 0x0000C364, 0x00213A31, 0x000A1713, 0x00111B18, 0x00E9F8E7,
  0x00213A31, 0x00111B18, 0x00E9F8E7, 1
};
void (*comp_desktop_paint_cb)(struct gui_surface *) = NULL;
void (*comp_shell_overlay_paint_cb)(struct gui_surface *) = NULL;
int      comp_scene_dirty = 1;
int      comp_cursor_valid = 0;
int32_t  comp_cursor_x = 0;
int32_t  comp_cursor_y = 0;
/* Etapa F4 cursors (2026-05-03): kind atual do cursor. */
uint8_t  comp_cursor_kind_active = (uint8_t)COMP_CURSOR_ARROW;
uint8_t  comp_cursor_kind_rendered = (uint8_t)COMP_CURSOR_ARROW;

/* A delayed ring-3 window handle must never resolve to a window from a new
 * desktop session. Window IDs therefore survive compositor restarts. */
static uint32_t next_window_id = 1;
static int g_using_v2_buffers = 0;
static uint8_t comp_active_workspace = 0u;

/* === Shared helpers (declared extern in internal hdr) ================== */
void comp_memset32(uint32_t *dst, uint32_t val, size_t count) {
  for (size_t i = 0; i < count; i++) dst[i] = val;
}

void comp_copy_pixels(uint32_t *dst, const uint32_t *src, size_t pixels) {
  comp2_copy_pixels_sse2(dst, src, pixels);
}

int comp_streq(const char *a, const char *b) {
  size_t i = 0;
  if (!a || !b) return 0;
  while (a[i] && b[i]) {
    if (a[i] != b[i]) return 0;
    i++;
  }
  return a[i] == b[i];
}

uint32_t comp_window_title_height(void) {
  if (comp_width < 640u || comp2_theme()->shell_mode == CAPY_SHELL_CLASSIC) {
    return 24u;
  }
  return 40u;
}

void comp_window_button_rect(const struct gui_window *win, int index,
                             int32_t *out_x, int32_t *out_y,
                             int32_t *out_size) {
  uint32_t title_h = comp_window_title_height();
  if (title_h >= 36u) {
    int32_t btn_size = 24;
    int32_t btn_y = win->frame.y - (int32_t)title_h +
                    ((int32_t)title_h - btn_size) / 2;
    /* Leave the top-left grip free. Logical indices are close, max, min. */
    int32_t slot = index == 0 ? 0 : (index == 2 ? 1 : 2);
    int32_t btn_x = win->frame.x + 16 + slot * btn_size;
    if (out_x) *out_x = btn_x;
    if (out_y) *out_y = btn_y;
    if (out_size) *out_size = btn_size;
    return;
  }
  int32_t btn_size = (int32_t)title_h - 6;
  int32_t btn_x = win->frame.x + (int32_t)win->frame.width -
                  (index + 1) * btn_size - (index + 1) * 4;
  int32_t btn_y = win->frame.y - (int32_t)title_h + 3;
  if (out_x) *out_x = btn_x;
  if (out_y) *out_y = btn_y;
  if (out_size) *out_size = btn_size;
}

/* Returns 1 if (col,row) - both relative to the window's top-left,
 * including the title bar height - lies inside the rounded
 * rectangle of total size (w, total_h). */
int comp_window_pixel_inside(uint32_t col, uint32_t row,
                             uint32_t w, uint32_t total_h, uint32_t r) {
  int in_left  = (col < r);
  int in_right = (col + r >= w);
  int in_top    = (row < r);
  int in_bot    = (row + r >= total_h);
  if (!(in_left || in_right) || !(in_top || in_bot)) return 1;
  int32_t dx, dy;
  if (in_top) {
    dy = (int32_t)((r - 1u) - row);
  } else {
    dy = (int32_t)(row - (total_h - r));
  }
  if (in_left) {
    dx = (int32_t)((r - 1u) - col);
  } else {
    dx = (int32_t)(col - (w - r));
  }
  /* Strict-less, so the perimeter pixel just outside the disc is
   * masked. Comparing against `(r-1)*(r-1)` would over-trim. */
  return (dx * dx + dy * dy) < (int32_t)(r * r);
}

int compositor_needs_render(void) {
  return (comp_scene_dirty || comp2_anim_needs_frame()) ? 1 : 0;
}

void comp_request_scene_redraw(void) {
  comp_scene_dirty = 1;
  comp_dirty_mark_full_redraw();
  comp_stats.dirty_rects++;
}

struct gui_window *comp_find_window(uint32_t id) {
  for (int i = 0; i < COMPOSITOR_MAX_WINDOWS; i++) {
    if (comp_windows[i].id == id) return &comp_windows[i];
  }
  return NULL;
}

/* === Private helpers (this TU only) ==================================== */
static void comp_strcpy(char *dst, const char *src, size_t max) {
  size_t i = 0;
  while (i + 1 < max && src && src[i]) {
    dst[i] = src[i];
    i++;
  }
  if (max != 0) dst[i] = '\0';
}

static int window_is_overlay(const struct gui_window *win) {
  return win && !win->decorated && !win->movable && !win->resizable;
}

static uint32_t *alloc_surface(uint32_t w, uint32_t h) {
  size_t pixels = (size_t)w * (size_t)h;
  if (w == 0 || h == 0 || pixels == 0) return NULL;
  /* Fail closed on absurd dimensions: keeps w*h*4 well inside size_t so
   * the allocation can never wrap to an undersized buffer that callers
   * would then treat as w*h pixels (out-of-bounds surface). */
  if (w > COMPOSITOR_MAX_SURFACE_DIM || h > COMPOSITOR_MAX_SURFACE_DIM)
    return NULL;
  return (uint32_t *)kmalloc(pixels * sizeof(uint32_t));
}

static void free_surface(uint32_t *pixels) {
  if (pixels) kfree(pixels);
}

static int clip_rect_to_screen(const struct gui_rect *rect,
                               struct gui_rect *out) {
  int64_t x0;
  int64_t y0;
  int64_t x1;
  int64_t y1;
  if (!rect || !out || rect->width == 0u || rect->height == 0u) return 0;
  x0 = rect->x;
  y0 = rect->y;
  x1 = (int64_t)rect->x + (int64_t)rect->width;
  y1 = (int64_t)rect->y + (int64_t)rect->height;
  if (x0 < 0) x0 = 0;
  if (y0 < 0) y0 = 0;
  if (x1 > (int32_t)comp_width) x1 = (int32_t)comp_width;
  if (y1 > (int32_t)comp_height) y1 = (int32_t)comp_height;
  if (x0 >= x1 || y0 >= y1) return 0;
  out->x = (int32_t)x0;
  out->y = (int32_t)y0;
  out->width = (uint32_t)(x1 - x0);
  out->height = (uint32_t)(y1 - y0);
  return 1;
}

static void reset_window_slot(struct gui_window *win) {
  if (!win) return;
  win->id = 0;
  win->title[0] = '\0';
  win->frame.x = 0;
  win->frame.y = 0;
  win->frame.width = 0;
  win->frame.height = 0;
  win->surface.pixels = NULL;
  win->surface.width = 0;
  win->surface.height = 0;
  win->surface.pitch = 0;
  win->z_order = 0;
  win->visible = 0;
  win->focused = 0;
  win->decorated = 1;
  win->resizable = 1;
  win->movable = 1;
  /* Etapa F4 minimize/maximize+cursors (2026-05-03): reset slot. */
  win->minimized = 0;
  win->maximized = 0;
  win->saved_frame.x = 0;
  win->saved_frame.y = 0;
  win->saved_frame.width = 0;
  win->saved_frame.height = 0;
  win->loading = 0;
  win->capture_mouse = 0;
  win->corner_radius = 0;
  win->bg_color = 0;
  win->border_color = 0;
  win->user_data = NULL;
  win->on_paint = NULL;
  win->on_close = NULL;
  win->on_resize = NULL;
  win->on_focus = NULL;
  win->on_blur = NULL;
  win->on_key = NULL;
  win->on_key_up = NULL;
  win->on_mouse = NULL;
  win->on_scroll = NULL;
  win->on_timer = NULL;
  win->on_hover = NULL;
  win->on_context_menu = NULL;
  win->on_cursor_hint = NULL;
  win->gfx_owner_pid = 0;
  win->workspace_id = 0;
  win->is_private = 0;
  win->glass_style = 0;
  win->app_plaque_id = 0;
  win->generation = 0;
  win->owner_container_id = 0;
}

static void release_window(struct gui_window *win, int notify_close) {
  void (*on_close)(struct gui_window *win) = NULL;
  if (!win || !win->id) return;
  gui_event_discard_window(win->id);
  if (notify_close && win->on_close) {
    on_close = win->on_close;
    win->on_close = NULL;
    on_close(win);
  }
  if (win->surface.pixels) {
    free_surface(win->surface.pixels);
  }
  reset_window_slot(win);
}

void compositor_init(uint32_t *framebuffer, uint32_t width, uint32_t height,
                     uint32_t pitch) {
  scheduler_preempt_disable();
  compositor_shutdown();

  comp_fb = framebuffer;
  comp_width = width;
  comp_height = height;
  comp_pitch = pitch;
  comp_backbuffer_stride = pitch / 4;
  if (comp_backbuffer_stride < comp_width) comp_backbuffer_stride = comp_width;
  g_using_v2_buffers = 0;
  if (width >= 640u) {
    capy_compositor_v2_init(width, height, pitch);
    if (comp2_buffers_configure(width, height, pitch, framebuffer)) {
      comp_backbuffer = comp2_buffers_write_ptr();
      comp_backbuffer_stride = comp2_buffers_stride_pixels();
      g_using_v2_buffers = 1;
    }
  }
  if (!comp_backbuffer && comp_backbuffer_stride != 0 && comp_height != 0) {
    comp_backbuffer = alloc_surface(comp_backbuffer_stride, comp_height);
  }

  compositor_apply_theme(NULL, width, height);

  comp_stats.window_count = 0;
  comp_stats.visible_count = 0;
  comp_stats.frames_rendered = 0;
  comp_stats.dirty_rects = 0;
  comp_stats.full_frames_presented = 0;
  comp_stats.partial_frames_presented = 0;
  comp_stats.dirty_rects_presented = 0;
  comp_stats.cursor_erases_partial = 0;
  comp_scene_dirty = 1;
  comp_dirty_mark_full_redraw();
  comp_cursor_reset();
  comp_cursor_x = 0;
  comp_cursor_y = 0;
  comp2_anim_reset();
  compositor_damage_smoke_global_reset();
  scheduler_preempt_enable();
}

int compositor_resize_display(uint32_t *framebuffer, uint32_t width,
                              uint32_t height, uint32_t pitch) {
  return comp2_resize_display(framebuffer, width, height, pitch);
}

void compositor_shutdown(void) {
  /* The timer must not switch to a graphical client or reap its process
   * while the desktop is tearing down windows and their surfaces. */
  scheduler_preempt_disable();
  compositor_set_service_hook(NULL);
  for (int i = 0; i < COMPOSITOR_MAX_WINDOWS; i++) {
    release_window(&comp_windows[i], 1);
  }

  if (g_using_v2_buffers) {
    capy_compositor_v2_shutdown();
    comp_backbuffer = NULL;
    g_using_v2_buffers = 0;
  } else if (comp_backbuffer) {
    free_surface(comp_backbuffer);
    comp_backbuffer = NULL;
  }

  comp_fb = NULL;
  comp_width = 0;
  comp_height = 0;
  comp_pitch = 0;
  comp_backbuffer_stride = 0;
  comp_stats.window_count = 0;
  comp_stats.visible_count = 0;
  comp_stats.frames_rendered = 0;
  comp_stats.dirty_rects = 0;
  comp_stats.full_frames_presented = 0;
  comp_stats.partial_frames_presented = 0;
  comp_stats.dirty_rects_presented = 0;
  comp_stats.cursor_erases_partial = 0;
  comp_desktop_paint_cb = NULL;
  comp_shell_overlay_paint_cb = NULL;
  comp_scene_dirty = 1;
  comp_dirty_mark_full_redraw();
  comp_cursor_reset();
  comp_cursor_x = 0;
  comp_cursor_y = 0;
  comp2_anim_reset();
  compositor_damage_smoke_global_reset();
  scheduler_preempt_enable();
}

struct gui_window *compositor_create_window(const char *title, int32_t x,
                                            int32_t y, uint32_t w, uint32_t h) {
  for (int i = 0; i < COMPOSITOR_MAX_WINDOWS; i++) {
    if (comp_windows[i].id == 0) {
      struct gui_window *win = &comp_windows[i];
      uint32_t *pixels = NULL;
      win->id = next_window_id++;
      comp_strcpy(win->title, title ? title : "Window", 64);
      win->frame.x = x;
      win->frame.y = y;
      win->frame.width = w;
      win->frame.height = h;
      pixels = alloc_surface(w, h);
      if (!pixels) {
        win->id = 0;
        return NULL;
      }
      win->surface.width = w;
      win->surface.height = h;
      win->surface.pitch = w * 4;
      win->surface.pixels = pixels;
      comp_memset32(win->surface.pixels, g_theme.window_bg, (size_t)w * h);
      win->z_order = comp_stats.window_count;
      win->visible = 0;
      win->focused = 0;
      win->decorated = 1;
      win->resizable = 1;
      win->movable = 1;
      /* Etapa F4 minimize/maximize+cursors (2026-05-03): novos
       * campos de estado de janela. */
      win->minimized = 0;
      win->maximized = 0;
      win->saved_frame = win->frame;
      win->loading = 0;
      /* Etapa UX W7-ish (2026-05-03): default rounded corners para
       * janelas decoradas (8 px). Overlays sao criados decorated=1
       * pelo compositor mas o caller pode setar decorated=0 + ajustar
       * corner_radius depois (p/ menu popup, context menu, etc.). */
      win->corner_radius =
          (comp_width >= 640u && comp2_theme()->shell_mode == CAPY_SHELL_AGUAS)
              ? 18u
              : COMP_WINDOW_CORNER_RADIUS;
      win->workspace_id = comp_active_workspace;
      win->is_private = 0u;
      win->glass_style = 0u;
      win->app_plaque_id = 0u;
      win->generation++;
      win->owner_container_id = 0u;
      win->content_dirty = 1u;
      win->bg_color = g_theme.window_bg;
      win->border_color = g_theme.window_border;
      win->user_data = NULL;
      win->on_paint = NULL;
      win->on_close = NULL;
      win->on_resize = NULL;
      win->on_focus = NULL;
      win->on_blur = NULL;
      win->on_key = NULL;
      win->on_key_up = NULL;
      win->on_mouse = NULL;
      win->on_scroll = NULL;
      win->on_timer = NULL;
      win->on_hover = NULL;
      win->on_context_menu = NULL;
      win->on_cursor_hint = NULL;
      /* Etapa 7 / Slice 7.5 (alpha.305): every window created through THIS
       * function (the only path in-kernel apps use) is NOT ring-3-owned by
       * default. gfx_backend_win_create (kernel/syscall_gfx_init.c) sets this
       * nonzero right after this call returns, for windows it creates on
       * behalf of a ring-3 process. Explicit reset matters because
       * comp_windows[] slots are reused (this loop finds the first free
       * `id == 0` slot), so a stale nonzero value from a previous ring-3
       * owner must not leak onto the next (possibly in-kernel-app) window
       * created in the same slot. */
      win->gfx_owner_pid = 0u;
      /* Slots are reused (this loop finds the first free id==0 slot), so
       * every field that a previous owner could have set nonzero must be
       * reset here or it leaks onto the next window in the same slot.
       * reset_window_slot() zeroes capture_mouse; create must match it or a
       * window reused from an app that captured the mouse (e.g. file manager)
       * would keep capturing input. */
      win->capture_mouse = 0;
      comp_stats.window_count++;
      return win;
    }
  }
  return NULL;
}

void compositor_destroy_window(uint32_t window_id) {
  struct gui_window *win = comp_find_window(window_id);
  if (!win) return;
  comp2_anim_start_close(win);
  gui_event_discard_window(window_id);
  if (win->focused) gui_event_push_window_blur(window_id, 0);
  gui_event_push_window_close(window_id, 0);
  /* Notify the app so it can clean up widgets and state. This is a
   * safety net — the desktop click handler already calls on_close
   * before reaching here, but direct callers might skip it. */
  if (win->on_close) {
    win->on_close(win);
    win->on_close = NULL; /* prevent double-call */
  }
  if (win->surface.pixels) {
    free_surface(win->surface.pixels);
    win->surface.pixels = NULL;
  }
  if (win->visible && comp_stats.visible_count > 0) comp_stats.visible_count--;
  win->id = 0;
  win->visible = 0;
  win->focused = 0;
  win->user_data = NULL;
  if (comp_stats.window_count > 0) comp_stats.window_count--;
  comp_request_scene_redraw();
}

void compositor_show_window(uint32_t window_id) {
  struct gui_window *win = comp_find_window(window_id);
  if (!win) return;
  /* Etapa F4 minimize/maximize (2026-05-03): show implicitamente
   * cancela o estado minimized, pois o usuario esta restaurando
   * a janela (e.g. clique no item do taskbar). */
  win->minimized = 0;
  if (win->visible) {
    /* Ja visivel; apenas garantia do flag minimized=0 acima. */
    return;
  }
  if (win->decorated && comp_width >= 640u &&
      comp2_theme()->shell_mode == CAPY_SHELL_AGUAS) {
    int32_t min_y = (int32_t)(32u + comp_window_title_height());
    if (win->frame.y < min_y) win->frame.y = min_y;
  }
  win->visible = 1;
  win->content_dirty = 1u;
  comp_stats.visible_count++;
  if (win->decorated) comp2_anim_start_open(win->id);
  comp_request_scene_redraw();
}

void compositor_hide_window(uint32_t window_id) {
  struct gui_window *win = comp_find_window(window_id);
  if (!win || !win->visible) return;
  win->visible = 0;
  if (comp_stats.visible_count > 0) comp_stats.visible_count--;
  if (win->focused) {
    win->focused = 0;
    gui_event_push_window_blur(window_id, 0);
  }
  comp_request_scene_redraw();
}

void compositor_focus_window(uint32_t window_id) {
  struct gui_window *target = comp_find_window(window_id);
  uint32_t previous_focused = 0;
  uint32_t top_z = 0;
  if (!target) return;
  if (!target->visible || target->minimized) return;

  for (int i = 0; i < COMPOSITOR_MAX_WINDOWS; i++) {
    if (!comp_windows[i].id || window_is_overlay(&comp_windows[i])) continue;
    if (comp_windows[i].z_order > top_z) top_z = comp_windows[i].z_order;
  }

  if (!window_is_overlay(target) && target->z_order < top_z) {
    for (int i = 0; i < COMPOSITOR_MAX_WINDOWS; i++) {
      if (!comp_windows[i].id || &comp_windows[i] == target || window_is_overlay(&comp_windows[i]))
        continue;
      if (comp_windows[i].z_order > target->z_order) comp_windows[i].z_order--;
    }
    target->z_order = top_z;
  }

  for (int i = 0; i < COMPOSITOR_MAX_WINDOWS; i++) {
    if (comp_windows[i].id && comp_windows[i].focused) {
      previous_focused = comp_windows[i].id;
      break;
    }
  }

  for (int i = 0; i < COMPOSITOR_MAX_WINDOWS; i++) {
    int should_focus = (comp_windows[i].id == window_id) ? 1 : 0;
    if (comp_windows[i].id && comp_windows[i].focused != should_focus) {
      comp_windows[i].content_dirty = 1u;
    }
    comp_windows[i].focused = should_focus;
  }

  if (previous_focused != window_id) {
    if (previous_focused) gui_event_push_window_blur(previous_focused, 0);
    gui_event_push_window_focus(window_id, 0);
  }
  comp_request_scene_redraw();
}

void compositor_move_window(uint32_t window_id, int32_t x, int32_t y) {
  struct gui_window *win = comp_find_window(window_id);
  if (!win) return;
  if (win->frame.x == x && win->frame.y == y) return;
  win->frame.x = x;
  win->frame.y = y;
  comp_request_scene_redraw();
}

void compositor_resize_window(uint32_t window_id, uint32_t w, uint32_t h) {
  struct gui_window *win = comp_find_window(window_id);
  uint32_t *pixels = NULL;
  if (!win || !win->resizable) return;
  if (win->frame.width == w && win->frame.height == h) return;
  pixels = alloc_surface(w, h);
  if (!pixels) return;
  comp_memset32(pixels, win->bg_color, (size_t)w * h);
  if (win->surface.pixels && win->surface.width > 0u && win->surface.height > 0u) {
    uint32_t copy_w = win->surface.width < w ? win->surface.width : w;
    uint32_t copy_h = win->surface.height < h ? win->surface.height : h;
    uint32_t src_stride = win->surface.pitch / 4u;
    if (src_stride < win->surface.width) src_stride = win->surface.width;
    for (uint32_t row = 0u; row < copy_h; ++row) {
      const uint32_t *src = win->surface.pixels + (size_t)row * src_stride;
      uint32_t *dst = pixels + (size_t)row * w;
      for (uint32_t col = 0u; col < copy_w; ++col) dst[col] = src[col];
    }
  }
  free_surface(win->surface.pixels);
  win->frame.width = w;
  win->frame.height = h;
  win->surface.width = w;
  win->surface.height = h;
  win->surface.pitch = w * 4;
  win->surface.pixels = pixels;
  win->content_dirty = 1u;
  gui_event_push_window_resize(window_id, (int32_t)w, (int32_t)h, 0);
  if (win->on_resize) win->on_resize(win, w, h);
  comp_request_scene_redraw();
}

void compositor_set_title(uint32_t window_id, const char *title) {
  struct gui_window *win = comp_find_window(window_id);
  if (!win || !title) return;
  comp_strcpy(win->title, title, 64);
  comp_request_scene_redraw();
}

void compositor_invalidate(uint32_t window_id) {
  struct gui_window *win = comp_find_window(window_id);
  struct gui_rect local;
  struct gui_rect dirty;
  if (!win) return;
  win->content_dirty = 1u;
  gui_event_push_paint(window_id, 0);
  local.x = 0;
  local.y = 0;
  local.width = win->surface.width;
  local.height = win->surface.height;
  if (!comp_window_rect_to_screen(win, &local, &dirty)) {
    comp_request_scene_redraw();
    return;
  }
  comp_dirty_append_rect(&dirty);
}

void compositor_invalidate_rect(uint32_t window_id, struct gui_rect *rect) {
  struct gui_window *win = comp_find_window(window_id);
  struct gui_rect dirty;
  if (!win) return;
  if (!rect) {
    compositor_invalidate(window_id);
    return;
  }
  if (rect->width == 0u || rect->height == 0u) return;
  win->content_dirty = 1u;
  if (!comp_window_rect_to_screen(win, rect, &dirty)) {
    return;
  }
  gui_event_push_paint(window_id, 0);
  comp_dirty_append_rect(&dirty);
}

void compositor_invalidate_desktop_rect(const struct gui_rect *rect) {
  struct gui_rect dirty;
  if (!rect) {
    compositor_invalidate_all();
    return;
  }
  if (!clip_rect_to_screen(rect, &dirty)) return;
  comp_dirty_append_rect(&dirty);
}

/* Etapa UX W7-ish (2026-05-03): redraw global. Util para o
 * desktop_icons (que pinta no surface do wallpaper, nao em uma
 * janela com id). */
void compositor_invalidate_all(void) {
  comp_request_scene_redraw();
}

void comp_mark_all_windows_dirty(void) {
  for (int i = 0; i < COMPOSITOR_MAX_WINDOWS; i++) {
    if (comp_windows[i].id) comp_windows[i].content_dirty = 1u;
  }
}

/* === Hit-test + queries =============================================== */

struct gui_window *compositor_window_at(int32_t x, int32_t y) {
  struct gui_window *top = NULL;
  uint32_t top_z = 0;
  for (int i = 0; i < COMPOSITOR_MAX_WINDOWS; i++) {
    struct gui_window *w = &comp_windows[i];
    int32_t win_top = w->frame.y - (w->decorated ? (int32_t)comp_window_title_height() : 0);
    int32_t bottom = w->frame.y + (int32_t)w->frame.height;
    if (!w->id || !w->visible) continue;
    if (x >= w->frame.x && x < w->frame.x + (int32_t)w->frame.width &&
        y >= win_top && y < bottom) {
      if (!top || w->z_order >= top_z) {
        top = w;
        top_z = w->z_order;
      }
    }
  }
  return top;
}

struct gui_window *compositor_focused_window(void) {
  for (int i = 0; i < COMPOSITOR_MAX_WINDOWS; i++) {
    if (comp_windows[i].id && comp_windows[i].focused) return &comp_windows[i];
  }
  return NULL;
}

struct gui_window *compositor_get_window(uint32_t window_id) {
  return comp_find_window(window_id);
}

struct gui_window *compositor_find_window_by_title(const char *title) {
  int i;
  if (!title || !title[0]) return NULL;
  for (i = 0; i < COMPOSITOR_MAX_WINDOWS; ++i) {
    if (comp_windows[i].id != 0u && comp_streq(comp_windows[i].title, title)) {
      return &comp_windows[i];
    }
  }
  return NULL;
}

int compositor_window_exists(uint32_t window_id) {
  return comp_find_window(window_id) ? 1 : 0;
}

void compositor_stats_get(struct compositor_stats *out) {
  if (out) *out = comp_stats;
}

void compositor_latency_reset(void) {
  comp_stats.last_frame_delta_us = 0;
  comp_stats.max_frame_delta_us = 0;
  comp_stats.frame_stalls_over_50ms = 0;
}

void compositor_screen_size(uint32_t *out_w, uint32_t *out_h) {
  if (out_w) *out_w = comp_width;
  if (out_h) *out_h = comp_height;
}

uint32_t compositor_window_title_height(void) {
  return comp_window_title_height();
}

uint32_t compositor_max_windows(void) {
  return COMPOSITOR_MAX_WINDOWS;
}

struct gui_window *compositor_window_at_index(uint32_t index) {
  if (index >= COMPOSITOR_MAX_WINDOWS) return NULL;
  if (comp_windows[index].id == 0u) return NULL;
  return &comp_windows[index];
}

uint8_t compositor_active_workspace(void) {
  return comp_active_workspace;
}

void compositor_set_active_workspace(uint8_t ws) {
  if (ws > 3u) ws = 3u;
  if (comp_active_workspace == ws) return;
  uint8_t old_ws = comp_active_workspace;
  comp_active_workspace = ws;
  comp2_anim_start_workspace_slide(old_ws, ws);
  for (int i = 0; i < COMPOSITOR_MAX_WINDOWS; i++) {
    struct gui_window *w = &comp_windows[i];
    if (!w->id || !w->decorated) continue;
    int should_show = (!w->minimized && w->workspace_id == ws) ? 1 : 0;
    if (should_show != w->visible) {
      w->visible = should_show;
      if (should_show) comp_stats.visible_count++;
      else if (comp_stats.visible_count > 0u) {
        comp_stats.visible_count--;
        if (w->focused) w->focused = 0;
      }
    }
  }
  comp_request_scene_redraw();
}

void compositor_set_wallpaper(uint32_t color) {
  if (comp_wallpaper == color) return;
  comp_wallpaper = color;
  comp_request_scene_redraw();
}

void compositor_set_desktop_callback(void (*callback)(struct gui_surface *)) {
  comp_desktop_paint_cb = callback;
  comp_request_scene_redraw();
}

void compositor_set_shell_overlay_callback(void (*callback)(struct gui_surface *)) {
  comp_shell_overlay_paint_cb = callback;
  comp_request_scene_redraw();
}

int compositor_hit_close_button(struct gui_window *win, int32_t x, int32_t y) {
  if (!win || !win->decorated) return 0;
  int32_t btn_x = 0, btn_y = 0, btn_size = 0;
  comp_window_button_rect(win, 0, &btn_x, &btn_y, &btn_size);
  return (x >= btn_x && x < btn_x + btn_size &&
          y >= btn_y && y < btn_y + btn_size);
}

int compositor_hit_maximize_button(struct gui_window *win,
                                    int32_t x, int32_t y) {
  if (!win || !win->decorated) return 0;
  int32_t btn_x = 0, btn_y = 0, btn_size = 0;
  comp_window_button_rect(win, 1, &btn_x, &btn_y, &btn_size);
  return (x >= btn_x && x < btn_x + btn_size &&
          y >= btn_y && y < btn_y + btn_size);
}

int compositor_hit_minimize_button(struct gui_window *win,
                                    int32_t x, int32_t y) {
  if (!win || !win->decorated) return 0;
  int32_t btn_x = 0, btn_y = 0, btn_size = 0;
  comp_window_button_rect(win, 2, &btn_x, &btn_y, &btn_size);
  return (x >= btn_x && x < btn_x + btn_size &&
          y >= btn_y && y < btn_y + btn_size);
}

void compositor_minimize_window(uint32_t window_id) {
  struct gui_window *win = comp_find_window(window_id);
  if (!win) return;
  comp2_anim_start_minimize(win);
  win->minimized = 1;
  if (win->visible) {
    win->visible = 0;
    if (comp_stats.visible_count > 0) comp_stats.visible_count--;
  }
  if (win->focused) {
    win->focused = 0;
    gui_event_push_window_blur(window_id, 0);
  }
  comp_request_scene_redraw();
}

/* Alterna entre maximize e restore. Quando maximizando, salva o
 * frame atual em `saved_frame`; quando restaurando, copia de volta.
 * O surface da janela e re-alocado pelo `compositor_resize_window`
 * (chamado para a nova largura/altura) -- isto significa que o
 * conteudo pintado anteriormente eh descartado e a janela precisa
 * receber on_paint novamente, o que ja e tratado pelo flag
 * comp_scene_dirty. */
void compositor_toggle_maximize_window(uint32_t window_id,
                                        uint32_t screen_w,
                                        uint32_t screen_h_avail) {
  struct gui_window *win = comp_find_window(window_id);
  if (!win) return;
  uint32_t title_h = comp_window_title_height();
  uint32_t top_bar =
      (comp_width >= 640u && comp2_theme()->shell_mode == CAPY_SHELL_AGUAS)
          ? 32u
          : 0u;
  if (!win->maximized) {
    /* Save + maximize. Garante margem do title bar e Menu Bar no topo. */
    win->saved_frame = win->frame;
    win->maximized = 1;
    win->frame.x = 0;
    win->frame.y = (int32_t)(top_bar + title_h);
    if (screen_h_avail <= top_bar + title_h) {
      screen_h_avail = top_bar + title_h + 100u;
    }
    compositor_resize_window(window_id, screen_w,
                             screen_h_avail - top_bar - title_h);
    win = comp_find_window(window_id); /* re-fetch (slot might have moved) */
    if (!win) return;
    win->frame.x = 0;
    win->frame.y = (int32_t)(top_bar + title_h);
  } else {
    win->maximized = 0;
    /* Restore. compositor_resize_window aloca novo surface da
     * largura/altura salvas; depois ajustamos a posicao. */
    compositor_resize_window(window_id, win->saved_frame.width,
                             win->saved_frame.height);
    win = comp_find_window(window_id);
    if (!win) return;
    win->frame.x = win->saved_frame.x;
    win->frame.y = win->saved_frame.y;
  }
  win->content_dirty = 1u;
  comp_request_scene_redraw();
}

void compositor_set_cursor(enum comp_cursor_kind kind) {
  if ((uint8_t)kind >= (uint8_t)COMP_CURSOR_KIND_COUNT) {
    kind = COMP_CURSOR_ARROW;
  }
  if ((uint8_t)kind == comp_cursor_kind_active) return;
  comp_cursor_kind_active = (uint8_t)kind;
}

enum comp_cursor_kind compositor_cursor_kind(void) {
  return (enum comp_cursor_kind)comp_cursor_kind_active;
}

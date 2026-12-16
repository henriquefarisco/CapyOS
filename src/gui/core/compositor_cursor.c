#include "internal/compositor_internal.h"
#include "gui/compositor_v2.h"
#ifndef UNIT_TEST
#include "arch/x86_64/timebase.h"
#include "drivers/gpu/virtio_gpu.h"
#include "drivers/gpu/vmware_svga.h"
#endif
#ifdef CAPYOS_DESKTOP_LOAD_SMOKE
#include "kernel/scheduler_work.h"
#endif

#define KENNEY_CURSOR_DIM 32

struct cursor_mask {
  uint16_t outline[COMP_CURSOR_HEIGHT];
  uint16_t fill[COMP_CURSOR_HEIGHT];
};

static const struct cursor_mask k_cursor_masks[6] = {
    /* ARROW */ {
        {0x8000, 0xC000, 0xE000, 0xF000, 0xF800, 0xFC00, 0xFE00, 0xFF00,
         0xFFC0, 0xFEE0, 0xF860, 0xD830, 0x8C30, 0x0630, 0x0630, 0x0000},
        {0x0000, 0x4000, 0x6000, 0x7000, 0x7800, 0x7C00, 0x7E00, 0x7C00,
         0x7800, 0x6800, 0x0800, 0x0C00, 0x0400, 0x0000, 0x0000, 0x0000}},
    /* TEXT (I-beam) */ {
        {0x3FFC, 0x0660, 0x0660, 0x0660, 0x0660, 0x0660, 0x0660, 0x0660,
         0x0660, 0x0660, 0x0660, 0x0660, 0x0660, 0x0660, 0x3FFC, 0x0000},
        {0x1FF8, 0x0240, 0x0240, 0x0240, 0x0240, 0x0240, 0x0240, 0x0240,
         0x0240, 0x0240, 0x0240, 0x0240, 0x0240, 0x0240, 0x1FF8, 0x0000}},
    /* RESIZE_H (<->) */ {
        {0x0000, 0x0000, 0x0000, 0x0810, 0x1818, 0x381C, 0x7FFE, 0xFFFF,
         0x7FFE, 0x381C, 0x1818, 0x0810, 0x0000, 0x0000, 0x0000, 0x0000},
        {0x0000, 0x0000, 0x0000, 0x0000, 0x0810, 0x1818, 0x3FFC, 0x7FFE,
         0x3FFC, 0x1818, 0x0810, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000}},
    /* RESIZE_V (^v) */ {
        {0x0180, 0x03C0, 0x07E0, 0x0FF0, 0x0180, 0x0180, 0x0180, 0x0180,
         0x0180, 0x0180, 0x0180, 0x0180, 0x0FF0, 0x07E0, 0x03C0, 0x0180},
        {0x0000, 0x0180, 0x03C0, 0x07E0, 0x0000, 0x0180, 0x0180, 0x0180,
         0x0180, 0x0180, 0x0180, 0x0000, 0x07E0, 0x03C0, 0x0180, 0x0000}},
    /* RESIZE_DIAG (\) */ {
        {0xE000, 0xF000, 0xF800, 0x3C00, 0x1E00, 0x0F00, 0x0780, 0x03C0,
         0x01E0, 0x00F0, 0x0078, 0x003C, 0x001F, 0x000F, 0x0007, 0x0000},
        {0x4000, 0x6000, 0x7000, 0x1800, 0x0C00, 0x0600, 0x0300, 0x0180,
         0x00C0, 0x0060, 0x0030, 0x0018, 0x000E, 0x0006, 0x0002, 0x0000}},
    /* LOADING */ {
        {0x7FFE, 0x7FFE, 0x300C, 0x1818, 0x0C30, 0x0660, 0x03C0, 0x0180,
         0x0180, 0x03C0, 0x0660, 0x0C30, 0x1818, 0x300C, 0x7FFE, 0x7FFE},
        {0x3FFC, 0x0000, 0x1008, 0x0810, 0x0420, 0x0240, 0x0180, 0x0000,
         0x0000, 0x0180, 0x0240, 0x0420, 0x0810, 0x1008, 0x0000, 0x3FFC}},
};

static uint32_t under_cursor[KENNEY_CURSOR_DIM][KENNEY_CURSOR_DIM];
static uint8_t under_cursor_mask[KENNEY_CURSOR_DIM][KENNEY_CURSOR_DIM];
static uint32_t *saved_fb;
static uint32_t saved_stride_px;
static uint32_t saved_screen_w;
static uint32_t saved_screen_h;
static int32_t saved_origin_x;
static int32_t saved_origin_y;
static uint32_t saved_w;
static uint32_t saved_h;
static int cursor_drawn;
static int cursor_suspend_depth;
static int cursor_pending_move;
static int32_t cursor_pending_x;
static int32_t cursor_pending_y;
static int cursor_vgpu_flush_suppressed = 0;
#ifndef UNIT_TEST
static uint64_t g_last_cursor_us;
#endif

void comp_cursor_set_vgpu_flush_suppressed(int suppressed) {
  cursor_vgpu_flush_suppressed = suppressed ? 1 : 0;
}

uint32_t *comp_cursor_front_fb(uint32_t *out_stride_px) {
#ifndef UNIT_TEST
  if (virtio_gpu_is_active()) {
    uint32_t *vfb = virtio_gpu_backing_fb();
    uint32_t vw = 0u, vh = 0u;
    virtio_gpu_get_mode(&vw, &vh);
    if (vfb && vw == comp_width && vh == comp_height) {
      if (out_stride_px) *out_stride_px = vw;
      return vfb;
    }
  }
#endif
  if (out_stride_px) *out_stride_px = comp_pitch / 4u;
  return comp_fb;
}

static int clip_box_to_screen(int32_t x, int32_t y, uint32_t w, uint32_t h,
                              struct gui_rect *out) {
  if (!out || w == 0u || h == 0u || comp_width == 0u || comp_height == 0u)
    return 0;
  int64_t x0 = x < 0 ? 0 : (int64_t)x;
  int64_t y0 = y < 0 ? 0 : (int64_t)y;
  int64_t x1 = (int64_t)x + (int64_t)w;
  int64_t y1 = (int64_t)y + (int64_t)h;
  if (x1 > (int64_t)comp_width) x1 = (int64_t)comp_width;
  if (y1 > (int64_t)comp_height) y1 = (int64_t)comp_height;
  if (x0 >= x1 || y0 >= y1) return 0;
  out->x = (int32_t)x0;
  out->y = (int32_t)y0;
  out->width = (uint32_t)(x1 - x0);
  out->height = (uint32_t)(y1 - y0);
  return 1;
}

static int rects_overlap(const struct gui_rect *a, const struct gui_rect *b) {
  if (!a || !b || a->width == 0u || a->height == 0u ||
      b->width == 0u || b->height == 0u)
    return 0;
  int64_t ax1 = (int64_t)a->x + (int64_t)a->width;
  int64_t ay1 = (int64_t)a->y + (int64_t)a->height;
  int64_t bx1 = (int64_t)b->x + (int64_t)b->width;
  int64_t by1 = (int64_t)b->y + (int64_t)b->height;
  return (int64_t)a->x < bx1 && (int64_t)b->x < ax1 &&
         (int64_t)a->y < by1 && (int64_t)b->y < ay1;
}

static int rects_touch_or_overlap(const struct gui_rect *a,
                                  const struct gui_rect *b) {
  if (!a || !b || a->width == 0u || a->height == 0u ||
      b->width == 0u || b->height == 0u)
    return 0;
  int64_t ax1 = (int64_t)a->x + (int64_t)a->width;
  int64_t ay1 = (int64_t)a->y + (int64_t)a->height;
  int64_t bx1 = (int64_t)b->x + (int64_t)b->width;
  int64_t by1 = (int64_t)b->y + (int64_t)b->height;
  return (int64_t)a->x <= bx1 && (int64_t)b->x <= ax1 &&
         (int64_t)a->y <= by1 && (int64_t)b->y <= ay1;
}

static int box_overlaps_any(const struct gui_rect *box,
                            const struct gui_rect *rects, uint32_t count) {
  struct gui_rect clipped;
  if (!box || !rects || count == 0u) return 0;
  if (!clip_box_to_screen(box->x, box->y, box->width, box->height, &clipped))
    return 0;
  for (uint32_t i = 0u; i < count; ++i) {
    if (rects_overlap(&clipped, &rects[i])) return 1;
  }
  return 0;
}

static int box_inside_any(const struct gui_rect *box,
                          const struct gui_rect *rects, uint32_t count) {
  struct gui_rect clipped;
  if (!box || !rects || count == 0u) return 0;
  if (!clip_box_to_screen(box->x, box->y, box->width, box->height, &clipped))
    return 1;
  int64_t cx1 = (int64_t)clipped.x + (int64_t)clipped.width;
  int64_t cy1 = (int64_t)clipped.y + (int64_t)clipped.height;
  for (uint32_t i = 0u; i < count; ++i) {
    struct gui_rect rc;
    if (!clip_box_to_screen(rects[i].x, rects[i].y, rects[i].width,
                            rects[i].height, &rc))
      continue;
    int64_t rx1 = (int64_t)rc.x + (int64_t)rc.width;
    int64_t ry1 = (int64_t)rc.y + (int64_t)rc.height;
    if (clipped.x >= rc.x && cx1 <= rx1 && clipped.y >= rc.y && cy1 <= ry1)
      return 1;
  }
  return 0;
}

int comp_cursor_is_drawn(void) {
  return cursor_drawn && saved_w > 0u && saved_h > 0u;
}

void comp_cursor_drawn_bounds(struct gui_rect *out) {
  if (!out) return;
  if (!cursor_drawn || saved_w == 0u || saved_h == 0u) {
    out->x = 0;
    out->y = 0;
    out->width = 0u;
    out->height = 0u;
    return;
  }
  out->x = saved_origin_x;
  out->y = saved_origin_y;
  out->width = saved_w;
  out->height = saved_h;
}

void comp_cursor_active_bounds(struct gui_rect *out) {
  if (!out) return;
  uint32_t cw = 0u, ch = 0u;
  int32_t hx = 0, hy = 0;
  const uint8_t *kpixels = NULL;
  uint8_t kbpp = 1u;
  enum comp_cursor_kind kind = (enum comp_cursor_kind)comp_cursor_kind_active;
  if (comp_width >= 640u &&
      comp2_cursor_sample_ex(kind, &cw, &ch, &hx, &hy, &kpixels, &kbpp) &&
      cw > 0u && ch > 0u && cw <= KENNEY_CURSOR_DIM &&
      ch <= KENNEY_CURSOR_DIM && kpixels) {
    out->x = comp_cursor_x - hx;
    out->y = comp_cursor_y - hy;
    out->width = cw;
    out->height = ch;
    return;
  }
  out->x = comp_cursor_x;
  out->y = comp_cursor_y;
  out->width = COMP_CURSOR_WIDTH;
  out->height = COMP_CURSOR_HEIGHT;
}

static void flush_vgpu_cursor_box(int32_t x, int32_t y, uint32_t w, uint32_t h) {
#ifndef UNIT_TEST
  struct gui_rect r;
  if (!comp_fb || cursor_vgpu_flush_suppressed) return;
  if (!clip_box_to_screen(x, y, w, h, &r)) return;
  if (virtio_gpu_is_active()) {
    uint32_t stride_px = 0u;
    uint32_t *front_fb = comp_cursor_front_fb(&stride_px);
    if (front_fb && stride_px > 0u) {
      virtio_gpu_present_rects(front_fb, stride_px, &r, 1u);
    }
  } else if (vmware_svga_is_active()) {
    vmware_svga_present_rects(&r, 1u);
  }
#else
  (void)x;
  (void)y;
  (void)w;
  (void)h;
#endif
}

static void flush_cursor_pair(const struct gui_rect *a,
                              const struct gui_rect *b) {
  struct gui_rect ca = {0, 0, 0u, 0u};
  struct gui_rect cb = {0, 0, 0u, 0u};
  int has_a = a && clip_box_to_screen(a->x, a->y, a->width, a->height, &ca);
  int has_b = b && clip_box_to_screen(b->x, b->y, b->width, b->height, &cb);
  if (has_a && has_b && rects_touch_or_overlap(&ca, &cb)) {
    int32_t ux0 = ca.x < cb.x ? ca.x : cb.x;
    int32_t uy0 = ca.y < cb.y ? ca.y : cb.y;
    int64_t ax1 = (int64_t)ca.x + (int64_t)ca.width;
    int64_t ay1 = (int64_t)ca.y + (int64_t)ca.height;
    int64_t bx1 = (int64_t)cb.x + (int64_t)cb.width;
    int64_t by1 = (int64_t)cb.y + (int64_t)cb.height;
    int64_t ux1 = ax1 > bx1 ? ax1 : bx1;
    int64_t uy1 = ay1 > by1 ? ay1 : by1;
    flush_vgpu_cursor_box(ux0, uy0, (uint32_t)(ux1 - ux0),
                          (uint32_t)(uy1 - uy0));
    return;
  }
  if (has_a) flush_vgpu_cursor_box(ca.x, ca.y, ca.width, ca.height);
  if (has_b) flush_vgpu_cursor_box(cb.x, cb.y, cb.width, cb.height);
}

void comp_cursor_discard(void) {
  cursor_drawn = 0;
  saved_fb = NULL;
  saved_stride_px = 0u;
  saved_screen_w = 0u;
  saved_screen_h = 0u;
  saved_w = 0u;
  saved_h = 0u;
}

void comp_cursor_erase(void) {
  uint32_t stride_px = 0u;
  uint32_t *front_fb = comp_cursor_front_fb(&stride_px);
  if (!cursor_drawn) return;
  if (!front_fb || stride_px == 0u || saved_w == 0u || saved_h == 0u ||
      saved_w > KENNEY_CURSOR_DIM || saved_h > KENNEY_CURSOR_DIM ||
      front_fb != saved_fb || stride_px != saved_stride_px ||
      comp_width != saved_screen_w || comp_height != saved_screen_h) {
    comp_cursor_discard();
    return;
  }
  int32_t ox = saved_origin_x;
  int32_t oy = saved_origin_y;
  uint32_t cw = saved_w;
  uint32_t ch = saved_h;
  for (uint32_t row = 0u; row < ch; ++row) {
    int64_t y = (int64_t)oy + (int64_t)row;
    if (y < 0 || y >= (int64_t)comp_height) continue;
    uint32_t *line = front_fb + (size_t)y * stride_px;
    for (uint32_t col = 0u; col < cw; ++col) {
      if (!under_cursor_mask[row][col]) continue;
      int64_t x = (int64_t)ox + (int64_t)col;
      if (x >= 0 && x < (int64_t)comp_width) line[x] = under_cursor[row][col];
    }
  }
  comp_cursor_discard();
  flush_vgpu_cursor_box(ox, oy, cw, ch);
}

void comp_cursor_draw(void) {
  uint32_t stride_px = 0u;
  uint32_t *front_fb = comp_cursor_front_fb(&stride_px);
  if (!comp_cursor_valid || cursor_drawn || !front_fb || stride_px == 0u ||
      comp_width == 0u || comp_height == 0u) {
    return;
  }

  uint32_t cw = 0u, ch = 0u;
  int32_t hx = 0, hy = 0;
  const uint8_t *kpixels = NULL;
  uint8_t kbpp = 1u;
  enum comp_cursor_kind kind = (enum comp_cursor_kind)comp_cursor_kind_active;

  if (comp_width >= 640u &&
      comp2_cursor_sample_ex(kind, &cw, &ch, &hx, &hy, &kpixels, &kbpp) &&
      cw > 0u && ch > 0u && cw <= KENNEY_CURSOR_DIM &&
      ch <= KENNEY_CURSOR_DIM && kpixels) {
    saved_fb = front_fb;
    saved_stride_px = stride_px;
    saved_screen_w = comp_width;
    saved_screen_h = comp_height;
    saved_origin_x = comp_cursor_x - hx;
    saved_origin_y = comp_cursor_y - hy;
    saved_w = cw;
    saved_h = ch;
    for (uint32_t row = 0u; row < ch; ++row) {
      int64_t y = (int64_t)saved_origin_y + (int64_t)row;
      int y_ok = (y >= 0 && y < (int64_t)comp_height);
      uint32_t *line = y_ok ? (front_fb + (size_t)y * stride_px) : NULL;
      for (uint32_t col = 0u; col < cw; ++col) {
        under_cursor_mask[row][col] = 0u;
        if (!y_ok) continue;
        int64_t x = (int64_t)saved_origin_x + (int64_t)col;
        if (x < 0 || x >= (int64_t)comp_width) continue;
        uint8_t l8 = 0u, a8 = 0u;
        size_t pidx = (size_t)row * cw + col;
        if (kbpp >= 2u) {
          l8 = kpixels[pidx * 2u];
          a8 = kpixels[pidx * 2u + 1u];
        } else {
          uint8_t packed = kpixels[pidx];
          uint8_t a4 = packed & 0x0Fu;
          l8 = (uint8_t)((packed >> 4) * 17u);
          a8 = (uint8_t)(a4 * 17u);
        }
        if (a8 == 0u) continue;
        under_cursor[row][col] = line[x];
        under_cursor_mask[row][col] = 1u;
        uint32_t a = a8;
        if (a >= 254u) {
          line[x] = ((uint32_t)l8 << 16) | ((uint32_t)l8 << 8) | (uint32_t)l8;
        } else {
          uint32_t d = line[x];
          uint32_t inv = 256u - a;
          uint32_t src_rb = ((uint32_t)l8 << 16) | (uint32_t)l8;
          uint32_t rb =
              (((d & 0x00FF00FFu) * inv + src_rb * a) >> 8) & 0x00FF00FFu;
          uint32_t g =
              ((((d >> 8) & 0xFFu) * inv + (uint32_t)l8 * a) >> 8) & 0xFFu;
          line[x] = rb | (g << 8);
        }
      }
    }
    comp_cursor_kind_rendered = comp_cursor_kind_active;
    cursor_drawn = 1;
    flush_vgpu_cursor_box(saved_origin_x, saved_origin_y, saved_w, saved_h);
    return;
  }

  /* Legacy 16x16 bitmap fallback */
  uint8_t legacy_kind =
      (comp_cursor_kind_active < 6u) ? comp_cursor_kind_active : 0u;
  const struct cursor_mask *mask = &k_cursor_masks[legacy_kind];
  saved_fb = front_fb;
  saved_stride_px = stride_px;
  saved_screen_w = comp_width;
  saved_screen_h = comp_height;
  saved_origin_x = comp_cursor_x;
  saved_origin_y = comp_cursor_y;
  saved_w = COMP_CURSOR_WIDTH;
  saved_h = COMP_CURSOR_HEIGHT;
  for (int row = 0; row < COMP_CURSOR_HEIGHT; ++row) {
    int64_t y = (int64_t)comp_cursor_y + row;
    int y_ok = (y >= 0 && y < (int64_t)comp_height);
    uint32_t *line = y_ok ? (front_fb + (size_t)y * stride_px) : NULL;
    for (int col = 0; col < COMP_CURSOR_WIDTH; ++col) {
      under_cursor_mask[row][col] = 0u;
      if (!y_ok) continue;
      int64_t x = (int64_t)comp_cursor_x + col;
      if (x < 0 || x >= (int64_t)comp_width) continue;
      uint16_t bit = (uint16_t)(0x8000u >> col);
      int has_outline = (mask->outline[row] & bit) != 0u;
      int has_fill = (mask->fill[row] & bit) != 0u;
      if (!has_outline && !has_fill) continue;
      under_cursor[row][col] = line[x];
      under_cursor_mask[row][col] = 1u;
      if (has_outline) line[x] = 0x000000u;
      if (has_fill) line[x] = 0x00FFFFFFu;
    }
  }
  comp_cursor_kind_rendered = comp_cursor_kind_active;
  cursor_drawn = 1;
  flush_vgpu_cursor_box(saved_origin_x, saved_origin_y, saved_w, saved_h);
}

void comp_cursor_present_begin(const struct gui_rect *rects, uint32_t count,
                               int full_frame,
                               struct comp_cursor_present_state *state) {
  int was_suspended = (cursor_suspend_depth > 0);
  cursor_suspend_depth++;
  if (!state) return;
  state->old_box = (struct gui_rect){0, 0, 0u, 0u};
  state->new_box = (struct gui_rect){0, 0, 0u, 0u};
  state->had_old = 0;
  state->has_new = 0;
  state->need_redraw = 0;
  state->prev_flush_suppressed = cursor_vgpu_flush_suppressed;
  if (was_suspended) return;

  if (comp_cursor_is_drawn()) {
    comp_cursor_drawn_bounds(&state->old_box);
    if (full_frame || box_overlaps_any(&state->old_box, rects, count)) {
      state->had_old = 1;
      state->need_redraw = 1;
      cursor_vgpu_flush_suppressed = 1;
      if (full_frame || box_inside_any(&state->old_box, rects, count)) {
        comp_cursor_discard();
      } else {
        comp_cursor_erase();
      }
    }
  } else if (comp_cursor_valid) {
    struct gui_rect abox;
    comp_cursor_active_bounds(&abox);
    if (full_frame || box_overlaps_any(&abox, rects, count)) {
      state->need_redraw = 1;
      cursor_vgpu_flush_suppressed = 1;
    }
  }
}

void comp_cursor_present_redraw(struct comp_cursor_present_state *state) {
  if (!state || !state->need_redraw) return;
  if (cursor_pending_move) {
    comp_cursor_x = cursor_pending_x;
    comp_cursor_y = cursor_pending_y;
    comp_cursor_valid = 1;
    cursor_pending_move = 0;
  }
  comp_cursor_draw();
  if (comp_cursor_is_drawn()) {
    comp_cursor_drawn_bounds(&state->new_box);
    state->has_new = 1;
  }
}

void comp_cursor_present_end(const struct gui_rect *rects, uint32_t count,
                             int full_frame,
                             const struct comp_cursor_present_state *state) {
  if (state) {
    cursor_vgpu_flush_suppressed = state->prev_flush_suppressed;
    if (!full_frame && !cursor_vgpu_flush_suppressed) {
      const struct gui_rect *flush_old =
          (state->had_old && !box_inside_any(&state->old_box, rects, count))
              ? &state->old_box
              : NULL;
      const struct gui_rect *flush_new =
          (state->has_new && !box_inside_any(&state->new_box, rects, count))
              ? &state->new_box
              : NULL;
      if (flush_old || flush_new) flush_cursor_pair(flush_old, flush_new);
    }
  }
  if (cursor_suspend_depth > 0) cursor_suspend_depth--;
  if (cursor_suspend_depth == 0 && cursor_pending_move) {
    int32_t px = cursor_pending_x;
    int32_t py = cursor_pending_y;
    cursor_pending_move = 0;
    compositor_render_cursor(px, py);
  }
}

void comp_cursor_suspend(void) {
  if (cursor_suspend_depth == 0) {
    comp_cursor_erase();
  }
  cursor_suspend_depth++;
}

void comp_cursor_resume(void) {
  if (cursor_suspend_depth > 0) cursor_suspend_depth--;
  if (cursor_suspend_depth == 0) {
    if (cursor_pending_move) {
      comp_cursor_x = cursor_pending_x;
      comp_cursor_y = cursor_pending_y;
      comp_cursor_valid = 1;
      cursor_pending_move = 0;
    }
    comp_cursor_draw();
  }
}

void comp_cursor_reset_timer(void) {
#ifndef UNIT_TEST
  g_last_cursor_us = 0u;
#endif
}

void comp_cursor_reset(void) {
  comp_cursor_discard();
  saved_origin_x = 0;
  saved_origin_y = 0;
  cursor_suspend_depth = 0;
  cursor_pending_move = 0;
  cursor_pending_x = 0;
  cursor_pending_y = 0;
  cursor_vgpu_flush_suppressed = 0;
  comp_cursor_valid = 0;
  comp_cursor_kind_rendered = comp_cursor_kind_active;
#ifndef UNIT_TEST
  g_last_cursor_us = 0u;
#endif
}

int compositor_cursor_needs_render(int32_t x, int32_t y) {
  return !cursor_drawn ||
         comp_cursor_kind_rendered != comp_cursor_kind_active ||
         comp_cursor_x != x || comp_cursor_y != y;
}

void compositor_render_cursor(int32_t x, int32_t y) {
  uint32_t *front_fb = comp_cursor_front_fb(NULL);
  if (!front_fb) return;
  if (cursor_suspend_depth > 0) {
    cursor_pending_move = 1;
    cursor_pending_x = x;
    cursor_pending_y = y;
    return;
  }
  if (!compositor_cursor_needs_render(x, y)) return;

  struct gui_rect old_box = {0, 0, 0u, 0u};
  int had_old = comp_cursor_is_drawn();
  if (had_old) comp_cursor_drawn_bounds(&old_box);

  int prev_suppress = cursor_vgpu_flush_suppressed;
  cursor_vgpu_flush_suppressed = 1;
  comp_cursor_erase();
  comp_cursor_x = x;
  comp_cursor_y = y;
  comp_cursor_valid = 1;
  comp_cursor_draw();
  cursor_vgpu_flush_suppressed = prev_suppress;

  if (!prev_suppress) {
    struct gui_rect new_box = {0, 0, 0u, 0u};
    int has_new = comp_cursor_is_drawn();
    if (has_new) comp_cursor_drawn_bounds(&new_box);
    flush_cursor_pair(had_old ? &old_box : NULL, has_new ? &new_box : NULL);
  }
  comp_record_present_tick();
#ifndef UNIT_TEST
  uint64_t now_us = x64_timebase_now_us();
  if (g_last_cursor_us != 0u) {
    comp2_metrics_record_cursor(now_us - g_last_cursor_us);
  }
  g_last_cursor_us = now_us;
#endif
#ifdef CAPYOS_DESKTOP_LOAD_SMOKE
  scheduler_work_smoke_desktop_cursor(x, y);
#endif
}

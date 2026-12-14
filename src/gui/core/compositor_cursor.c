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
static int32_t saved_origin_x;
static int32_t saved_origin_y;
static uint32_t saved_w;
static uint32_t saved_h;
static int cursor_drawn;
static int cursor_suspended;
static int cursor_vgpu_flush_suppressed = 0;
#ifndef UNIT_TEST
static uint64_t g_last_cursor_us;
#endif

void comp_cursor_set_vgpu_flush_suppressed(int suppressed) {
  cursor_vgpu_flush_suppressed = suppressed ? 1 : 0;
}

static uint32_t *cursor_front_fb(uint32_t *out_stride_px) {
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

static void flush_vgpu_cursor_box(int32_t x, int32_t y, uint32_t w, uint32_t h) {
#ifndef UNIT_TEST
  if (!comp_fb || w == 0u || h == 0u || cursor_vgpu_flush_suppressed) return;
  struct gui_rect r = {x, y, w, h};
  if (virtio_gpu_is_active()) {
    uint32_t stride_px = 0u;
    uint32_t *front_fb = cursor_front_fb(&stride_px);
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

void comp_cursor_erase(void) {
  uint32_t stride_px = 0u;
  uint32_t *front_fb = cursor_front_fb(&stride_px);
  if (!cursor_drawn || !front_fb || stride_px == 0u) return;
  int32_t ox = saved_origin_x;
  int32_t oy = saved_origin_y;
  uint32_t cw = saved_w;
  uint32_t ch = saved_h;
  for (uint32_t row = 0u; row < ch; ++row) {
    int64_t y = (int64_t)oy + (int64_t)row;
    if (y < 0 || y >= (int64_t)comp_height) continue;
    uint32_t *line = front_fb + (size_t)y * stride_px;
    for (uint32_t col = 0u; col < cw; ++col) {
      int64_t x = (int64_t)ox + (int64_t)col;
      if (x >= 0 && x < (int64_t)comp_width) line[x] = under_cursor[row][col];
    }
  }
  cursor_drawn = 0;
  flush_vgpu_cursor_box(ox, oy, cw, ch);
}

void comp_cursor_draw(void) {
  uint32_t stride_px = 0u;
  uint32_t *front_fb = cursor_front_fb(&stride_px);
  if (!comp_cursor_valid || cursor_drawn || !front_fb || stride_px == 0u) return;

  uint32_t cw = 0u, ch = 0u;
  int32_t hx = 0, hy = 0;
  const uint8_t *kpixels = NULL;
  uint8_t kbpp = 1u;
  enum comp_cursor_kind kind = (enum comp_cursor_kind)comp_cursor_kind_active;

  if (comp_width >= 640u &&
      comp2_cursor_sample_ex(kind, &cw, &ch, &hx, &hy, &kpixels, &kbpp) &&
      cw <= KENNEY_CURSOR_DIM && ch <= KENNEY_CURSOR_DIM && kpixels) {
    saved_origin_x = comp_cursor_x - hx;
    saved_origin_y = comp_cursor_y - hy;
    saved_w = cw;
    saved_h = ch;
    for (uint32_t row = 0u; row < ch; ++row) {
      int64_t y = (int64_t)saved_origin_y + (int64_t)row;
      if (y < 0 || y >= (int64_t)comp_height) continue;
      uint32_t *line = front_fb + (size_t)y * stride_px;
      for (uint32_t col = 0u; col < cw; ++col) {
        int64_t x = (int64_t)saved_origin_x + (int64_t)col;
        if (x < 0 || x >= (int64_t)comp_width) continue;
        under_cursor[row][col] = line[x];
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
  saved_origin_x = comp_cursor_x;
  saved_origin_y = comp_cursor_y;
  saved_w = COMP_CURSOR_WIDTH;
  saved_h = COMP_CURSOR_HEIGHT;
  for (int row = 0; row < COMP_CURSOR_HEIGHT; ++row) {
    int64_t y = (int64_t)comp_cursor_y + row;
    if (y < 0 || y >= (int64_t)comp_height) continue;
    uint32_t *line = front_fb + (size_t)y * stride_px;
    for (int col = 0; col < COMP_CURSOR_WIDTH; ++col) {
      int64_t x = (int64_t)comp_cursor_x + col;
      if (x < 0 || x >= (int64_t)comp_width) continue;
      under_cursor[row][col] = line[x];
      uint16_t bit = (uint16_t)(0x8000u >> col);
      if (mask->outline[row] & bit) line[x] = 0x000000u;
      if (mask->fill[row] & bit) line[x] = 0x00FFFFFFu;
    }
  }
  comp_cursor_kind_rendered = comp_cursor_kind_active;
  cursor_drawn = 1;
  flush_vgpu_cursor_box(saved_origin_x, saved_origin_y, saved_w, saved_h);
}

void comp_cursor_suspend(void) {
  comp_cursor_erase();
  cursor_suspended = 1;
}

void comp_cursor_resume(void) {
  cursor_suspended = 0;
  comp_cursor_draw();
}

void comp_cursor_reset_timer(void) {
#ifndef UNIT_TEST
  g_last_cursor_us = 0u;
#endif
}

void comp_cursor_reset(void) {
  cursor_drawn = 0;
  cursor_suspended = 0;
  saved_w = 0u;
  saved_h = 0u;
  comp_cursor_valid = 0;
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
  uint32_t *front_fb = cursor_front_fb(NULL);
  if (!front_fb || cursor_suspended || !compositor_cursor_needs_render(x, y))
    return;
  comp_cursor_erase();
  comp_cursor_x = x;
  comp_cursor_y = y;
  comp_cursor_valid = 1;
  comp_cursor_draw();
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

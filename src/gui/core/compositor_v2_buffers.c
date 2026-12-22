#include "gui/core/internal/compositor_v2_internal.h"
#ifndef UNIT_TEST
#include "arch/x86_64/timebase.h"
#include "memory/kmem.h"
#include "memory/pmm.h"
#include "drivers/gpu/gpu_core.h"
#include "drivers/gpu/virtio_gpu.h"
#include "drivers/gpu/vmware_svga.h"
#include "kernel/scheduler.h"
#else
#include <stdlib.h>
#endif

#define COMP2_MAX_BUFFERS 3u
#define COMP2_DAMAGE_RING 32u

struct buffer_damage_log {
  struct gui_rect rects[COMP2_DAMAGE_RING];
  uint32_t count;
  int full;
};

struct gui_theme_v2 g_theme_v2;
struct compositor_v2_metrics g_metrics_v2;

static uint32_t *g_buffers[COMP2_MAX_BUFFERS];
static size_t g_buffer_pages[COMP2_MAX_BUFFERS];
static uint32_t g_buffer_count = 0u;
static uint32_t g_write_idx = 0u;
static uint32_t g_buf_w = 0u;
static uint32_t g_buf_h = 0u;
static uint32_t g_buf_stride_px = 0u;
static uint32_t *g_legacy_fb = NULL;
static uint64_t g_scene_gen = 1u;
static int g_suppress_windows = 0;
#ifndef UNIT_TEST
static uint64_t g_last_frame_pace_us = 0u;
#endif

void comp2_set_suppress_windows(int suppress) {
  int next = suppress ? 1 : 0;
  if (g_suppress_windows != next) {
    g_suppress_windows = next;
    comp2_scene_generation_bump();
    comp2_blur_cache_invalidate_all();
  }
}

int comp2_windows_suppressed(void) {
  return g_suppress_windows;
}

/* Per-buffer damage accumulated since that buffer was last presented (buffer-age). */
static struct buffer_damage_log g_pending_dmg[COMP2_MAX_BUFFERS];

uint64_t comp2_scene_generation_get(void) {
  return g_scene_gen;
}

void comp2_scene_generation_bump(void) {
  g_scene_gen++;
}

static void init_default_theme_v2(void) {
  g_theme_v2.wallpaper_fallback = 0x0007565Bu;
  g_theme_v2.desktop_scrim = 0x00042228u;
  g_theme_v2.text_primary = 0x00102F31u;
  g_theme_v2.text_secondary = 0x00456461u;
  g_theme_v2.panel_bg = 0x00F6FAF8u;
  g_theme_v2.card_bg = 0x00FFFFFFu;
  g_theme_v2.sidebar_bg = 0x00EAF3F0u;
  g_theme_v2.glass_tint = 0x00F2F9F7u;
  g_theme_v2.glass_alpha = 192u; /* 75% airy frosted glass */
  g_theme_v2.dark_mode = 0u;
  g_theme_v2.reduce_transparency = 0u;
  g_theme_v2.reduce_motion = 0u;
  g_theme_v2.max_performance = 0u;
  g_theme_v2.wallpaper_id = CAPY_WALLPAPER_IGARAPE;
  g_theme_v2.shell_mode = CAPY_SHELL_AGUAS;
  g_theme_v2.dock_magnification = 1u;
  g_theme_v2.border_subtle = 0x00C2DCD6u;
  g_theme_v2.border_strong = 0x0082B4ACu;
  g_theme_v2.accent = 0x000A7F6Eu;
  g_theme_v2.selection_bg = 0x00B8EDD6u;
  g_theme_v2.selection_fg = 0x00075E4Eu;
  g_theme_v2.warning_bg = 0x00FFF0CFu;
  g_theme_v2.warning_fg = 0x00813D00u;
  g_theme_v2.danger_bg = 0x00A02B32u;
  g_theme_v2.danger_fg = 0x00FFFFFFu;
  g_theme_v2.capyai_accent = 0x006C49BFu;
  g_theme_v2.shadow_rgb = 0x00081D28u;
  g_theme_v2.brightness_pct = 100u;
}

const struct gui_theme_v2 *comp2_theme(void) {
  if (g_theme_v2.panel_bg == 0u && g_theme_v2.card_bg == 0u) {
    init_default_theme_v2();
  }
  return &g_theme_v2;
}

static void apply_light_dark_palette(int dark) {
  if (dark) {
    g_theme_v2.dark_mode = 1u;
    g_theme_v2.wallpaper_fallback = 0x000B183Bu;
    g_theme_v2.desktop_scrim = 0x00050A1Au;
    g_theme_v2.text_primary = 0x00EFFAF8u;
    g_theme_v2.text_secondary = 0x00B6C9D5u;
    g_theme_v2.panel_bg = 0x00151F30u;
    g_theme_v2.card_bg = 0x001C293Eu;
    g_theme_v2.sidebar_bg = 0x00111A29u;
    g_theme_v2.glass_tint = 0x00131F30u;
    g_theme_v2.glass_alpha = 200u;
    g_theme_v2.border_subtle = 0x002B3D54u;
    g_theme_v2.border_strong = 0x00527B96u;
    g_theme_v2.selection_bg = 0x001B3C42u;
    g_theme_v2.selection_fg =
        (g_theme_v2.accent != 0u && g_theme_v2.accent != 0x00006B60u &&
         g_theme_v2.accent != 0x000A7F6Eu)
            ? comp2_adjust_brightness(g_theme_v2.accent, 130u)
            : 0x0066EDD2u;
    g_theme_v2.warning_bg = 0x00382F27u;
    g_theme_v2.warning_fg = 0x00FFD58Au;
    g_theme_v2.shadow_rgb = 0x00000000u;
  } else {
    g_theme_v2.dark_mode = 0u;
    g_theme_v2.wallpaper_fallback = 0x0007565Bu;
    g_theme_v2.desktop_scrim = 0x00042228u;
    g_theme_v2.text_primary = 0x00102F31u;
    g_theme_v2.text_secondary = 0x00456461u;
    g_theme_v2.panel_bg = 0x00F6FAF8u;
    g_theme_v2.card_bg = 0x00FFFFFFu;
    g_theme_v2.sidebar_bg = 0x00EAF3F0u;
    g_theme_v2.glass_tint = 0x00F2F9F7u;
    g_theme_v2.glass_alpha = 192u;
    g_theme_v2.border_subtle = 0x00C2DCD6u;
    g_theme_v2.border_strong = 0x0082B4ACu;
    g_theme_v2.selection_bg = 0x00B8EDD6u;
    g_theme_v2.selection_fg =
        (g_theme_v2.accent != 0u) ? g_theme_v2.accent : 0x000A7F6Eu;
    g_theme_v2.warning_bg = 0x00FFF0CFu;
    g_theme_v2.warning_fg = 0x00813D00u;
    g_theme_v2.shadow_rgb = 0x00081D28u;
  }
}

void comp2_set_dark_mode(int dark) {
  if (g_theme_v2.panel_bg == 0u && g_theme_v2.card_bg == 0u) {
    init_default_theme_v2();
  }
  apply_light_dark_palette(dark);
  comp2_blur_cache_invalidate_all();
  comp2_scene_generation_bump();
  comp_mark_all_windows_dirty();
  comp_request_scene_redraw();
}

void comp2_set_dock_magnification(int enabled) {
  g_theme_v2.dock_magnification = enabled ? 1u : 0u;
  comp_mark_all_windows_dirty();
  comp_request_scene_redraw();
}

void comp2_apply_theme_tokens(const char *theme_name) {
  if (g_theme_v2.panel_bg == 0u && g_theme_v2.card_bg == 0u) {
    init_default_theme_v2();
  }
  if (theme_name && comp_streq(theme_name, "aguas-escuro")) {
    apply_light_dark_palette(1);
    if (g_theme_v2.accent == 0u) g_theme_v2.accent = 0x00006B60u;
  } else if (theme_name && comp_streq(theme_name, "aguas-buriti")) {
    apply_light_dark_palette(0);
    g_theme_v2.wallpaper_fallback = 0x00743C52u;
    g_theme_v2.desktop_scrim = 0x003A1B27u;
    g_theme_v2.panel_bg = 0x00FAF6F4u;
    g_theme_v2.sidebar_bg = 0x00F2ECE8u;
    g_theme_v2.glass_tint = 0x00FAF6F4u;
    g_theme_v2.border_subtle = 0x00E0D0C8u;
    g_theme_v2.border_strong = 0x00B89E94u;
  } else {
    apply_light_dark_palette(0);
  }
  comp2_wallpaper_set_active(g_theme_v2.wallpaper_id);
  comp2_wallpaper_warm(g_buf_w, g_buf_h);
  comp2_blur_cache_invalidate_all();
  comp2_scene_generation_bump();
}

void comp2_set_visual_prefs(uint32_t accent_rgb, uint8_t wallpaper_id,
                            uint8_t reduce_transparency, uint8_t reduce_motion,
                            uint8_t max_performance, uint8_t shell_mode,
                            uint8_t brightness_pct) {
  if (g_theme_v2.panel_bg == 0u && g_theme_v2.card_bg == 0u) {
    init_default_theme_v2();
  }
  if (accent_rgb != 0u) {
    g_theme_v2.accent = accent_rgb & 0x00FFFFFFu;
    g_theme_v2.selection_fg =
        g_theme_v2.dark_mode
            ? comp2_adjust_brightness(g_theme_v2.accent, 130u)
            : g_theme_v2.accent;
  }
  g_theme_v2.reduce_transparency = reduce_transparency ? 1u : 0u;
  g_theme_v2.reduce_motion = reduce_motion ? 1u : 0u;
  g_theme_v2.max_performance = max_performance ? 1u : 0u;
  g_theme_v2.shell_mode = shell_mode ? CAPY_SHELL_CLASSIC : CAPY_SHELL_AGUAS;
  if (brightness_pct >= 25u && brightness_pct <= 100u) {
    g_theme_v2.brightness_pct = brightness_pct;
  }
  if (wallpaper_id < CAPY_WALLPAPER_COUNT) {
    g_theme_v2.wallpaper_id = wallpaper_id;
    comp2_wallpaper_set_active(wallpaper_id);
  }
  comp2_wallpaper_warm(g_buf_w, g_buf_h);
  comp2_blur_cache_invalidate_all();
  comp2_scene_generation_bump();
  comp_mark_all_windows_dirty();
  comp_request_scene_redraw();
}

void comp2_buffers_release(void) {
  for (uint32_t i = 0u; i < COMP2_MAX_BUFFERS; ++i) {
    if (g_buffers[i]) {
#ifdef UNIT_TEST
      free(g_buffers[i]);
#else
      if (g_buffer_pages[i] > 0u) {
        pmm_free_pages((uint64_t)(uintptr_t)g_buffers[i], g_buffer_pages[i]);
      }
#endif
      g_buffers[i] = NULL;
      g_buffer_pages[i] = 0u;
    }
    g_pending_dmg[i].count = 0u;
    g_pending_dmg[i].full = 1;
  }
  g_buffer_count = 0u;
  g_write_idx = 0u;
  g_metrics_v2.active_buffers = 0u;
  g_metrics_v2.buffer_tier_pages = 0u;
}

static int try_alloc_buffer_ring(uint32_t target_count, size_t bytes_per_buf) {
#ifdef UNIT_TEST
  for (uint32_t i = 0u; i < target_count; ++i) {
    g_buffers[i] = (uint32_t *)calloc(1u, bytes_per_buf);
    if (!g_buffers[i]) {
      comp2_buffers_release();
      return 0;
    }
    g_buffer_pages[i] = (bytes_per_buf + 4095u) / 4096u;
  }
  g_buffer_count = target_count;
  return 1;
#else
  size_t pages_per_buf = (bytes_per_buf + PMM_PAGE_SIZE - 1u) / PMM_PAGE_SIZE;
  size_t total_pages = pages_per_buf * target_count;
  if (total_pages == 0u ||
      !pmm_tier_has_headroom(PMM_TIER_DESKTOP_INTERACTIVE, total_pages)) {
    return 0;
  }
  for (uint32_t i = 0u; i < target_count; ++i) {
    uint64_t phys = pmm_alloc_pages(pages_per_buf);
    if (!phys) {
      comp2_buffers_release();
      return 0;
    }
    g_buffers[i] = (uint32_t *)(uintptr_t)phys;
    g_buffer_pages[i] = pages_per_buf;
  }
  g_buffer_count = target_count;
  g_metrics_v2.buffer_tier_pages = (uint32_t)total_pages;
  return 1;
#endif
}

int comp2_buffers_configure(uint32_t width, uint32_t height, uint32_t pitch_bytes,
                            uint32_t *legacy_fb) {
  comp2_buffers_release();
  g_legacy_fb = legacy_fb;
  g_buf_w = width;
  g_buf_h = height;
  g_buf_stride_px = (pitch_bytes / 4u >= width) ? (pitch_bytes / 4u) : width;
  if (width == 0u || height == 0u || g_buf_stride_px == 0u) return 0;

  size_t bytes_per_buf = (size_t)g_buf_stride_px * (size_t)height * sizeof(uint32_t);
  /* Guard against overflow/excessive 4K buffer explosion on 1 GiB systems */
  if (bytes_per_buf <= (size_t)16u * 1024u * 1024u &&
      try_alloc_buffer_ring(3u, bytes_per_buf)) {
    g_metrics_v2.degradation_level = 0u;
  } else if (bytes_per_buf <= (size_t)24u * 1024u * 1024u &&
             try_alloc_buffer_ring(2u, bytes_per_buf)) {
    g_metrics_v2.degradation_level = 1u;
  } else if (try_alloc_buffer_ring(1u, bytes_per_buf)) {
    g_metrics_v2.degradation_level = 2u;
  } else {
    g_metrics_v2.degradation_level = 3u;
    g_buffer_count = 0u;
  }

  for (uint32_t i = 0u; i < COMP2_MAX_BUFFERS; ++i) {
    g_pending_dmg[i].count = 0u;
    g_pending_dmg[i].full = 1;
  }
  g_write_idx = 0u;
  g_metrics_v2.active_buffers = g_buffer_count;
  g_metrics_v2.avx2_enabled = 0u;
  return g_buffer_count > 0u ? 1 : 0;
}

uint32_t *comp2_buffers_write_ptr(void) {
  if (g_buffer_count > 0u && g_buffers[0]) {
    return g_buffers[0];
  }
  return g_legacy_fb;
}

uint32_t comp2_buffers_stride_pixels(void) {
  return g_buf_stride_px;
}

uint32_t comp2_buffers_active_count(void) {
  return g_buffer_count;
}

uint8_t comp2_buffers_degradation_level(void) {
  return g_metrics_v2.degradation_level;
}

void comp2_buffers_note_damage(const struct gui_rect *rect) {
  uint32_t count = g_buffer_count ? g_buffer_count : 1u;
  for (uint32_t i = 0u; i < count; ++i) {
    struct buffer_damage_log *log = &g_pending_dmg[i];
    if (!rect) {
      log->full = 1;
      log->count = 0u;
      continue;
    }
    if (log->full) continue;
    if (log->count >= COMP2_DAMAGE_RING) {
      log->full = 1;
      log->count = 0u;
      continue;
    }
    log->rects[log->count++] = *rect;
  }
}

void comp2_buffers_collect_damage(struct gui_rect *out_rects, uint32_t max_rects,
                                  uint32_t *out_count, int *out_full) {
  struct buffer_damage_log *cur = &g_pending_dmg[g_write_idx];
  if (cur->full || cur->count > max_rects) {
    *out_full = 1;
    *out_count = 0u;
    cur->full = 0;
    cur->count = 0u;
    return;
  }
  *out_full = 0;
  *out_count = cur->count;
  for (uint32_t i = 0u; i < cur->count; ++i) {
    out_rects[i] = cur->rects[i];
  }
  cur->count = 0u;
}

void comp2_buffers_present(const struct gui_rect *rects, uint32_t count,
                           int full_frame) {
  uint32_t *src_buf = comp2_buffers_write_ptr();
  if (!src_buf) return;

  if (g_buffer_count > 1u) {
    g_write_idx++;
  }

#ifndef UNIT_TEST
  uint64_t now_us = x64_timebase_now_us();
  if (g_last_frame_pace_us != 0u && now_us - g_last_frame_pace_us < 16667u) {
    g_metrics_v2.vblank_ticks++;
  }
  g_last_frame_pace_us = now_us;
  if (virtio_gpu_is_active()) {
    uint32_t *vfb = virtio_gpu_backing_fb();
    uint32_t vw = 0u, vh = 0u;
    const uint32_t *present_ptr = src_buf;
    uint32_t present_stride = g_buf_stride_px;
    virtio_gpu_get_mode(&vw, &vh);
    if (vfb && vw == g_buf_w && vh == g_buf_h) {
      present_ptr = vfb;
      present_stride = vw;
    }
    g_metrics_v2.gpu_backend_kind = CAPY_GPU_BACKEND_VIRTIO_2D;
    if (full_frame || !rects || count == 0u) {
      struct gui_rect full = {0, 0, g_buf_w, g_buf_h};
      virtio_gpu_present_rects(present_ptr, present_stride, &full, 1u);
    } else {
      virtio_gpu_present_rects(present_ptr, present_stride, rects, count);
    }
  } else if (vmware_svga_is_active()) {
    g_metrics_v2.gpu_backend_kind = CAPY_GPU_BACKEND_VMWARE_SVGA;
    if (full_frame || !rects || count == 0u) {
      struct gui_rect full = {0, 0, g_buf_w, g_buf_h};
      vmware_svga_present_rects(&full, 1u);
    } else {
      vmware_svga_present_rects(rects, count);
    }
  }
#endif
  (void)rects;
  (void)count;
  (void)full_frame;

  g_metrics_v2.frames_presented++;
}

void capy_compositor_v2_init(uint32_t width, uint32_t height, uint32_t pitch) {
  (void)pitch;
  init_default_theme_v2();
  comp2_font_init();
  comp2_assets_init();
  comp2_wallpaper_warm(width, height);
  comp2_blur_cache_invalidate_all();
  g_suppress_windows = 0;
  g_metrics_v2.frames_presented = 0u;
  g_metrics_v2.cursor_updates = 0u;
  g_metrics_v2.vblank_ticks = 0u;
  g_metrics_v2.dropped_frames = 0u;
  g_metrics_v2.last_paint_us = 0u;
  g_metrics_v2.max_paint_us = 0u;
  g_metrics_v2.p95_paint_us = 0u;
  g_metrics_v2.max_cursor_interval_us = 0u;
  g_metrics_v2.blur_cache_hits = 0u;
  g_metrics_v2.blur_cache_misses = 0u;
  g_metrics_v2.smp_tile_jobs = 0u;
  g_metrics_v2.avx2_enabled = 0u;
#ifndef UNIT_TEST
  (void)virtio_gpu_init(width, height);
  if (virtio_gpu_is_active()) {
    g_metrics_v2.gpu_backend_kind = CAPY_GPU_BACKEND_VIRTIO_2D;
  } else {
    (void)gpu_detect();
    (void)vmware_svga_probe();
    if (vmware_svga_is_active()) {
      g_metrics_v2.gpu_backend_kind = CAPY_GPU_BACKEND_VMWARE_SVGA;
    } else {
      g_metrics_v2.gpu_backend_kind = CAPY_GPU_BACKEND_GOP_FB;
    }
  }
#else
  (void)width;
  (void)height;
  (void)pitch;
  g_metrics_v2.gpu_backend_kind = CAPY_GPU_BACKEND_GOP_FB;
#endif
}

int comp2_resize_display(uint32_t *fb, uint32_t width, uint32_t height,
                         uint32_t pitch) {
  if (!fb || width < 640u || height < 480u || pitch < width * 4u) return -1;
#ifndef UNIT_TEST
  scheduler_preempt_disable();
#endif
  comp_fb = fb;
  comp_width = width;
  comp_height = height;
  comp_pitch = pitch;
  if (comp2_buffers_configure(width, height, pitch, fb)) {
    comp_backbuffer = comp2_buffers_write_ptr();
    comp_backbuffer_stride = comp2_buffers_stride_pixels();
  } else {
    comp_backbuffer = fb;
    comp_backbuffer_stride = pitch / 4u;
  }
#ifndef UNIT_TEST
  if (virtio_gpu_is_active()) {
    g_metrics_v2.gpu_backend_kind = CAPY_GPU_BACKEND_VIRTIO_2D;
  } else if (vmware_svga_is_active()) {
    g_metrics_v2.gpu_backend_kind = CAPY_GPU_BACKEND_VMWARE_SVGA;
  } else if (gpu_bochs_vbe_available()) {
    g_metrics_v2.gpu_backend_kind = CAPY_GPU_BACKEND_BOCHS_VBE;
  } else {
    g_metrics_v2.gpu_backend_kind = CAPY_GPU_BACKEND_GOP_FB;
  }
#endif

  for (int i = 0; i < COMPOSITOR_MAX_WINDOWS; ++i) {
    struct gui_window *w = &comp_windows[i];
    if (!w->id) continue;
    uint32_t th = w->decorated ? comp_window_title_height() : 0u;
    int32_t min_y =
        (w->decorated && g_theme_v2.shell_mode == CAPY_SHELL_AGUAS)
            ? (int32_t)(32u + th)
            : (int32_t)th;
    if (w->frame.x + (int32_t)w->frame.width > (int32_t)width) {
      w->frame.x = (int32_t)width - (int32_t)w->frame.width;
    }
    if (w->frame.x < 0) w->frame.x = 0;
    if (w->frame.y + (int32_t)w->frame.height > (int32_t)height) {
      w->frame.y = (int32_t)height - (int32_t)w->frame.height;
    }
    if (w->frame.y < min_y) w->frame.y = min_y;
    w->content_dirty = 1u;
  }

  comp2_wallpaper_warm(width, height);
  comp2_blur_cache_invalidate_all();
  g_suppress_windows = 0;
  comp2_scene_generation_bump();
  comp_cursor_reset();
  comp_mark_all_windows_dirty();
  comp_request_scene_redraw();
#ifndef UNIT_TEST
  scheduler_preempt_enable();
#endif
  return 0;
}

void capy_compositor_v2_shutdown(void) {
  g_suppress_windows = 0;
  comp2_anim_reset();
  comp2_blur_cache_release_all();
  comp2_wallpaper_release_all();
  comp2_assets_shutdown();
  comp2_buffers_release();
}

uint32_t capy_compositor_v2_capabilities(void) {
  uint32_t caps = CAPY_COMP_CAP_LINEAR_ALPHA | CAPY_COMP_CAP_SDF_ROUNDED_RECT |
                  CAPY_COMP_CAP_SHADOW | CAPY_COMP_CAP_BACKDROP_BLUR |
                  CAPY_COMP_CAP_PROPORTIONAL_FONT | CAPY_COMP_CAP_ICON_ATLAS |
                  CAPY_COMP_CAP_KENNEY_CURSORS | CAPY_COMP_CAP_SMP_TILES;
  if (g_buffer_count >= 3u) caps |= CAPY_COMP_CAP_TRIPLE_BUFFER;
#ifndef UNIT_TEST
  if (virtio_gpu_is_active()) caps |= CAPY_COMP_CAP_VIRTIO_GPU_2D;
#endif
  return caps;
}

void comp2_metrics_get(struct compositor_v2_metrics *out) {
  if (!out) return;
  *out = g_metrics_v2;
}

void comp2_metrics_reset(void) {
  g_metrics_v2.frames_presented = 0u;
  g_metrics_v2.cursor_updates = 0u;
  g_metrics_v2.vblank_ticks = 0u;
  g_metrics_v2.dropped_frames = 0u;
  g_metrics_v2.last_paint_us = 0u;
  g_metrics_v2.max_paint_us = 0u;
  g_metrics_v2.p95_paint_us = 0u;
  g_metrics_v2.max_cursor_interval_us = 0u;
  g_metrics_v2.blur_cache_hits = 0u;
  g_metrics_v2.blur_cache_misses = 0u;
  g_metrics_v2.smp_tile_jobs = 0u;
  comp_cursor_reset_timer();
}

void comp2_metrics_record_paint(uint64_t paint_us, int dropped) {
  g_metrics_v2.last_paint_us = paint_us;
  if (paint_us > g_metrics_v2.max_paint_us) g_metrics_v2.max_paint_us = paint_us;
  if (g_metrics_v2.p95_paint_us == 0u) g_metrics_v2.p95_paint_us = paint_us;
  else {
    g_metrics_v2.p95_paint_us =
        (g_metrics_v2.p95_paint_us * 15u + paint_us) / 16u;
  }
  if (dropped) g_metrics_v2.dropped_frames++;
}

void comp2_metrics_record_cursor(uint64_t interval_us) {
  g_metrics_v2.cursor_updates++;
  if (interval_us > g_metrics_v2.max_cursor_interval_us) {
    g_metrics_v2.max_cursor_interval_us = interval_us;
  }
}

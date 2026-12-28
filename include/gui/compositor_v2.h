#ifndef GUI_COMPOSITOR_V2_H
#define GUI_COMPOSITOR_V2_H

#include "gui/compositor.h"
#include "gui/compositor_assets_ids.h"
#include <stddef.h>
#include <stdint.h>

#define CAPY_COMPOSITOR_V2_ABI_VERSION 1u

/* Negotiable capabilities exposed via capy_compositor_v2_capabilities(). */
#define CAPY_COMP_CAP_LINEAR_ALPHA      (1u << 0)
#define CAPY_COMP_CAP_SDF_ROUNDED_RECT  (1u << 1)
#define CAPY_COMP_CAP_SHADOW            (1u << 2)
#define CAPY_COMP_CAP_BACKDROP_BLUR     (1u << 3)
#define CAPY_COMP_CAP_PROPORTIONAL_FONT (1u << 4)
#define CAPY_COMP_CAP_TRIPLE_BUFFER     (1u << 5)
#define CAPY_COMP_CAP_SMP_TILES         (1u << 6)
#define CAPY_COMP_CAP_VIRTIO_GPU_2D     (1u << 7)
#define CAPY_COMP_CAP_ICON_ATLAS        (1u << 8)
#define CAPY_COMP_CAP_KENNEY_CURSORS    (1u << 9)

/* CAPY_DL_PLUGIN_OP IDs negotiated between CapyUI and CapyDisplay 2.0. */
#define CAPY_DL_PLUGIN_ROUNDED_RECT     0x43440001u
#define CAPY_DL_PLUGIN_ROUNDED_BORDER   0x43440002u
#define CAPY_DL_PLUGIN_SHADOW           0x43440003u
#define CAPY_DL_PLUGIN_BACKDROP_BLUR    0x43440004u
#define CAPY_DL_PLUGIN_ICON             0x43440005u
#define CAPY_DL_PLUGIN_APP_PLAQUE       0x43440006u

enum capy_gpu_backend_kind {
  CAPY_GPU_BACKEND_NONE = 0,
  CAPY_GPU_BACKEND_GOP_FB = 1,
  CAPY_GPU_BACKEND_VIRTIO_2D = 2,
  CAPY_GPU_BACKEND_VMWARE_SVGA = 3,
  CAPY_GPU_BACKEND_BOCHS_VBE = 4
};

enum capy_shell_mode {
  CAPY_SHELL_AGUAS = 0,
  CAPY_SHELL_CLASSIC = 1
};

enum capy_glass_style {
  CAPY_GLASS_NONE = 0,
  CAPY_GLASS_LIGHT = 1,
  CAPY_GLASS_DARK = 2,
  CAPY_GLASS_CHROME_ONLY = 3
};

struct gui_theme_v2 {
  uint32_t wallpaper_fallback;
  uint32_t desktop_scrim;
  uint32_t text_primary;
  uint32_t text_secondary;
  uint32_t panel_bg;
  uint32_t card_bg;
  uint32_t sidebar_bg;
  uint32_t glass_tint;
  uint8_t  glass_alpha;
  uint8_t  dark_mode;
  uint8_t  reduce_transparency;
  uint8_t  reduce_motion;
  uint8_t  max_performance;
  uint8_t  wallpaper_id;
  uint8_t  shell_mode;
  uint8_t  dock_magnification;
  uint32_t border_subtle;
  uint32_t border_strong;
  uint32_t accent;
  uint32_t selection_bg;
  uint32_t selection_fg;
  uint32_t warning_bg;
  uint32_t warning_fg;
  uint32_t danger_bg;
  uint32_t danger_fg;
  uint32_t capyai_accent;
  uint32_t shadow_rgb;
  uint8_t  brightness_pct;
};

struct compositor_v2_metrics {
  uint64_t frames_presented;
  uint64_t cursor_updates;
  uint64_t vblank_ticks;
  uint64_t dropped_frames;
  uint64_t last_paint_us;
  uint64_t max_paint_us;
  uint64_t p95_paint_us;
  uint64_t max_cursor_interval_us;
  uint64_t blur_cache_hits;
  uint64_t blur_cache_misses;
  uint64_t smp_tile_jobs;
  uint32_t active_buffers;
  uint32_t buffer_tier_pages;
  uint8_t  gpu_backend_kind;
  uint8_t  degradation_level;
  uint8_t  avx2_enabled;
  uint8_t  reserved;
};

/* Lifecycle & capability / settings queries. */
void capy_compositor_v2_init(uint32_t width, uint32_t height, uint32_t pitch);
void capy_compositor_v2_shutdown(void);
uint32_t capy_compositor_v2_capabilities(void);
const struct gui_theme_v2 *comp2_theme(void);
void comp2_set_visual_prefs(uint32_t accent_rgb, uint8_t wallpaper_id,
                            uint8_t reduce_transparency, uint8_t reduce_motion,
                            uint8_t max_performance, uint8_t shell_mode,
                            uint8_t brightness_pct);
void comp2_set_dark_mode(int dark);
void comp2_set_dock_magnification(int enabled);
void comp2_set_suppress_windows(int suppress);
void comp2_apply_theme_tokens(const char *theme_name);
void comp2_metrics_get(struct compositor_v2_metrics *out);
void comp2_metrics_reset(void);
void comp2_metrics_record_paint(uint64_t paint_us, int dropped);
void comp2_metrics_record_cursor(uint64_t interval_us);
void comp2_set_titlebar_press(uint32_t win_id, int btn_idx);
uint32_t comp2_anim_ease_out_q10(uint32_t t_q10);
int comp2_anim_has_active(void);
int comp2_anim_needs_frame(void);
int32_t comp2_anim_workspace_offset_x(void);
void comp2_anim_set_enabled_for_test(int enabled);
void comp2_anim_advance_test_us(uint64_t delta_us);

/* Color & linear-light alpha math. */
uint32_t comp2_blend_over_argb(uint32_t dst_rgb, uint32_t src_rgb, uint8_t alpha);
uint32_t comp2_blend_over_cov(uint32_t dst_rgb, uint32_t src_rgb, uint8_t alpha,
                              uint8_t cov255);
void comp2_blend_scanline(uint32_t *dst, uint32_t src_rgb, uint8_t alpha,
                          size_t count);
void comp2_fill_rect_alpha(struct gui_surface *dst, const struct gui_rect *clip,
                           const struct gui_rect *rect, uint32_t color_rgb,
                           uint8_t alpha);
void comp2_fill_rounded_rect(struct gui_surface *dst, const struct gui_rect *clip,
                             const struct gui_rect *rect, uint32_t radius,
                             uint32_t color_rgb, uint8_t alpha);
void comp2_fill_rounded_rect_vgrad(struct gui_surface *dst,
                                   const struct gui_rect *clip,
                                   const struct gui_rect *rect, uint32_t radius,
                                   uint32_t top_rgb, uint32_t bottom_rgb,
                                   uint8_t alpha);
uint32_t comp2_adjust_brightness(uint32_t rgb, uint32_t pct_100);
void comp2_stroke_rounded_rect(struct gui_surface *dst,
                               const struct gui_rect *clip,
                               const struct gui_rect *rect, uint32_t radius,
                               uint32_t border_w, uint32_t color_rgb,
                               uint8_t alpha);
void comp2_draw_circle_aa(struct gui_surface *dst, const struct gui_rect *clip,
                          int32_t cx, int32_t cy, int32_t radius,
                          uint32_t color_rgb, uint8_t alpha);
void comp2_draw_line_aa(struct gui_surface *dst, const struct gui_rect *clip,
                        int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                        uint32_t color_rgb, uint8_t alpha);
void comp2_draw_glass_rim(struct gui_surface *dst, const struct gui_rect *clip,
                          const struct gui_rect *rect, uint32_t radius,
                          uint32_t outer_rgb, uint8_t outer_alpha,
                          uint8_t top_sheen_alpha);
void comp2_blit_glass_window_body(struct gui_window *win,
                                  struct gui_surface *dst,
                                  const struct gui_rect *clip,
                                  uint32_t title_h);
void comp2_render_window_outline(struct gui_window *win,
                                 struct gui_surface *dst,
                                 const struct gui_rect *clip,
                                 uint32_t title_h);

/* Regional effects (shadows & 12px separable backdrop blur). */
void comp2_draw_shadow(struct gui_surface *dst, const struct gui_rect *clip,
                       const struct gui_rect *rect, uint32_t corner_radius,
                       int32_t dy, uint32_t blur_radius, uint32_t color_rgb,
                       uint8_t max_alpha);
void comp2_backdrop_blur_region(struct gui_surface *dst,
                                const struct gui_rect *clip,
                                const struct gui_rect *rect, uint32_t radius,
                                uint32_t tint_rgb, uint8_t tint_alpha,
                                uint32_t border_rgb, uint8_t border_alpha,
                                uint32_t corner_radius);
void comp2_blur_cache_invalidate_all(void);
void comp2_blur_cache_invalidate_rect(const struct gui_rect *rect);
const struct gui_rect *comp2_render_clip(void);

/* Triple-buffered output surface + damage + SMP tile dispatch + GPU present. */
int comp2_buffers_configure(uint32_t width, uint32_t height, uint32_t pitch_bytes,
                            uint32_t *legacy_fb);
int comp2_resize_display(uint32_t *fb, uint32_t width, uint32_t height,
                         uint32_t pitch);
void comp2_buffers_release(void);
uint32_t *comp2_buffers_write_ptr(void);
uint32_t comp2_buffers_stride_pixels(void);
uint32_t comp2_buffers_active_count(void);
uint8_t comp2_buffers_degradation_level(void);
void comp2_buffers_note_damage(const struct gui_rect *rect);
void comp2_buffers_collect_damage(struct gui_rect *out_rects, uint32_t max_rects,
                                  uint32_t *out_count, int *out_full);
void comp2_buffers_present(const struct gui_rect *rects, uint32_t count,
                           int full_frame);
uint32_t comp2_tiles_compose_solid_or_copy(uint32_t *dst, const uint32_t *src,
                                           uint32_t stride_px,
                                           const struct gui_rect *rect,
                                           uint32_t fill_rgb, int use_src);

/* Wallpaper surface manager (decode via CapyCodecs outside paint loop). */
void comp2_wallpaper_set_active(uint8_t wallpaper_id);
int comp2_wallpaper_set_custom_file(const char *vfs_path);
int comp2_wallpaper_set_custom_memory(const uint8_t *file_bytes,
                                      size_t file_size, uint32_t width,
                                      uint32_t height);
const char *comp2_wallpaper_custom_path(void);
void comp2_wallpaper_warm(uint32_t width, uint32_t height);
uint8_t comp2_wallpaper_active_id(void);
void comp2_wallpaper_blit(struct gui_surface *dst, const struct gui_rect *rect);
uint32_t comp2_wallpaper_solid_color(uint8_t wallpaper_id);
int comp2_decode_thumbnail_xrgb(const uint8_t *file_bytes, size_t file_size,
                                uint32_t *dst_xrgb, uint32_t dst_w,
                                uint32_t dst_h);

/* Proportional Noto Sans typography + legacy fallback. */
void comp2_font_init(void);
int comp2_font_available(void);
uint32_t comp2_text_line_height(uint8_t role);
uint32_t comp2_measure_text(uint8_t role, const char *utf8);
void comp2_draw_text(struct gui_surface *dst, const struct gui_rect *clip,
                     int32_t x, int32_t y, uint8_t role, const char *utf8,
                     uint32_t color_rgb, uint8_t alpha);
void comp2_draw_text_ellipsized(struct gui_surface *dst,
                                const struct gui_rect *clip, int32_t x,
                                int32_t y, uint32_t max_w, uint8_t role,
                                const char *utf8, uint32_t color_rgb,
                                uint8_t alpha);

/* CC0 Line 01 icon atlas, app squircle plaques & Kenney 32x32 cursors. */
void comp2_assets_init(void);
void comp2_assets_shutdown(void);
void comp2_draw_icon(struct gui_surface *dst, const struct gui_rect *clip,
                     int32_t x, int32_t y, uint32_t size_px, uint16_t icon_id,
                     uint32_t color_rgb, uint8_t alpha);
void comp2_draw_app_plaque(struct gui_surface *dst, const struct gui_rect *clip,
                           int32_t x, int32_t y, uint32_t size_px,
                           uint8_t plaque_id, uint8_t alpha);
int comp2_cursor_sample(enum comp_cursor_kind kind, uint32_t *out_w,
                        uint32_t *out_h, int32_t *out_hx, int32_t *out_hy,
                        const uint8_t **out_pixels);
int comp2_cursor_sample_ex(enum comp_cursor_kind kind, uint32_t *out_w,
                           uint32_t *out_h, int32_t *out_hx, int32_t *out_hy,
                           const uint8_t **out_pixels, uint8_t *out_bpp);

#endif /* GUI_COMPOSITOR_V2_H */

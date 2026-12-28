#ifndef GUI_CORE_INTERNAL_COMPOSITOR_V2_INTERNAL_H
#define GUI_CORE_INTERNAL_COMPOSITOR_V2_INTERNAL_H

#include "gui/compositor_v2.h"
#include "gui/core/internal/compositor_internal.h"

#define COMP2_WEAK_ASSET __attribute__((weak))

extern const uint8_t capyos_wp_igarape_start[] COMP2_WEAK_ASSET;
extern const uint8_t capyos_wp_igarape_end[] COMP2_WEAK_ASSET;
extern const uint8_t capyos_wp_vazante_start[] COMP2_WEAK_ASSET;
extern const uint8_t capyos_wp_vazante_end[] COMP2_WEAK_ASSET;
extern const uint8_t capyos_wp_buriti_start[] COMP2_WEAK_ASSET;
extern const uint8_t capyos_wp_buriti_end[] COMP2_WEAK_ASSET;
extern const uint8_t capyos_icons_pack_start[] COMP2_WEAK_ASSET;
extern const uint8_t capyos_icons_pack_end[] COMP2_WEAK_ASSET;
extern const uint8_t capyos_cursors_pack_start[] COMP2_WEAK_ASSET;
extern const uint8_t capyos_cursors_pack_end[] COMP2_WEAK_ASSET;
extern const uint8_t capyos_font_noto_pack_start[] COMP2_WEAK_ASSET;
extern const uint8_t capyos_font_noto_pack_end[] COMP2_WEAK_ASSET;

uint8_t comp2_corner_coverage(int32_t lx, int32_t ly, int32_t w, int32_t h,
                              int32_t r);

int comp2_surface_clip(const struct gui_surface *dst,
                       const struct gui_rect *clip,
                       const struct gui_rect *rect, struct gui_rect *out);
uint32_t comp2_apply_brightness(uint32_t rgb, uint8_t brightness_pct);
uint64_t comp2_scene_generation_get(void);
void comp2_scene_generation_bump(void);
void comp2_blur_cache_release_all(void);
void comp2_wallpaper_release_all(void);
void comp_cursor_reset_timer(void);
void comp_service_pump(void);
void comp2_copy_pixels_sse2(uint32_t *dst, const uint32_t *src, size_t pixels);
int comp2_windows_suppressed(void);
void comp_cursor_set_vgpu_flush_suppressed(int suppressed);
uint32_t comp2_tiles_upsample_blur_ds2(uint32_t *dst, uint32_t dst_stride_px,
                                       const struct gui_rect *area,
                                       int32_t bounds_x, int32_t bounds_y,
                                       const uint32_t *src, uint32_t sbw,
                                       uint32_t sbh);
uint32_t comp2_tiles_upsample_blur_ds3(uint32_t *dst, uint32_t dst_stride_px,
                                       const struct gui_rect *area,
                                       int32_t bounds_x, int32_t bounds_y,
                                       const uint32_t *src, uint32_t sbw,
                                       uint32_t sbh);
uint32_t comp2_tiles_blend_scaled(uint32_t *dst, uint32_t dst_stride_px,
                                  const struct gui_rect *area,
                                  int32_t dst_origin_x, int32_t dst_origin_y,
                                  const uint32_t *src, uint32_t sw, uint32_t sh,
                                  uint32_t x_step_q16, uint32_t y_step_q16,
                                  uint32_t alpha, uint32_t src_skip_top);
uint32_t comp2_tiles_blit_glass_body(
    uint32_t *dst, uint32_t dst_stride_px, const struct gui_rect *area,
    const uint32_t *src, uint32_t src_stride_px, int32_t win_x, int32_t win_y,
    uint32_t win_w, uint32_t total_h, uint32_t title_h, uint32_t corner_r,
    uint32_t primary_bg, uint32_t c_card, uint32_t c_side, uint32_t c_panel,
    uint32_t bg_alpha, int use_glass, int is_dark);
void comp2_render_window_chrome(struct gui_window *win, struct gui_surface *dst,
                                const struct gui_rect *clip, uint32_t title_h);
void comp2_window_glass_backdrop_params(const struct gui_window *win,
                                        uint32_t *out_tint, uint8_t *out_alpha);
void comp2_anim_reset(void);
void comp2_anim_step(uint64_t now_us);
void comp2_anim_start_open(uint32_t win_id);
void comp2_anim_start_close(const struct gui_window *win);
void comp2_anim_start_minimize(const struct gui_window *win);
void comp2_anim_start_workspace_slide(uint8_t old_ws, uint8_t new_ws);
int comp2_anim_render_window(struct gui_window *win, uint32_t *buf,
                             uint32_t buf_stride, const struct gui_rect *clip);
void comp2_anim_render_ghosts(uint32_t *buf, uint32_t buf_stride,
                              const struct gui_rect *clip);

extern struct gui_theme_v2 g_theme_v2;
extern struct compositor_v2_metrics g_metrics_v2;

#endif

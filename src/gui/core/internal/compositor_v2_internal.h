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

int comp2_surface_clip(const struct gui_surface *dst,
                       const struct gui_rect *clip,
                       const struct gui_rect *rect, struct gui_rect *out);
uint32_t comp2_apply_brightness(uint32_t rgb, uint8_t brightness_pct);
uint64_t comp2_scene_generation_get(void);
void comp2_scene_generation_bump(void);
void comp2_blur_cache_release_all(void);
void comp2_wallpaper_release_all(void);
void comp_cursor_reset_timer(void);

extern struct gui_theme_v2 g_theme_v2;
extern struct compositor_v2_metrics g_metrics_v2;

#endif

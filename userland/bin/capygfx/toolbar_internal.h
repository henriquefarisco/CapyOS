#ifndef CAPYOS_CAPYGFX_TOOLBAR_INTERNAL_H
#define CAPYOS_CAPYGFX_TOOLBAR_INTERNAL_H

#include "toolbar.h"

struct capygfx_toolbar_rect tb_make_rect(uint32_t x, uint32_t y, uint32_t w,
                                         uint32_t h, uint32_t max_w,
                                         uint32_t max_h);
size_t tb_visible_start(const struct capygfx_toolbar *toolbar,
                        const struct capygfx_toolbar_layout *layout);
int tb_state_is_error(enum browser_navigation_state state);
int tb_is_https_url(const struct capygfx_toolbar *tb);
void tb_popover_rect(const struct capygfx_toolbar_layout *layout,
                     uint32_t surface_w, uint32_t surface_h,
                     struct capygfx_toolbar_rect *out,
                     struct capygfx_toolbar_rect *out_link_btn);

#endif /* CAPYOS_CAPYGFX_TOOLBAR_INTERNAL_H */

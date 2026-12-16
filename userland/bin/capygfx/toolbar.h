#ifndef CAPYOS_CAPYGFX_TOOLBAR_H
#define CAPYOS_CAPYGFX_TOOLBAR_H

/* Pure pixel toolbar + interaction model for Navegador Capy (ring-3 graphical
 * browser). Aligned with Refinamento-Layout/image6.png on desktop surfaces
 * (>= 480x300) while preserving exact 40px compact geometry on 320x240 test
 * surfaces. Owns no window or network resources. */

#include <stddef.h>
#include <stdint.h>

#include "browser_navigation.h"
#include "display_list.h"

#define CAPYGFX_TOOLBAR_HEIGHT          40u
#define CAPYGFX_TOOLBAR_DESKTOP_HEIGHT  72u
#define CAPYGFX_TOOLBAR_GLYPH_W         8u
#define CAPYGFX_TOOLBAR_GLYPH_H         8u
#define CAPYGFX_TOOLBAR_DETAIL_MAX      112u

struct capygfx_toolbar_rect {
  uint32_t x;
  uint32_t y;
  uint32_t width;
  uint32_t height;
};

struct capygfx_toolbar_layout {
  struct capygfx_toolbar_rect back;
  struct capygfx_toolbar_rect forward;
  struct capygfx_toolbar_rect reload;
  struct capygfx_toolbar_rect address;
  struct capygfx_toolbar_rect go;
  struct capygfx_toolbar_rect bookmark;
  struct capygfx_toolbar_rect shield;
  struct capygfx_toolbar_rect downloads;
  struct capygfx_toolbar_rect menu;
  struct capygfx_toolbar_rect status;
  int desktop_mode;
  uint32_t address_text_pad;
  uint32_t toolbar_height;
  uint32_t page_y;
  uint32_t page_height;
};

enum capygfx_toolbar_action {
  CAPYGFX_TOOLBAR_ACTION_NONE = 0,
  CAPYGFX_TOOLBAR_ACTION_BACK,
  CAPYGFX_TOOLBAR_ACTION_FORWARD,
  CAPYGFX_TOOLBAR_ACTION_RELOAD,
  CAPYGFX_TOOLBAR_ACTION_GO,
  CAPYGFX_TOOLBAR_ACTION_FOCUS_ADDRESS,
  CAPYGFX_TOOLBAR_ACTION_BOOKMARK,
  CAPYGFX_TOOLBAR_ACTION_SECURITY,
  CAPYGFX_TOOLBAR_ACTION_DOWNLOADS,
  CAPYGFX_TOOLBAR_ACTION_MENU
};

struct capygfx_toolbar {
  char address[BROWSER_NAVIGATION_URL_MAX];
  size_t address_len;
  size_t cursor;
  int address_focused;
  int select_all;
  int can_back;
  int can_forward;
  int is_bookmarked;
  int private_mode;
  uint32_t trackers_blocked;
  uint32_t downloads_count;
  enum capygfx_toolbar_action hovered_action;
  enum browser_navigation_state navigation_state;
  int http_status;
  char detail[CAPYGFX_TOOLBAR_DETAIL_MAX];
};

void capygfx_toolbar_init(struct capygfx_toolbar *toolbar);

void capygfx_toolbar_sync_navigation(
    struct capygfx_toolbar *toolbar,
    const struct browser_navigation *navigation);

int capygfx_toolbar_set_address(struct capygfx_toolbar *toolbar,
                                const char *address);

void capygfx_toolbar_set_detail(struct capygfx_toolbar *toolbar,
                                const char *detail);

void capygfx_toolbar_compute_layout(uint32_t width, uint32_t height,
                                    struct capygfx_toolbar_layout *out);

enum capygfx_toolbar_action capygfx_toolbar_hit_test(
    const struct capygfx_toolbar *toolbar,
    const struct capygfx_toolbar_layout *layout, int32_t x, int32_t y);

enum capygfx_toolbar_action capygfx_toolbar_mouse_down(
    struct capygfx_toolbar *toolbar,
    const struct capygfx_toolbar_layout *layout, int32_t x, int32_t y);

enum capygfx_toolbar_action capygfx_toolbar_key(
    struct capygfx_toolbar *toolbar, uint32_t keycode);

int capygfx_toolbar_draw(const struct capygfx_toolbar *toolbar, uint32_t *pixels,
                         uint32_t width, uint32_t height);

int capygfx_toolbar_link_hit_test(const struct capy_dl *display_list,
                                  int32_t window_x, int32_t window_y,
                                  uint32_t page_y, int32_t scroll_x,
                                  int32_t scroll_y, uint32_t cell_width,
                                  uint32_t cell_height, char *out_url,
                                  size_t out_url_cap);

#endif /* CAPYOS_CAPYGFX_TOOLBAR_H */

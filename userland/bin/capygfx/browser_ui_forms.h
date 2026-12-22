/*
 * userland/bin/capygfx/browser_ui_forms.h — Interactive HTML form input
 * editing/submission (HTML5/Web forms) and Navegador Capy overflow
 * menu popover. Pure freestanding C (no libc, no heap).
 */
#ifndef CAPYOS_CAPYGFX_BROWSER_UI_FORMS_H
#define CAPYOS_CAPYGFX_BROWSER_UI_FORMS_H

#include <stddef.h>
#include <stdint.h>

#include "browser_navigation.h"
#include "display_list.h"
#include "dom.h"

#define BROWSER_FORM_INPUT_MAX 256u
#define BROWSER_FORM_POST_MAX  2048u

struct browser_form_state {
  size_t focused_dom_node;
  char text[BROWSER_FORM_INPUT_MAX];
  size_t len;
  size_t cursor;
  char last_url[BROWSER_NAVIGATION_URL_MAX];
};

void browser_forms_reset(struct browser_form_state *st);

/* Hit-test INPUT and BUTTON display-list nodes.
 * Returns:
 *   0 = no form control hit
 *   1 = INPUT focused (redraw needed)
 *   2 = SUBMIT triggered (out_url / out_post_body / out_is_post populated) */
int browser_forms_mouse_down(struct browser_form_state *st,
                             struct capy_dom_doc *dom,
                             const struct capy_dl *dl, const char *base_url,
                             int32_t mouse_x, int32_t mouse_y, uint32_t page_y,
                             int32_t scroll_y, uint32_t cell_w, uint32_t cell_h,
                             char *out_url, size_t out_url_cap,
                             char *out_post_body, size_t out_post_cap,
                             int *out_is_post);

/* Feed keycode to focused form input.
 * Returns: 0 = not handled, 1 = edited/redraw, 2 = Enter submitted form. */
int browser_forms_key(struct browser_form_state *st, struct capy_dom_doc *dom,
                      const struct capy_dl *dl, const char *base_url,
                      uint32_t keycode, char *out_url, size_t out_url_cap,
                      char *out_post_body, size_t out_post_cap,
                      int *out_is_post);

/* Insert a committed UTF-8 sequence (e.g. from IME dead-key composition) into
 * the currently focused form control without splitting multibyte characters.
 * Returns 1 if inserted (redraw needed), 0 if ignored/full/unfocused. */
int browser_forms_insert_utf8(struct browser_form_state *st,
                              struct capy_dom_doc *dom,
                              const char *utf8, size_t len);

/* Overflow menu popover (anchored under toolbar kebab button). */
void browser_menu_draw(uint32_t *pixels, uint32_t width, uint32_t height,
                       uint32_t anchor_right_x, uint32_t anchor_y,
                       int private_mode, int hover_row);

/* Returns 1 and writes target URL when a menu item is clicked; returns 0 if
 * clicked outside (caller closes menu). */
int browser_menu_click(uint32_t width, uint32_t height, uint32_t anchor_right_x,
                       uint32_t anchor_y, int32_t mx, int32_t my,
                       char *out_url, size_t out_url_cap);

int browser_menu_hover(uint32_t width, uint32_t height, uint32_t anchor_right_x,
                       uint32_t anchor_y, int32_t mx, int32_t my);

#endif /* CAPYOS_CAPYGFX_BROWSER_UI_FORMS_H */

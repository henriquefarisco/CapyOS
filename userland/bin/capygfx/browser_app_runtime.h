/*
 * userland/bin/capygfx/browser_app_runtime.h — Live persistent CapyJS runtime,
 * Canvas 2D pixel resolver, external script fetcher (CSP/anti-tracker gated),
 * DOM re-layout on JS mutation, and <meta refresh> / JS location redirect
 * controller for Navegador Capy.
 *
 * Pure freestanding C (no libc, large state in .bss).
 */
#ifndef CAPYOS_CAPYGFX_BROWSER_APP_RUNTIME_H
#define CAPYOS_CAPYGFX_BROWSER_APP_RUNTIME_H

#include <stddef.h>
#include <stdint.h>

#include "browser_fetch.h"
#include "browser_navigation.h"
#include "browser_resources.h"
#include "capy_js.h"
#include "layout_px.h"
#include "page_render.h"

/* Update the active pixel display list used for getBoundingClientRect(). */
void browser_rt_set_dl_px(const struct capy_dl_px *dl_px);

/* Provide stylesheet + style tree arenas for live window.getComputedStyle(). */
void browser_rt_set_style_ctx(const struct capy_style_sheet *sheet,
                              struct capy_style_tree *tree);

/* Dispatch mouse event using pixel display list hit-testing when available. */
int browser_rt_dispatch_mouse_px(struct capy_page *page, const char *page_url,
                                 uint32_t page_width, const char *event_type,
                                 int32_t mouse_x, int32_t mouse_y,
                                 uint32_t page_y, int32_t scroll_y,
                                 uint32_t cell_w, uint32_t cell_h, int button,
                                 const struct capy_dl_px *dl_px,
                                 char *out_redirect, size_t out_redirect_cap);

/* Return 1 (clearing flag) if JS mutated DOM media elements since last check. */
int browser_rt_take_media_dirty(void);

/* Lookup generic MediaSource buffer bytes for blob:capy-mse/<id>. */
int browser_rt_get_mse_buffer(const char *blob_url, const uint8_t **out_bytes,
                              size_t *out_len, char *mime_out,
                              size_t mime_cap);

/* Initialize live persistent CapyJS runtime for `page`, execute inline scripts
 * (when permitted by CSP) and allowed external <script src="..."> scripts,
 * and refresh layout/display-list if scripts mutated the DOM.
 * Returns 1 if a JS redirect or <meta http-equiv="refresh"> was requested
 * (writing target URL to `out_redirect`), 0 otherwise. */
int browser_rt_start_page(struct capy_page *page,
                          const struct browser_resources *res,
                          struct browser_fetch_ctx *fetch,
                          struct http_response *scratch_resp,
                          const char *page_url, int page_secure,
                          int compatibility_mode, long now_ticks,
                          uint32_t page_width, uint32_t page_height,
                          char *out_redirect, size_t out_redirect_cap);

/* Reset/stop the live runtime (e.g. on navigation error or compatibility mode). */
void browser_rt_reset(void);

/* Advance timers and requestAnimationFrame callbacks at `now_ms`.
 * Re-renders DOM->layout->display_list if JS mutated DOM.
 * Returns 1 if redraw needed, 2 if a JS redirect was requested (into
 * `out_redirect`), 0 if idle. */
int browser_rt_tick(struct capy_page *page, const char *page_url,
                    uint32_t page_width, uint64_t now_ms,
                    char *out_redirect, size_t out_redirect_cap);

/* Dispatch a CapyOS keycode ("keydown" / "keyup") to live JS event listeners.
 * Returns 1 if redraw needed, 2 if redirect requested, 0 otherwise. */
int browser_rt_dispatch_key(struct capy_page *page, const char *page_url,
                            uint32_t page_width, const char *event_type,
                            uint32_t keycode, char *out_redirect,
                            size_t out_redirect_cap);

/* Dispatch mouse event ("click" / "mousedown" / "mousemove") to live JS
 * listeners (coordinates relative to viewport or target canvas). */
int browser_rt_dispatch_mouse(struct capy_page *page, const char *page_url,
                              uint32_t page_width, const char *event_type,
                              int32_t mouse_x, int32_t mouse_y,
                              uint32_t page_y, int32_t scroll_y,
                              uint32_t cell_w, uint32_t cell_h, int button,
                              char *out_redirect, size_t out_redirect_cap);

/* Pixel resolver callback for capyos_browser_render_pixels_ex(). */
int browser_rt_resolve_canvas(void *ctx, size_t dom_node,
                              const uint32_t **pixels, uint32_t *width,
                              uint32_t *height);

/* Returns 1 if the current page has any active timers, rAF, or canvases. */
int browser_rt_is_active(void);

/* P17b-3: Focus/edit inline contentEditable nodes directly through CapyJS 2.0. */
void browser_rt_edit_focus(size_t dom_node);
int browser_rt_edit_insert_utf8(struct capy_page *page, const char *page_url,
                                uint32_t page_width, const char *utf8,
                                size_t len, char *out_redirect,
                                size_t out_redirect_cap);
size_t browser_rt_edit_get_text(char *out, size_t out_cap);

/* P15b-2g: Consumer hooks for dynamic import() and cooperative slice ticks. */
int browser_rt_dynamic_import(const char *specifier, char *out_err,
                              size_t out_err_cap);
int browser_rt_step_scheduler(uint32_t budget_ms, uint64_t now_ms);

/* P16b-3: Private-mode storage hooks (implemented in browser_app_rt_storage.c). */
void browser_rt_storage_set_private_mode(int enabled);
void browser_rt_storage_clear_private(void);

#endif /* CAPYOS_CAPYGFX_BROWSER_APP_RUNTIME_H */

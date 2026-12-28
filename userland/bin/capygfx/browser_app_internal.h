/*
 * userland/bin/capygfx/browser_app_internal.h — Shared .bss state and internal
 * entry points across browser_app.c, browser_app_input.c and browser_app_smoke.c.
 */
#ifndef CAPYOS_USERLAND_CAPYGFX_BROWSER_APP_INTERNAL_H
#define CAPYOS_USERLAND_CAPYGFX_BROWSER_APP_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

#include <capylibc/capy_gfx.h>

#include "browser_app_modules.h"
#include "browser_app_sandbox_idb.h"
#include "browser_downloads.h"
#include "browser_fetch.h"
#include "browser_history.h"
#include "browser_ime_clipboard.h"
#include "browser_media.h"
#include "browser_navigation.h"
#include "browser_render_pixel.h"
#include "browser_resources.h"
#include "browser_ui_forms.h"
#include "css_style.h"
#include "layout_px.h"
#include "page_budget.h"
#include "page_render.h"
#include "toolbar.h"

#define CAPYGFX_START_URL "http://start.capyos/"

#ifdef CAPYGFX_SITE_SMOKE
#undef CAPYGFX_INITIAL_URL
#define CAPYGFX_INITIAL_URL "http://10.0.2.2:18082/start"
#elif defined(CAPYGFX_REAL_SITE_LIVENESS_SMOKE)
#ifndef CAPYGFX_INITIAL_URL
#define CAPYGFX_INITIAL_URL "http://10.0.2.2:18082/real-site"
#endif
#elif !defined(CAPYGFX_INITIAL_URL)
#define CAPYGFX_INITIAL_URL CAPYGFX_START_URL
#endif

#ifndef CAPYGFX_REAL_SITE_2_URL
#define CAPYGFX_REAL_SITE_2_URL CAPYGFX_INITIAL_URL
#endif
#ifndef CAPYGFX_REAL_SITE_3_URL
#define CAPYGFX_REAL_SITE_3_URL CAPYGFX_INITIAL_URL
#endif

#define APP_CELL_W 8u
#define APP_CELL_H 16u
#define APP_DOCUMENT_MAX (16u * 1024u * 1024u)
#define APP_SURFACE_MAX_W 1920u
#define APP_SURFACE_MAX_H 1080u

struct browser_app_state {
  struct browser_fetch_ctx fetch;
  struct browser_navigation navigation;
  struct capygfx_toolbar toolbar;
  struct capy_page *page;
  struct browser_resources *resources;
  struct page_budget budget;
  struct http_response http_response;
  struct browser_history_store history;
  struct browser_download_manager downloads;
  struct browser_form_state forms;
  struct capy_ime_state ime;
  struct capy_clipboard_gate clipboard;
  struct capy_file_pick_state file_pick;
  uint8_t *document;
  char *css;
  size_t css_len;
  const struct capy_dl *display_list;
  struct capy_style_sheet *style_sheet;
  struct capy_style_tree *style_tree;
  struct capy_dl_px *dl_px;
  int have_dl_px;
  struct capyos_browser_pixel_opts pixel_opts;
  int32_t scroll_y;
  int32_t max_scroll_y;
  int page_secure;
  int compatibility_mode;
  int menu_open;
  int menu_hover;
  int scrollbar_hover;
  unsigned int soft_redirects;
  int pending_post;
  char pending_post_body[BROWSER_FORM_POST_MAX];
  char pending_redirect[BROWSER_NAVIGATION_URL_MAX];
};

extern struct browser_app_state g_app;

int browser_app_ensure_arenas(void);
size_t browser_app_len(const char *s);
int browser_app_equal(const char *a, const char *b);
void browser_app_copy_str(char *dst, size_t cap, const char *src);
void browser_app_diagnostic(const char *message);
long browser_app_now(void);
uint64_t browser_app_now_ms(void);
struct browser_media_env browser_app_media_env(void);
int browser_app_build_page(uint32_t page_width, uint32_t page_height);
int browser_app_present(int window, uint32_t *pixels, uint32_t width,
                        uint32_t height);
int browser_app_do_navigation(enum capygfx_toolbar_action action,
                              const char *target, int window, uint32_t *pixels,
                              uint32_t width, uint32_t height);
int browser_app_scroll_by(int32_t delta);

/* browser_app_input.c */
void browser_app_parse_css(uint32_t page_width, uint32_t page_height);
int browser_app_sample_animations(uint32_t page_width, uint32_t page_height,
                                  uint64_t now_ms);
void browser_app_rebuild_dl_px(uint32_t page_width, uint32_t page_height);
int browser_app_handle_event(const struct capy_gfx_event *event, int window,
                             uint32_t *pixels, uint32_t *width_io,
                             uint32_t *height_io, int *running_io,
                             int *redraw_io);

/* browser_app_smoke.c: returns 1 if smoke finished (*exit_rc_out valid),
 * 0 to continue into the interactive event loop, -1 on startup failure. */
int browser_app_run_startup(int window, uint32_t *pixels, uint32_t width,
                            uint32_t height, int *exit_rc_out);

#endif /* CAPYOS_USERLAND_CAPYGFX_BROWSER_APP_INTERNAL_H */

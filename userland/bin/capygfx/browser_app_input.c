/*
 * userland/bin/capygfx/browser_app_input.c — Interactive event dispatch for
 * Navegador Capy: window resize, scrolling, toolbar buttons, overflow menu,
 * HTML forms, video controls, download links, and live CapyJS + Canvas events.
 */
#include "browser_app_internal.h"

#include "browser_app_runtime.h"
#include "drivers/input/keyboard_layout.h"

static int link_is_download(const struct capy_dl *dl, int32_t mx, int32_t my,
                            uint32_t page_y) {
  int64_t cx, cy;
  size_t i;
  if (!dl || my < (int32_t)page_y) return 0;
  cx = (int64_t)mx / (int64_t)APP_CELL_W;
  cy = ((int64_t)my - (int64_t)page_y + (int64_t)g_app.scroll_y) /
       (int64_t)APP_CELL_H;
  for (i = dl->node_count; i > 0u; --i) {
    const struct capy_dl_node *nd = &dl->nodes[i - 1u];
    if (nd->kind != CAPY_DL_LINK) continue;
    if (cx >= nd->x && cy >= nd->y && cx - nd->x < nd->width &&
        cy - nd->y < nd->height)
      return (nd->media_flags & CAPY_DL_NODE_FLAG_DOWNLOAD) != 0u;
  }
  return 0;
}

static enum capygfx_toolbar_action handle_key_down(
    const struct capy_gfx_event *event, uint32_t width, uint32_t height,
    char *nav_target, size_t nav_cap, int *redraw_io) {
  enum capygfx_toolbar_action action = CAPYGFX_TOOLBAR_ACTION_NONE;
  int is_post = 0;
  int frc, jrc;

  if (g_app.menu_open && event->code == 0x1bu) {
    g_app.menu_open = 0;
    *redraw_io = 1;
    return action;
  }
  if (g_app.toolbar.address_focused || event->code == KEY_F5 ||
      event->code == KEY_F6) {
    action = capygfx_toolbar_key(&g_app.toolbar, event->code);
    *redraw_io = 1;
    return action;
  }

  frc = browser_forms_key(&g_app.forms, &g_app.page.dom, g_app.display_list,
                          g_app.navigation.current_url, event->code, nav_target,
                          nav_cap, g_app.pending_post_body,
                          sizeof(g_app.pending_post_body), &is_post);
  if (frc == 2) {
    g_app.pending_post = is_post;
    (void)capygfx_toolbar_set_address(&g_app.toolbar, nav_target);
    return CAPYGFX_TOOLBAR_ACTION_GO;
  }
  if (frc == 1) {
    *redraw_io = 1;
    return action;
  }

  jrc = browser_rt_dispatch_key(&g_app.page, g_app.navigation.current_url,
                                width, "keydown", event->code, nav_target,
                                nav_cap);
  if (jrc == 2 && nav_target[0]) return CAPYGFX_TOOLBAR_ACTION_GO;
  if (jrc == 1) {
    g_app.display_list = &g_app.page.display_list;
    *redraw_io = 1;
    return action;
  }

  if (event->code == KEY_UP)
    *redraw_io |= browser_app_scroll_by(-(int32_t)APP_CELL_H);
  else if (event->code == KEY_DOWN)
    *redraw_io |= browser_app_scroll_by((int32_t)APP_CELL_H);
  else if (event->code == KEY_PGUP)
    *redraw_io |= browser_app_scroll_by(-(int32_t)(height / 2u));
  else if (event->code == KEY_PGDN)
    *redraw_io |= browser_app_scroll_by((int32_t)(height / 2u));
  return action;
}

static enum capygfx_toolbar_action handle_mouse_down(
    const struct capy_gfx_event *event, int window, uint32_t *pixels,
    uint32_t width, uint32_t height, char *nav_target, size_t nav_cap,
    int *redraw_io) {
  struct capygfx_toolbar_layout layout;
  enum capygfx_toolbar_action action = CAPYGFX_TOOLBAR_ACTION_NONE;
  capygfx_toolbar_compute_layout(width, height, &layout);

  if (g_app.menu_open && layout.desktop_mode) {
    g_app.menu_open = 0;
    if (browser_menu_click(width, height, layout.menu.x + layout.menu.width,
                           layout.menu.y + layout.menu.height + 4u, event->x,
                           event->y, nav_target, nav_cap))
      return CAPYGFX_TOOLBAR_ACTION_GO;
    *redraw_io = 1;
    return CAPYGFX_TOOLBAR_ACTION_NONE;
  }

  action = capygfx_toolbar_mouse_down(&g_app.toolbar, &layout, event->x,
                                      event->y);
  if (action == CAPYGFX_TOOLBAR_ACTION_BOOKMARK) {
    char title[BROWSER_HISTORY_TITLE_MAX];
    size_t tlen = capy_dom_get_title(&g_app.page.dom, title, sizeof(title));
    title[tlen < sizeof(title) ? tlen : sizeof(title) - 1u] = '\0';
    (void)browser_history_toggle_bookmark(&g_app.history, title,
                                          g_app.navigation.current_url);
    (void)browser_history_save_disk(&g_app.history);
    *redraw_io = 1;
    return CAPYGFX_TOOLBAR_ACTION_NONE;
  }
  if (action == CAPYGFX_TOOLBAR_ACTION_SECURITY) {
    browser_app_copy_str(nav_target, nav_cap, "capy://security");
    return CAPYGFX_TOOLBAR_ACTION_GO;
  }
  if (action == CAPYGFX_TOOLBAR_ACTION_DOWNLOADS) {
    browser_app_copy_str(nav_target, nav_cap, "capy://downloads");
    return CAPYGFX_TOOLBAR_ACTION_GO;
  }
  if (action == CAPYGFX_TOOLBAR_ACTION_MENU) {
    g_app.menu_open = !g_app.menu_open;
    g_app.menu_hover = -1;
    *redraw_io = 1;
    return CAPYGFX_TOOLBAR_ACTION_NONE;
  }

  if (action == CAPYGFX_TOOLBAR_ACTION_NONE && g_app.display_list) {
    int is_post = 0;
    int frc = browser_forms_mouse_down(
        &g_app.forms, &g_app.page.dom, g_app.display_list,
        g_app.navigation.current_url, event->x, event->y, layout.page_y,
        g_app.scroll_y, APP_CELL_W, APP_CELL_H, nav_target, nav_cap,
        g_app.pending_post_body, sizeof(g_app.pending_post_body), &is_post);
    if (frc == 2) {
      g_app.pending_post = is_post;
      (void)capygfx_toolbar_set_address(&g_app.toolbar, nav_target);
      return CAPYGFX_TOOLBAR_ACTION_GO;
    }
    if (frc == 1) {
      *redraw_io = 1;
      return CAPYGFX_TOOLBAR_ACTION_NONE;
    }
    if (browser_media_click_video(g_app.display_list, event->x, event->y,
                                  (int32_t)layout.page_y, g_app.scroll_y,
                                  APP_CELL_W, APP_CELL_H)) {
      *redraw_io = 1;
      return CAPYGFX_TOOLBAR_ACTION_NONE;
    }
    if (capygfx_toolbar_link_hit_test(
            g_app.display_list, event->x, event->y, layout.page_y, 0,
            g_app.scroll_y, APP_CELL_W, APP_CELL_H, nav_target, nav_cap)) {
      if (link_is_download(g_app.display_list, event->x, event->y,
                           layout.page_y)) {
        size_t dl_idx = 0u;
        capygfx_toolbar_set_detail(&g_app.toolbar, "Baixando arquivo...");
        (void)browser_app_present(window, pixels, width, height);
        if (browser_downloads_start(&g_app.downloads, nav_target,
                                    g_app.fetch.page_origin_host, NULL, NULL,
                                    &dl_idx) == 0) {
          capygfx_toolbar_set_detail(
              &g_app.toolbar, "Download salvo em /home/admin/Downloads/");
        } else {
          browser_app_diagnostic("Falha ou bloqueio ao baixar arquivo.");
        }
        *redraw_io = 1;
        return CAPYGFX_TOOLBAR_ACTION_NONE;
      }
      (void)capygfx_toolbar_set_address(&g_app.toolbar, nav_target);
      return CAPYGFX_TOOLBAR_ACTION_GO;
    }
    if (browser_rt_is_active()) {
      int jrc = browser_rt_dispatch_mouse(
          &g_app.page, g_app.navigation.current_url, width, "click", event->x,
          event->y, layout.page_y, g_app.scroll_y, APP_CELL_W, APP_CELL_H, 0,
          nav_target, nav_cap);
      if (jrc == 2 && nav_target[0]) return CAPYGFX_TOOLBAR_ACTION_GO;
      if (jrc == 1) {
        g_app.display_list = &g_app.page.display_list;
        *redraw_io = 1;
      }
    }
  }
  *redraw_io = 1;
  return action;
}

int browser_app_handle_event(const struct capy_gfx_event *event, int window,
                             uint32_t *pixels, uint32_t *width_io,
                             uint32_t *height_io, int *running_io,
                             int *redraw_io) {
  struct capygfx_toolbar_layout layout;
  enum capygfx_toolbar_action action = CAPYGFX_TOOLBAR_ACTION_NONE;
  char nav_target[BROWSER_NAVIGATION_URL_MAX];
  nav_target[0] = '\0';

  if (!event || !width_io || !height_io || !running_io || !redraw_io) return -1;

  if (event->kind == CAPY_GFX_EV_CLOSE) {
    *running_io = 0;
    return 0;
  }
  if (event->kind == CAPY_GFX_EV_SCROLL) {
    *redraw_io |= browser_app_scroll_by(-event->dy * (int32_t)(APP_CELL_H * 3u));
    return 0;
  }
  if (event->kind == CAPY_GFX_EV_RESIZE) {
    uint32_t rw = event->x > 0 ? (uint32_t)event->x : 0u;
    uint32_t rh = event->y > 0 ? (uint32_t)event->y : 0u;
    if (rw == 0u || rh == 0u || rw > APP_SURFACE_MAX_W ||
        rh > APP_SURFACE_MAX_H)
      return 0;
    *width_io = rw;
    *height_io = rh;
    capygfx_toolbar_compute_layout(rw, rh, &layout);
    if (g_app.navigation.state == BROWSER_NAVIGATION_READY &&
        browser_app_build_page(rw, layout.page_height) != 0) {
      g_app.navigation.state = BROWSER_NAVIGATION_RENDER_ERROR;
      g_app.display_list = NULL;
    }
    if (browser_app_present(window, pixels, rw, rh) != 0) return -1;
    *redraw_io = 0;
    return 0;
  }
  if (event->kind == CAPY_GFX_EV_MOUSE_MOVE) {
    capygfx_toolbar_compute_layout(*width_io, *height_io, &layout);
    if (g_app.menu_open && layout.desktop_mode) {
      int h = browser_menu_hover(*width_io, *height_io,
                                 layout.menu.x + layout.menu.width,
                                 layout.menu.y + layout.menu.height + 4u,
                                 event->x, event->y);
      if (h != g_app.menu_hover) {
        g_app.menu_hover = h;
        *redraw_io = 1;
      }
      return 0;
    }
    {
      enum capygfx_toolbar_action hov = capygfx_toolbar_hit_test(
          &g_app.toolbar, &layout, event->x, event->y);
      if (hov != g_app.toolbar.hovered_action) {
        g_app.toolbar.hovered_action = hov;
        *redraw_io = 1;
      }
      if (browser_rt_is_active()) {
        char redir[BROWSER_NAVIGATION_URL_MAX];
        if (browser_rt_dispatch_mouse(
                &g_app.page, g_app.navigation.current_url, *width_io,
                "mousemove", event->x, event->y, layout.page_y, g_app.scroll_y,
                APP_CELL_W, APP_CELL_H, 0, redir, sizeof(redir)) == 1)
          *redraw_io = 1;
      }
    }
    return 0;
  }
  if (event->kind == CAPY_GFX_EV_KEY_DOWN) {
    action = handle_key_down(event, *width_io, *height_io, nav_target,
                             sizeof(nav_target), redraw_io);
  } else if (event->kind == CAPY_GFX_EV_KEY_UP &&
             !g_app.toolbar.address_focused &&
             g_app.forms.focused_dom_node == CAPY_DOM_NONE &&
             browser_rt_is_active()) {
    char redir[BROWSER_NAVIGATION_URL_MAX];
    if (browser_rt_dispatch_key(&g_app.page, g_app.navigation.current_url,
                                *width_io, "keyup", event->code, redir,
                                sizeof(redir)) == 1) {
      g_app.display_list = &g_app.page.display_list;
      *redraw_io = 1;
    }
  } else if (event->kind == CAPY_GFX_EV_MOUSE_DOWN) {
    action = handle_mouse_down(event, window, pixels, *width_io, *height_io,
                               nav_target, sizeof(nav_target), redraw_io);
  }

  if (action == CAPYGFX_TOOLBAR_ACTION_GO ||
      action == CAPYGFX_TOOLBAR_ACTION_BACK ||
      action == CAPYGFX_TOOLBAR_ACTION_FORWARD ||
      action == CAPYGFX_TOOLBAR_ACTION_RELOAD) {
    const char *go_url = nav_target[0] ? nav_target : g_app.toolbar.address;
    if (browser_app_do_navigation(action, go_url, window, pixels, *width_io,
                                  *height_io) != 0)
      return -1;
    *redraw_io = 0;
  }
  return 0;
}

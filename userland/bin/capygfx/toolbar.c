/*
 * userland/bin/capygfx/toolbar.c — Navegador Capy toolbar state, multi-tab
 * controller (up to 8 tabs), layout geometry, hit-testing, and keyboard/mouse
 * handling. Rendering lives in toolbar_render.c (both <= 600 LOC).
 */
#include "toolbar_internal.h"
#include "drivers/input/keyboard_layout.h"

#define TB_MOD_CTRL 0x02u

static int tb_copy(char *dst, size_t cap, const char *src, size_t *out_len) {
  size_t len = 0u, i;
  if (!dst || cap == 0u || !src) return 0;
  while (src[len]) {
    if (len + 1u >= cap) return 0;
    len++;
  }
  for (i = len; i > 0u; --i) dst[i - 1u] = src[i - 1u];
  dst[len] = '\0';
  if (out_len) *out_len = len;
  return 1;
}

static void tb_copy_trunc(char *dst, size_t cap, const char *src) {
  size_t i = 0u;
  if (!dst || cap == 0u) return;
  if (!src) { dst[0] = '\0'; return; }
  while (src[i] && i + 1u < cap) { dst[i] = src[i]; i++; }
  dst[i] = '\0';
}

static void tb_zero_rect(struct capygfx_toolbar_rect *r) {
  r->x = r->y = r->width = r->height = 0u;
}

struct capygfx_toolbar_rect tb_make_rect(uint32_t x, uint32_t y, uint32_t w,
                                         uint32_t h, uint32_t max_w,
                                         uint32_t max_h) {
  struct capygfx_toolbar_rect r;
  if (x >= max_w || y >= max_h) { tb_zero_rect(&r); return r; }
  if (w > max_w - x) w = max_w - x;
  if (h > max_h - y) h = max_h - y;
  r.x = x; r.y = y; r.width = w; r.height = h;
  return r;
}

int tb_state_is_error(enum browser_navigation_state state) {
  return state >= BROWSER_NAVIGATION_INVALID_URL &&
         state <= BROWSER_NAVIGATION_NO_HISTORY;
}

int tb_is_https_url(const struct capygfx_toolbar *tb) {
  return tb && tb->address_len >= 8u &&
         (tb->address[0] == 'h' || tb->address[0] == 'H') &&
         (tb->address[4] == 's' || tb->address[4] == 'S') &&
         tb->address[5] == ':';
}

int capygfx_toolbar_status_visible(const struct capygfx_toolbar *toolbar) {
  if (!toolbar) return 0;
  if (toolbar->navigation_state == BROWSER_NAVIGATION_LOADING) return 1;
  if (tb_state_is_error(toolbar->navigation_state)) return 1;
  if (toolbar->http_status >= 400) return 1;
  if (toolbar->status_pinned) return 1;
  return 0;
}

void tb_popover_rect(const struct capygfx_toolbar_layout *layout,
                     uint32_t surface_w, uint32_t surface_h,
                     struct capygfx_toolbar_rect *out,
                     struct capygfx_toolbar_rect *out_link_btn) {
  uint32_t pw = 258u, ph = 132u, px, py;
  if (!layout || !out) return;
  px = layout->address.x > 0u ? layout->address.x : 10u;
  py = layout->address.y + layout->address.height + 4u;
  if (surface_w > 0u && px + pw + 8u > surface_w)
    px = surface_w > pw + 8u ? surface_w - pw - 8u : 4u;
  if (surface_h > 0u && py + ph > surface_h)
    ph = surface_h > py ? surface_h - py : 0u;
  out->x = px; out->y = py; out->width = pw; out->height = ph;
  if (out_link_btn) {
    if (ph >= 44u) {
      out_link_btn->x = px + 14u;
      out_link_btn->y = py + ph - 32u;
      out_link_btn->width = pw - 28u;
      out_link_btn->height = 22u;
    } else {
      tb_zero_rect(out_link_btn);
    }
  }
}

void capygfx_toolbar_compute_layout_ex(const struct capygfx_toolbar *toolbar,
                                       uint32_t width, uint32_t height,
                                       struct capygfx_toolbar_layout *out) {
  size_t i;
  if (!out) return;
  tb_zero_rect(&out->back); tb_zero_rect(&out->forward);
  tb_zero_rect(&out->reload); tb_zero_rect(&out->address);
  tb_zero_rect(&out->lock); tb_zero_rect(&out->go);
  tb_zero_rect(&out->bookmark); tb_zero_rect(&out->shield);
  tb_zero_rect(&out->downloads); tb_zero_rect(&out->menu);
  tb_zero_rect(&out->status); tb_zero_rect(&out->tab_add);
  for (i = 0u; i < CAPYGFX_MAX_TABS; ++i) {
    tb_zero_rect(&out->tab_rects[i]);
    tb_zero_rect(&out->tab_close_rects[i]);
  }
  out->tab_count_layout = 0u;
  out->status_visible = 0;

  out->desktop_mode = (width >= 480u && height >= 300u) ? 1 : 0;
  if (!out->desktop_mode) {
    const uint32_t margin = 2u, gap = 2u, button_w = 24u, controls_h = 20u;
    const uint32_t go_w = 30u;
    uint32_t toolbar_h =
        height < CAPYGFX_TOOLBAR_HEIGHT ? height : CAPYGFX_TOOLBAR_HEIGHT;
    uint32_t address_x = margin + (button_w + gap) * 3u;
    uint32_t go_x = width > margin + go_w ? width - margin - go_w : width;
    out->address_text_pad = 4u;
    out->toolbar_height = toolbar_h;
    out->page_y = toolbar_h;
    out->page_height = height - toolbar_h;
    if (width == 0u || toolbar_h == 0u) return;
    out->back = tb_make_rect(margin, margin, button_w, controls_h, width, toolbar_h);
    out->forward = tb_make_rect(margin + button_w + gap, margin, button_w, controls_h, width, toolbar_h);
    out->reload = tb_make_rect(margin + (button_w + gap) * 2u, margin, button_w, controls_h, width, toolbar_h);
    if (go_x > address_x + gap) {
      out->address = tb_make_rect(address_x, margin, go_x - address_x - gap, controls_h, width, toolbar_h);
      out->go = tb_make_rect(go_x, margin, go_w, controls_h, width, toolbar_h);
    }
    if (toolbar_h > 24u) {
      out->status = tb_make_rect(margin, 24u, width > 2u * margin ? width - 2u * margin : 0u, toolbar_h - 24u, width, toolbar_h);
      out->status_visible = 1;
    }
    return;
  }

  /* Desktop macOS/Windows mode: tabs (32) + nav/URL pill (44) + collapsible banner (0|28). */
  {
    const uint32_t pad_x = 10u, btn_sz = 28u, gap = 4u, addr_h = 30u;
    const uint32_t nav_y = CAPYGFX_TOOLBAR_TAB_HEIGHT;
    const uint32_t btn_y = nav_y + 8u;
    const uint32_t addr_y = nav_y + 7u;
    int show_st = capygfx_toolbar_status_visible(toolbar);
    uint32_t toolbar_h = CAPYGFX_TOOLBAR_DESKTOP_HEIGHT +
                         (show_st ? CAPYGFX_TOOLBAR_STATUS_HEIGHT : 0u);
    uint32_t left_end = pad_x + (btn_sz + gap) * 3u + 4u;
    uint32_t right_block = (btn_sz + gap) * 4u + pad_x;
    uint32_t right_x = width > right_block ? width - right_block : left_end;
    size_t n_tabs = (toolbar && toolbar->tab_count > 0u) ? toolbar->tab_count : 1u;
    uint32_t tab_avail, tab_w, tx;

    if (n_tabs > CAPYGFX_MAX_TABS) n_tabs = CAPYGFX_MAX_TABS;
    out->tab_count_layout = n_tabs;
    out->status_visible = show_st;
    out->address_text_pad = 28u;
    out->toolbar_height = toolbar_h;
    out->page_y = toolbar_h;
    out->page_height = height > toolbar_h ? height - toolbar_h : 0u;

    /* Row 0: rounded tab strip + '+' new-tab button. */
    tab_avail = width > 56u ? width - 56u : 40u;
    tab_w = (tab_avail - (uint32_t)((n_tabs - 1u) * 4u)) / (uint32_t)n_tabs;
    if (tab_w > 196u) tab_w = 196u;
    if (tab_w < 54u) tab_w = 54u;
    tx = 10u;
    for (i = 0u; i < n_tabs; ++i) {
      out->tab_rects[i] = tb_make_rect(tx, 5u, tab_w, 27u, width, CAPYGFX_TOOLBAR_TAB_HEIGHT);
      if (tab_w >= 64u && (n_tabs > 1u || (toolbar && toolbar->tab_count > 1u))) {
        out->tab_close_rects[i] = tb_make_rect(tx + tab_w - 20u, 10u, 16u, 16u, width, CAPYGFX_TOOLBAR_TAB_HEIGHT);
      }
      tx += tab_w + 4u;
    }
    if (n_tabs < CAPYGFX_MAX_TABS)
      out->tab_add = tb_make_rect(tx + 2u, 6u, 24u, 22u, width, CAPYGFX_TOOLBAR_TAB_HEIGHT);

    /* Row 1: nav controls + hairline URL pill + clickable padlock + right actions. */
    out->back = tb_make_rect(pad_x, btn_y, btn_sz, btn_sz, width, toolbar_h);
    out->forward = tb_make_rect(pad_x + btn_sz + gap, btn_y, btn_sz, btn_sz, width, toolbar_h);
    out->reload = tb_make_rect(pad_x + (btn_sz + gap) * 2u, btn_y, btn_sz, btn_sz, width, toolbar_h);
    if (right_x > left_end + 80u) {
      out->address = tb_make_rect(left_end, addr_y, right_x - left_end - 8u, addr_h, width, toolbar_h);
      out->lock = tb_make_rect(left_end + 2u, addr_y + 2u, 24u, addr_h - 4u, width, toolbar_h);
    }
    out->bookmark = tb_make_rect(right_x, btn_y, btn_sz, btn_sz, width, toolbar_h);
    out->shield = tb_make_rect(right_x + btn_sz + gap, btn_y, btn_sz, btn_sz, width, toolbar_h);
    out->downloads = tb_make_rect(right_x + (btn_sz + gap) * 2u, btn_y, btn_sz, btn_sz, width, toolbar_h);
    out->menu = tb_make_rect(right_x + (btn_sz + gap) * 3u, btn_y, btn_sz, btn_sz, width, toolbar_h);
    if (show_st) {
      out->status = tb_make_rect(10u, CAPYGFX_TOOLBAR_DESKTOP_HEIGHT + 2u,
                                 width > 20u ? width - 20u : 0u, 22u, width, toolbar_h);
    }
  }
}

void capygfx_toolbar_compute_layout(uint32_t width, uint32_t height,
                                    struct capygfx_toolbar_layout *out) {
  capygfx_toolbar_compute_layout_ex(NULL, width, height, out);
}

void capygfx_toolbar_init(struct capygfx_toolbar *toolbar) {
  size_t i;
  if (!toolbar) return;
  toolbar->address[0] = '\0';
  toolbar->address_len = 0u;
  toolbar->cursor = 0u;
  toolbar->address_focused = 0;
  toolbar->select_all = 0;
  toolbar->can_back = 0;
  toolbar->can_forward = 0;
  toolbar->is_bookmarked = 0;
  toolbar->private_mode = 0;
  toolbar->security_popover_open = 0;
  toolbar->status_pinned = 0;
  toolbar->trackers_blocked = 0u;
  toolbar->csp_blocked = 0u;
  toolbar->downloads_count = 0u;
  toolbar->hovered_action = CAPYGFX_TOOLBAR_ACTION_NONE;
  toolbar->hovered_tab = -1;
  toolbar->hovered_tab_close = -1;
  toolbar->navigation_state = BROWSER_NAVIGATION_IDLE;
  toolbar->http_status = 0;
  toolbar->detail[0] = '\0';
  for (i = 0u; i < CAPYGFX_MAX_TABS; ++i) {
    toolbar->tabs[i].url[0] = '\0';
    toolbar->tabs[i].title[0] = '\0';
    toolbar->tabs[i].scroll_y = 0;
    toolbar->tabs[i].is_secure = 0;
    toolbar->tabs[i].is_loading = 0;
    toolbar->tabs[i].has_error = 0;
  }
  toolbar->tab_count = 1u;
  toolbar->active_tab = 0u;
  toolbar->action_tab_index = 0u;
  tb_copy_trunc(toolbar->tabs[0].url, sizeof(toolbar->tabs[0].url), "http://start.capyos/");
  tb_copy_trunc(toolbar->tabs[0].title, sizeof(toolbar->tabs[0].title), "Nova guia");
}

void capygfx_toolbar_set_detail(struct capygfx_toolbar *toolbar,
                                const char *detail) {
  if (!toolbar) return;
  tb_copy_trunc(toolbar->detail, sizeof(toolbar->detail), detail);
}

int capygfx_toolbar_set_address(struct capygfx_toolbar *toolbar,
                                const char *address) {
  char copy[BROWSER_NAVIGATION_URL_MAX];
  size_t len = 0u;
  if (!toolbar || !address || !tb_copy(copy, sizeof(copy), address, &len))
    return 0;
  (void)tb_copy(toolbar->address, sizeof(toolbar->address), copy, NULL);
  toolbar->address_len = len;
  toolbar->cursor = len;
  toolbar->select_all = 0;
  return 1;
}

int capygfx_toolbar_tab_new(struct capygfx_toolbar *toolbar, const char *url,
                            const char *title) {
  size_t idx;
  if (!toolbar || toolbar->tab_count >= CAPYGFX_MAX_TABS) return -1;
  idx = toolbar->tab_count++;
  toolbar->tabs[idx].scroll_y = 0;
  toolbar->tabs[idx].is_secure = 0;
  toolbar->tabs[idx].is_loading = 0;
  toolbar->tabs[idx].has_error = 0;
  tb_copy_trunc(toolbar->tabs[idx].url, sizeof(toolbar->tabs[idx].url),
                url && url[0] ? url : "http://start.capyos/");
  tb_copy_trunc(toolbar->tabs[idx].title, sizeof(toolbar->tabs[idx].title),
                title && title[0] ? title : "Nova guia");
  toolbar->active_tab = idx;
  toolbar->address_focused = 0;
  toolbar->select_all = 0;
  toolbar->security_popover_open = 0;
  (void)capygfx_toolbar_set_address(toolbar, toolbar->tabs[idx].url);
  return (int)idx;
}

int capygfx_toolbar_tab_close(struct capygfx_toolbar *toolbar, size_t idx) {
  size_t i;
  if (!toolbar || toolbar->tab_count == 0u || idx >= toolbar->tab_count) return -1;
  if (toolbar->tab_count == 1u) {
    toolbar->tabs[0].scroll_y = 0;
    toolbar->tabs[0].has_error = 0;
    toolbar->tabs[0].is_secure = 0;
    tb_copy_trunc(toolbar->tabs[0].url, sizeof(toolbar->tabs[0].url), "http://start.capyos/");
    tb_copy_trunc(toolbar->tabs[0].title, sizeof(toolbar->tabs[0].title), "Nova guia");
    toolbar->active_tab = 0u;
    (void)capygfx_toolbar_set_address(toolbar, toolbar->tabs[0].url);
    return 0;
  }
  for (i = idx + 1u; i < toolbar->tab_count; ++i)
    toolbar->tabs[i - 1u] = toolbar->tabs[i];
  toolbar->tab_count--;
  if (toolbar->active_tab >= toolbar->tab_count)
    toolbar->active_tab = toolbar->tab_count - 1u;
  else if (idx < toolbar->active_tab)
    toolbar->active_tab--;
  toolbar->address_focused = 0;
  toolbar->select_all = 0;
  toolbar->security_popover_open = 0;
  (void)capygfx_toolbar_set_address(toolbar, toolbar->tabs[toolbar->active_tab].url);
  return (int)toolbar->active_tab;
}

int capygfx_toolbar_tab_select(struct capygfx_toolbar *toolbar, size_t idx) {
  if (!toolbar || idx >= toolbar->tab_count) return -1;
  toolbar->active_tab = idx;
  toolbar->address_focused = 0;
  toolbar->select_all = 0;
  toolbar->security_popover_open = 0;
  (void)capygfx_toolbar_set_address(toolbar, toolbar->tabs[idx].url);
  return (int)idx;
}

int capygfx_toolbar_tab_cycle(struct capygfx_toolbar *toolbar) {
  if (!toolbar || toolbar->tab_count <= 1u) return toolbar ? (int)toolbar->active_tab : -1;
  return capygfx_toolbar_tab_select(toolbar, (toolbar->active_tab + 1u) % toolbar->tab_count);
}

void capygfx_toolbar_tab_update(struct capygfx_toolbar *toolbar, size_t idx,
                                const char *url, const char *title,
                                int32_t scroll_y, int is_secure, int has_error) {
  if (!toolbar || idx >= toolbar->tab_count) return;
  if (url && url[0])
    tb_copy_trunc(toolbar->tabs[idx].url, sizeof(toolbar->tabs[idx].url), url);
  if (title && title[0])
    tb_copy_trunc(toolbar->tabs[idx].title, sizeof(toolbar->tabs[idx].title), title);
  toolbar->tabs[idx].scroll_y = scroll_y;
  toolbar->tabs[idx].is_secure = is_secure;
  toolbar->tabs[idx].has_error = has_error;
}

void capygfx_toolbar_sync_navigation(struct capygfx_toolbar *toolbar,
                                     const struct browser_navigation *navigation) {
  if (!toolbar || !navigation) return;
  toolbar->can_back = browser_navigation_can_back(navigation);
  toolbar->can_forward = browser_navigation_can_forward(navigation);
  toolbar->navigation_state = navigation->state;
  toolbar->http_status = navigation->last_http_status;
  if (navigation->state == BROWSER_NAVIGATION_READY &&
      !toolbar->address_focused && navigation->current_url[0] != '\0')
    (void)capygfx_toolbar_set_address(toolbar, navigation->current_url);
  if (toolbar->active_tab < toolbar->tab_count) {
    toolbar->tabs[toolbar->active_tab].is_loading =
        (navigation->state == BROWSER_NAVIGATION_LOADING);
    toolbar->tabs[toolbar->active_tab].has_error = tb_state_is_error(navigation->state);
  }
}

static int tb_contains(const struct capygfx_toolbar_rect *r, int32_t x, int32_t y) {
  uint32_t ux, uy;
  if (!r || r->width == 0u || r->height == 0u || x < 0 || y < 0) return 0;
  ux = (uint32_t)x; uy = (uint32_t)y;
  return ux >= r->x && uy >= r->y && ux - r->x < r->width && uy - r->y < r->height;
}

size_t tb_visible_start(const struct capygfx_toolbar *toolbar,
                        const struct capygfx_toolbar_layout *layout) {
  size_t pad = layout ? layout->address_text_pad : 4u, columns;
  if (!toolbar || !layout || layout->address.width <= pad + 4u) return 0u;
  columns = (layout->address.width - pad - 4u) / CAPYGFX_TOOLBAR_GLYPH_W;
  if (columns == 0u || !toolbar->address_focused || toolbar->cursor < columns) return 0u;
  return toolbar->cursor - columns + 1u;
}

enum capygfx_toolbar_action capygfx_toolbar_hit_test(
    const struct capygfx_toolbar *toolbar,
    const struct capygfx_toolbar_layout *layout, int32_t x, int32_t y) {
  size_t i;
  if (!toolbar || !layout) return CAPYGFX_TOOLBAR_ACTION_NONE;
  if (layout->desktop_mode) {
    if (tb_contains(&layout->tab_add, x, y)) return CAPYGFX_TOOLBAR_ACTION_TAB_NEW;
    for (i = 0u; i < layout->tab_count_layout && i < CAPYGFX_MAX_TABS; ++i) {
      if (tb_contains(&layout->tab_close_rects[i], x, y)) return CAPYGFX_TOOLBAR_ACTION_TAB_CLOSE;
      if (tb_contains(&layout->tab_rects[i], x, y)) return CAPYGFX_TOOLBAR_ACTION_TAB_SELECT;
    }
    if (tb_contains(&layout->lock, x, y)) return CAPYGFX_TOOLBAR_ACTION_SECURITY_POPOVER;
  }
  if (tb_contains(&layout->back, x, y))
    return toolbar->can_back ? CAPYGFX_TOOLBAR_ACTION_BACK : CAPYGFX_TOOLBAR_ACTION_NONE;
  if (tb_contains(&layout->forward, x, y))
    return toolbar->can_forward ? CAPYGFX_TOOLBAR_ACTION_FORWARD : CAPYGFX_TOOLBAR_ACTION_NONE;
  if (tb_contains(&layout->reload, x, y)) return CAPYGFX_TOOLBAR_ACTION_RELOAD;
  if (tb_contains(&layout->address, x, y)) return CAPYGFX_TOOLBAR_ACTION_FOCUS_ADDRESS;
  if (tb_contains(&layout->go, x, y)) return CAPYGFX_TOOLBAR_ACTION_GO;
  if (tb_contains(&layout->bookmark, x, y)) return CAPYGFX_TOOLBAR_ACTION_BOOKMARK;
  if (tb_contains(&layout->shield, x, y)) return CAPYGFX_TOOLBAR_ACTION_SECURITY;
  if (tb_contains(&layout->downloads, x, y)) return CAPYGFX_TOOLBAR_ACTION_DOWNLOADS;
  if (tb_contains(&layout->menu, x, y)) return CAPYGFX_TOOLBAR_ACTION_MENU;
  return CAPYGFX_TOOLBAR_ACTION_NONE;
}

int capygfx_toolbar_popover_hit(const struct capygfx_toolbar_layout *layout,
                                int32_t x, int32_t y, int *out_open_security) {
  struct capygfx_toolbar_rect pop = {0u, 0u, 0u, 0u}, btn = {0u, 0u, 0u, 0u};
  if (out_open_security) *out_open_security = 0;
  tb_popover_rect(layout, 0u, 0u, &pop, &btn);
  if (!tb_contains(&pop, x, y)) return 0;
  if (out_open_security && tb_contains(&btn, x, y)) *out_open_security = 1;
  return 1;
}

enum capygfx_toolbar_action capygfx_toolbar_mouse_down(
    struct capygfx_toolbar *toolbar,
    const struct capygfx_toolbar_layout *layout, int32_t x, int32_t y) {
  enum capygfx_toolbar_action action;
  size_t i;
  if (!toolbar || !layout) return CAPYGFX_TOOLBAR_ACTION_NONE;
  action = capygfx_toolbar_hit_test(toolbar, layout, x, y);
  if (action == CAPYGFX_TOOLBAR_ACTION_TAB_CLOSE ||
      action == CAPYGFX_TOOLBAR_ACTION_TAB_SELECT) {
    for (i = 0u; i < layout->tab_count_layout && i < CAPYGFX_MAX_TABS; ++i) {
      if (tb_contains(&layout->tab_close_rects[i], x, y) ||
          tb_contains(&layout->tab_rects[i], x, y)) {
        toolbar->action_tab_index = i;
        break;
      }
    }
    toolbar->address_focused = 0;
    toolbar->select_all = 0;
    toolbar->security_popover_open = 0;
    return action;
  }
  if (action == CAPYGFX_TOOLBAR_ACTION_SECURITY_POPOVER) {
    toolbar->address_focused = 0;
    toolbar->select_all = 0;
    toolbar->security_popover_open = !toolbar->security_popover_open;
    return action;
  }
  toolbar->security_popover_open = 0;
  if (action == CAPYGFX_TOOLBAR_ACTION_FOCUS_ADDRESS) {
    size_t start = tb_visible_start(toolbar, layout), column = 0u;
    int32_t text_x = (int32_t)layout->address.x + (int32_t)layout->address_text_pad;
    toolbar->address_focused = 1;
    toolbar->select_all = 0;
    if (x > text_x) column = (size_t)(x - text_x) / CAPYGFX_TOOLBAR_GLYPH_W;
    toolbar->cursor = start + column;
    if (toolbar->cursor > toolbar->address_len) toolbar->cursor = toolbar->address_len;
  } else {
    toolbar->address_focused = 0;
    toolbar->select_all = 0;
  }
  return action;
}

static void tb_delete_selection(struct capygfx_toolbar *toolbar) {
  if (!toolbar->select_all) return;
  toolbar->address[0] = '\0';
  toolbar->address_len = 0u;
  toolbar->cursor = 0u;
  toolbar->select_all = 0;
}

enum capygfx_toolbar_action capygfx_toolbar_key_ex(
    struct capygfx_toolbar *toolbar, uint32_t keycode, uint32_t mods) {
  size_t i;
  int ctrl = (mods & TB_MOD_CTRL) != 0u;
  if (!toolbar) return CAPYGFX_TOOLBAR_ACTION_NONE;
  if (keycode == KEY_F5) return CAPYGFX_TOOLBAR_ACTION_RELOAD;
  if (keycode == KEY_F6 || (ctrl && (keycode == 'l' || keycode == 'L')) || keycode == 0x0Cu) {
    toolbar->address_focused = 1;
    toolbar->select_all = 1;
    toolbar->security_popover_open = 0;
    toolbar->cursor = toolbar->address_len;
    return CAPYGFX_TOOLBAR_ACTION_FOCUS_ADDRESS;
  }
  if ((ctrl && (keycode == 't' || keycode == 'T')) || keycode == 0x14u)
    return CAPYGFX_TOOLBAR_ACTION_TAB_NEW;
  if ((ctrl && (keycode == 'w' || keycode == 'W')) || keycode == 0x17u) {
    toolbar->action_tab_index = toolbar->active_tab;
    return CAPYGFX_TOOLBAR_ACTION_TAB_CLOSE;
  }
  if (ctrl && keycode == '\t') return CAPYGFX_TOOLBAR_ACTION_TAB_CYCLE;
  if (!toolbar->address_focused) return CAPYGFX_TOOLBAR_ACTION_NONE;
  if (keycode == '\r' || keycode == '\n') {
    if (!toolbar->address_len) return CAPYGFX_TOOLBAR_ACTION_NONE;
    toolbar->address_focused = 0;
    toolbar->select_all = 0;
    return CAPYGFX_TOOLBAR_ACTION_GO;
  }
  if (keycode == 0x1bu) {
    toolbar->address_focused = 0; toolbar->select_all = 0;
    toolbar->security_popover_open = 0;
    return CAPYGFX_TOOLBAR_ACTION_NONE;
  }
  if (keycode == KEY_LEFT) {
    toolbar->select_all = 0;
    if (toolbar->cursor > 0u) toolbar->cursor--;
  } else if (keycode == KEY_RIGHT) {
    toolbar->select_all = 0;
    if (toolbar->cursor < toolbar->address_len) toolbar->cursor++;
  } else if (keycode == KEY_HOME) {
    toolbar->select_all = 0; toolbar->cursor = 0u;
  } else if (keycode == KEY_END) {
    toolbar->select_all = 0; toolbar->cursor = toolbar->address_len;
  } else if (keycode == '\b' || keycode == 0x7fu) {
    if (toolbar->select_all) tb_delete_selection(toolbar);
    else if (toolbar->cursor > 0u) {
      for (i = toolbar->cursor; i <= toolbar->address_len; ++i)
        toolbar->address[i - 1u] = toolbar->address[i];
      toolbar->cursor--; toolbar->address_len--;
    }
  } else if (keycode == KEY_DELETE) {
    if (toolbar->select_all) tb_delete_selection(toolbar);
    else if (toolbar->cursor < toolbar->address_len) {
      for (i = toolbar->cursor + 1u; i <= toolbar->address_len; ++i)
        toolbar->address[i - 1u] = toolbar->address[i];
      toolbar->address_len--;
    }
  } else if (keycode >= 0x20u && keycode <= 0x7eu) {
    tb_delete_selection(toolbar);
    if (toolbar->address_len + 1u >= sizeof(toolbar->address))
      return CAPYGFX_TOOLBAR_ACTION_NONE;
    for (i = toolbar->address_len + 1u; i > toolbar->cursor; --i)
      toolbar->address[i] = toolbar->address[i - 1u];
    toolbar->address[toolbar->cursor++] = (char)keycode;
    toolbar->address_len++;
  }
  return CAPYGFX_TOOLBAR_ACTION_NONE;
}

enum capygfx_toolbar_action capygfx_toolbar_key(
    struct capygfx_toolbar *toolbar, uint32_t keycode) {
  return capygfx_toolbar_key_ex(toolbar, keycode, 0u);
}

int capygfx_toolbar_link_hit_test(const struct capy_dl *display_list,
                                  int32_t window_x, int32_t window_y,
                                  uint32_t page_y, int32_t scroll_x,
                                  int32_t scroll_y, uint32_t cell_width,
                                  uint32_t cell_height, char *out_url,
                                  size_t out_url_cap) {
  int64_t page_x, page_pixel_y, cell_x, cell_y;
  size_t i;
  if (!out_url || out_url_cap == 0u) return 0;
  out_url[0] = '\0';
  if (!display_list || display_list->version != CAPY_DL_VERSION ||
      window_x < 0 || window_y < 0 || (uint32_t)window_y < page_y ||
      cell_width == 0u || cell_height == 0u)
    return 0;
  page_x = (int64_t)window_x + (int64_t)scroll_x;
  page_pixel_y = (int64_t)window_y - (int64_t)page_y + (int64_t)scroll_y;
  if (page_x < 0 || page_pixel_y < 0) return 0;
  cell_x = page_x / (int64_t)cell_width;
  cell_y = page_pixel_y / (int64_t)cell_height;
  for (i = display_list->node_count; i > 0u; --i) {
    const struct capy_dl_node *node = &display_list->nodes[i - 1u];
    if (node->kind != CAPY_DL_LINK || node->x < 0 || node->y < 0 ||
        node->width <= 0 || node->height <= 0) continue;
    if (cell_x < node->x || cell_y < node->y ||
        cell_x - node->x >= node->width || cell_y - node->y >= node->height) continue;
    if (node->url_len == 0u || node->url_off > display_list->string_len ||
        node->url_len > display_list->string_len - node->url_off ||
        node->url_len + 1u > out_url_cap)
      return 0;
    for (size_t j = 0u; j < node->url_len; ++j)
      out_url[j] = display_list->strings[node->url_off + j];
    out_url[node->url_len] = '\0';
    return 1;
  }
  return 0;
}

/*
 * userland/bin/capygfx/browser_app_input.c — Interactive event dispatch for
 * Navegador Capy: unified `capy_dl_px_hit_test()` across all control classes
 * (buttons, inputs, textareas, selects, checkboxes, radios, file inputs,
 * labels, links, videos, contentEditable, iframes), inline caret editing,
 * Shift+Arrow selection, gesture-gated Ctrl+C/V/X clipboard, PT-BR/EN/ES IME
 * dead-keys, and `<input type="file">` picker events.
 */
#include "browser_app_internal.h"

#include "browser_app_runtime.h"
#include "browser_font.h"
#include "browser_render_px.h"
#include "drivers/input/keyboard_layout.h"

static uint32_t app_measure_text_px(const char *text, size_t len,
                                    uint32_t font_size, int bold, void *ctx) {
  (void)ctx;
  return browser_font_measure(text, len, font_size, bold);
}

static char in_lower(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static int in_eq_ci(const char *a, const char *b) {
  size_t i = 0u;
  if (!a || !b) return 0;
  while (a[i] && b[i]) {
    if (in_lower(a[i]) != in_lower(b[i])) return 0;
    i++;
  }
  return a[i] == b[i];
}

static int in_eq_ci_range(const char *s, size_t len, const char *lit) {
  size_t i = 0u;
  if (!s || !lit) return 0;
  while (i < len && lit[i]) {
    if (in_lower(s[i]) != in_lower(lit[i])) return 0;
    i++;
  }
  return i == len && lit[i] == '\0';
}

static void in_copy_n(char *dst, size_t cap, const char *src, size_t len) {
  size_t i = 0u;
  if (!dst || cap == 0u) return;
  while (src && i < len && i + 1u < cap) { dst[i] = src[i]; i++; }
  dst[i] = '\0';
}

static void in_current_origin(char *out, size_t cap) {
  if (!out || cap == 0u) return;
  out[0] = '\0';
  if (g_app.navigation.current_url[0]) {
    (void)browser_fetch_origin(g_app.navigation.current_url, out, cap);
  }
}

static void in_rebuild_px(uint32_t width, uint32_t height) {
  struct capygfx_toolbar_layout tl;
  capygfx_toolbar_compute_layout_ex(&g_app.toolbar, width, height, &tl);
  g_app.display_list = &g_app.page->display_list;
  browser_app_rebuild_dl_px(width, tl.page_height);
  if (browser_rt_take_media_dirty()) browser_media_rescan_px();
}

#define APP_CSS_IMPORT_DEPTH_MAX 2u
#define APP_CSS_IMPORT_BUF_MAX   32768u
static char g_import_css_buf[APP_CSS_IMPORT_DEPTH_MAX][APP_CSS_IMPORT_BUF_MAX];
static uint32_t g_import_depth;

static int app_css_import_cb(void *ctx, const char *url, size_t url_len,
                             const char **out_css, size_t *out_len) {
  char raw[BROWSER_NAVIGATION_URL_MAX];
  char resolved[BROWSER_NAVIGATION_URL_MAX];
  const char *target;
  int rc;
  size_t i, n;
  (void)ctx;
  if (!url || url_len == 0u || !out_css || !out_len ||
      g_import_depth >= APP_CSS_IMPORT_DEPTH_MAX ||
      g_app.compatibility_mode)
    return -1;
  *out_css = NULL;
  *out_len = 0u;
  in_copy_n(raw, sizeof(raw), url, url_len);
  target = raw;
  if (g_app.navigation.current_url[0] &&
      browser_navigation_resolve_redirect(g_app.navigation.current_url, raw,
                                          resolved, sizeof(resolved)) >= 0 &&
      resolved[0])
    target = resolved;
  if (!browser_fetch_subresource_allowed_ex(&g_app.fetch, g_app.page_secure,
                                            HTTP_CSP_STYLE_SRC, target))
    return -1;
  rc = browser_fetch_get(&g_app.fetch, target, &g_app.http_response,
                         browser_app_now());
  if (rc < 0 || g_app.http_response.status_code < 200 ||
      g_app.http_response.status_code >= 300 || !g_app.http_response.body ||
      g_app.http_response.body_len == 0u)
    return -1;
  n = g_app.http_response.body_len;
  if (n > APP_CSS_IMPORT_BUF_MAX) n = APP_CSS_IMPORT_BUF_MAX;
  for (i = 0u; i < n; ++i)
    g_import_css_buf[g_import_depth][i] = (char)g_app.http_response.body[i];
  *out_css = g_import_css_buf[g_import_depth];
  *out_len = n;
  g_import_depth++;
  return 0;
}

void browser_app_parse_css(uint32_t page_width, uint32_t page_height) {
  capy_style_sheet_init(g_app.style_sheet, page_width, page_height, 0);
  if (g_app.css_len > 0u) {
    g_import_depth = 0u;
    (void)capy_style_parse_ex(g_app.style_sheet, g_app.css, g_app.css_len,
                              g_app.navigation.current_url,
                              app_css_import_cb, NULL);
    g_import_depth = 0u;
  }
}

int browser_app_sample_animations(uint32_t page_width, uint32_t page_height,
                                  uint64_t now_ms) {
  if (!g_app.have_dl_px || !g_app.page || !g_app.style_sheet ||
      !g_app.style_tree || g_app.style_sheet->keyframe_count == 0u)
    return 0;
  if (!capy_style_sample_tree(g_app.style_sheet, g_app.style_tree, now_ms, 0))
    return 0;
  if (capy_layout_px_ex(&g_app.page->dom, g_app.style_tree,
                        g_app.navigation.current_url, (int32_t)page_width,
                        (int32_t)page_height, app_measure_text_px, NULL,
                        browser_media_get_image_size, NULL,
                        g_app.dl_px) == 0) {
    browser_rt_set_dl_px(g_app.dl_px);
    return 1;
  }
  return 0;
}

void browser_app_rebuild_dl_px(uint32_t page_width, uint32_t page_height) {
  if (page_width == 0u || page_height == 0u ||
      browser_app_ensure_arenas() != 0) {
    g_app.have_dl_px = 0;
    return;
  }
  browser_app_parse_css(page_width, page_height);
  if (capy_style_compute(&g_app.page->dom, g_app.style_sheet,
                         g_app.style_tree) == 0 &&
      capy_layout_px_ex(&g_app.page->dom, g_app.style_tree,
                        g_app.navigation.current_url, (int32_t)page_width,
                        (int32_t)page_height, app_measure_text_px, NULL,
                        browser_media_get_image_size, NULL,
                        g_app.dl_px) == 0) {
    g_app.have_dl_px = 1;
    browser_rt_set_dl_px(g_app.dl_px);
    browser_rt_set_style_ctx(g_app.style_sheet, g_app.style_tree);
  } else {
    g_app.have_dl_px = 0;
    browser_rt_set_dl_px(NULL);
    browser_rt_set_style_ctx(NULL, NULL);
  }
}

static size_t in_find_ancestor_tag(const struct capy_dom_doc *dom, size_t node,
                                   const char *tag) {
  size_t cur = node, depth = 0u;
  if (!dom || !tag) return CAPY_DOM_NONE;
  while (cur != CAPY_DOM_NONE && cur < dom->node_count && depth++ < 64u) {
    if (dom->nodes[cur].type == CAPY_DOM_ELEMENT &&
        in_eq_ci(dom->nodes[cur].name, tag))
      return cur;
    cur = dom->nodes[cur].parent;
  }
  return CAPY_DOM_NONE;
}

static size_t in_find_contenteditable_host(const struct capy_dom_doc *dom,
                                           size_t node) {
  size_t cur = node, depth = 0u, host = CAPY_DOM_NONE;
  if (!dom) return CAPY_DOM_NONE;
  while (cur != CAPY_DOM_NONE && cur < dom->node_count && depth++ < 64u) {
    const struct capy_dom_node *nd = &dom->nodes[cur];
    size_t off = 0u, len = 0u;
    if (nd->type == CAPY_DOM_ELEMENT &&
        capy_dom_find_attr(dom, nd, "contenteditable", &off, &len)) {
      if (in_eq_ci_range(dom->strings + off, len, "false")) return host;
      if (!in_eq_ci_range(dom->strings + off, len, "inherit")) host = cur;
    }
    cur = nd->parent;
  }
  return host;
}

static const struct capy_dl_px_node *in_find_px_for_dom(
    const struct capy_dl_px *dl, size_t dom_node, enum capy_dl_px_kind kind) {
  size_t i;
  if (!dl || dom_node == CAPY_DOM_NONE) return NULL;
  for (i = dl->node_count; i > 0u; --i) {
    const struct capy_dl_px_node *nd = &dl->nodes[i - 1u];
    if (nd->dom_node == dom_node && nd->kind == kind) return nd;
  }
  return NULL;
}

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

static int in_handle_clipboard_shortcut(const struct capy_gfx_event *event,
                                        uint32_t width, uint32_t height,
                                        char *nav_target, size_t nav_cap,
                                        int *redraw_io) {
  uint64_t now = browser_app_now_ms();
  int ctrl = (event->mods & CAPY_KEY_MOD_CTRL) != 0u;
  uint32_t c = event->code;
  int is_copy = (ctrl && (c == 'c' || c == 'C')) || c == 0x03u;
  int is_cut = (ctrl && (c == 'x' || c == 'X')) || c == 0x18u;
  int is_paste = (ctrl && (c == 'v' || c == 'V')) || c == 0x16u;
  if (!is_copy && !is_cut && !is_paste) return 0;

  if (g_app.forms.focused_dom_node != CAPY_DOM_NONE) {
    char buf[CAPY_CLIP_MAX_BYTES];
    size_t n = 0u;
    if (is_copy || is_cut) {
      n = browser_forms_get_selected(&g_app.forms, buf, sizeof(buf));
      if (n == 0u && g_app.forms.len > 0u) {
        in_copy_n(buf, sizeof(buf), g_app.forms.text, g_app.forms.len);
        n = browser_app_len(buf);
      }
      if (n > 0u && browser_clip_write(&g_app.clipboard, now, buf, n) == 0) {
        if (is_cut) {
          (void)browser_forms_replace_selection(&g_app.forms, &g_app.page->dom,
                                                "", 0u);
        }
      }
      *redraw_io = 1;
      return 1;
    }
    if (is_paste && browser_clip_read(&g_app.clipboard, now, buf, sizeof(buf),
                                      &n) == 0 && n > 0u) {
      (void)browser_forms_replace_selection(&g_app.forms, &g_app.page->dom,
                                            buf, n);
      *redraw_io = 1;
    } else {
      browser_app_diagnostic("Clipboard negado sem permissao/gesto.");
      *redraw_io = 1;
    }
    return 1;
  }

  if (browser_rt_is_active()) {
    char buf[CAPY_CLIP_MAX_BYTES];
    size_t n = 0u;
    if (is_copy) {
      n = browser_rt_edit_get_text(buf, sizeof(buf));
      if (n > 0u) (void)browser_clip_write(&g_app.clipboard, now, buf, n);
      return 1;
    }
    if (is_paste && browser_clip_read(&g_app.clipboard, now, buf, sizeof(buf),
                                      &n) == 0 && n > 0u) {
      int jrc = browser_rt_edit_insert_utf8(g_app.page,
                                            g_app.navigation.current_url, width,
                                            buf, n, nav_target, nav_cap);
      if (jrc == 1) in_rebuild_px(width, height);
      *redraw_io = 1;
      return 1;
    }
  }
  return 0;
}

static enum capygfx_toolbar_action handle_key_down(
    const struct capy_gfx_event *event, uint32_t width, uint32_t height,
    char *nav_target, size_t nav_cap, int *redraw_io) {
  enum capygfx_toolbar_action action = CAPYGFX_TOOLBAR_ACTION_NONE;
  char origin[128];
  int is_post = 0, frc, jrc;

  if (event->code == 0x1bu) browser_ime_cancel(&g_app.ime);
  if (g_app.menu_open && event->code == 0x1bu) {
    g_app.menu_open = 0;
    *redraw_io = 1;
    return action;
  }
  if (g_app.toolbar.address_focused || event->code == KEY_F5 ||
      event->code == KEY_F6 ||
      ((event->mods & CAPY_KEY_MOD_CTRL) &&
       (event->code == 't' || event->code == 'T' || event->code == 'w' ||
        event->code == 'W' || event->code == 'l' || event->code == 'L' ||
        event->code == '\t')) ||
      event->code == 0x14u || event->code == 0x17u || event->code == 0x0Cu) {
    action = capygfx_toolbar_key_ex(&g_app.toolbar, event->code, event->mods);
    if (action == CAPYGFX_TOOLBAR_ACTION_TAB_NEW) {
      if (capygfx_toolbar_tab_new(&g_app.toolbar, "http://start.capyos/", "Nova guia") >= 0) {
        browser_app_copy_str(nav_target, nav_cap, "http://start.capyos/");
        return CAPYGFX_TOOLBAR_ACTION_GO;
      }
    } else if (action == CAPYGFX_TOOLBAR_ACTION_TAB_CLOSE) {
      int next = capygfx_toolbar_tab_close(&g_app.toolbar, g_app.toolbar.action_tab_index);
      if (next >= 0) {
        browser_app_copy_str(nav_target, nav_cap, g_app.toolbar.tabs[next].url);
        return CAPYGFX_TOOLBAR_ACTION_GO;
      }
    } else if (action == CAPYGFX_TOOLBAR_ACTION_TAB_CYCLE) {
      int next = capygfx_toolbar_tab_cycle(&g_app.toolbar);
      if (next >= 0) {
        browser_app_copy_str(nav_target, nav_cap, g_app.toolbar.tabs[next].url);
        return CAPYGFX_TOOLBAR_ACTION_GO;
      }
    }
    *redraw_io = 1;
    return action;
  }
  if (in_handle_clipboard_shortcut(event, width, height, nav_target, nav_cap,
                                   redraw_io)) {
    return nav_target[0] ? CAPYGFX_TOOLBAR_ACTION_GO : action;
  }

  in_current_origin(origin, sizeof(origin));
  frc = browser_forms_key_ex(&g_app.forms, &g_app.page->dom, g_app.display_list,
                             g_app.navigation.current_url, event->code,
                             event->mods, &g_app.file_pick, origin, nav_target,
                             nav_cap, g_app.pending_post_body,
                             sizeof(g_app.pending_post_body), &is_post);
  if (frc == 2) {
    if (!browser_frames_allows_form(g_app.forms.focused_dom_node)) {
      browser_rt_error_record(BROWSER_ERR_SANDBOX_BLOCKED,
                              g_app.navigation.current_url, 0,
                              "Envio bloqueado pelo sandbox do iframe");
      browser_app_diagnostic("Envio bloqueado pelo sandbox do iframe.");
      *redraw_io = 1;
      return action;
    }
    g_app.pending_post = is_post;
    (void)capygfx_toolbar_set_address(&g_app.toolbar, nav_target);
    return CAPYGFX_TOOLBAR_ACTION_GO;
  }
  if (frc == 1) {
    *redraw_io = 1;
    return action;
  }

  jrc = browser_rt_dispatch_key(g_app.page, g_app.navigation.current_url,
                                width, "keydown", event->code, nav_target,
                                nav_cap);
  if (jrc == 2 && nav_target[0]) return CAPYGFX_TOOLBAR_ACTION_GO;
  if (jrc == 1) {
    in_rebuild_px(width, height);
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

static enum capygfx_toolbar_action in_dispatch_hit_node(
    size_t hit_node, const struct capy_gfx_event *event, int32_t py,
    int window, uint32_t *pixels, uint32_t width, uint32_t height,
    char *nav_target, size_t nav_cap, int *redraw_io) {
  struct capy_dom_doc *dom = &g_app.page->dom;
  size_t target = hit_node, lbl, anc;
  char origin[128];

  /* Resolve <label for="id"> or nested control click first. */
  lbl = in_find_ancestor_tag(dom, target, "label");
  if (lbl != CAPY_DOM_NONE) {
    size_t mapped = browser_forms_resolve_label(dom, lbl);
    if (mapped != CAPY_DOM_NONE) target = mapped;
  }

  /* 1. Focused <iframe> routing (sandboxed opaque origin aware). */
  anc = in_find_ancestor_tag(dom, target, "iframe");
  if (anc != CAPY_DOM_NONE) {
    browser_ime_cancel(&g_app.ime);
    browser_forms_reset(&g_app.forms);
    g_app.toolbar.address_focused = 0;
    (void)browser_frames_focus_node(anc);
    *redraw_io = 1;
    return CAPYGFX_TOOLBAR_ACTION_NONE;
  }
  browser_frames_blur();

  /* 2. Video player controls. */
  anc = in_find_ancestor_tag(dom, target, "video");
  if (anc != CAPY_DOM_NONE) {
    const struct capy_dl_px_node *vn =
        in_find_px_for_dom(g_app.dl_px, anc, CAPY_DL_PX_VIDEO);
    if (vn && browser_media_click_video_px(g_app.dl_px, vn, event->x,
                                           py + g_app.scroll_y,
                                           browser_app_now_ms())) {
      *redraw_io = 1;
      return CAPYGFX_TOOLBAR_ACTION_NONE;
    }
  }

  /* 3. Buttons & submit/reset inputs (single unified form serializer). */
  anc = in_find_ancestor_tag(dom, target, "button");
  if (anc == CAPY_DOM_NONE && target < dom->node_count &&
      dom->nodes[target].type == CAPY_DOM_ELEMENT &&
      in_eq_ci(dom->nodes[target].name, "input")) {
    size_t toff = 0u, tlen = 0u;
    if (capy_dom_find_attr(dom, &dom->nodes[target], "type", &toff, &tlen) &&
        (in_eq_ci_range(dom->strings + toff, tlen, "submit") ||
         in_eq_ci_range(dom->strings + toff, tlen, "button"))) {
      anc = target;
    }
  }
  if (anc != CAPY_DOM_NONE) {
    int is_post = 0;
    if (browser_forms_node_disabled(dom, anc)) return CAPYGFX_TOOLBAR_ACTION_NONE;
    if (!browser_frames_allows_form(anc)) {
      browser_rt_error_record(BROWSER_ERR_SANDBOX_BLOCKED,
                              g_app.navigation.current_url, 0,
                              "Formulario bloqueado pelo sandbox do iframe");
      browser_app_diagnostic("Formulario bloqueado pelo sandbox do iframe.");
      return CAPYGFX_TOOLBAR_ACTION_NONE;
    }
    in_current_origin(origin, sizeof(origin));
    if (browser_forms_submit_node(&g_app.forms, dom, anc,
                                  g_app.navigation.current_url,
                                  &g_app.file_pick, origin, nav_target, nav_cap,
                                  g_app.pending_post_body,
                                  sizeof(g_app.pending_post_body), &is_post)) {
      g_app.pending_post = is_post;
      (void)capygfx_toolbar_set_address(&g_app.toolbar, nav_target);
      return CAPYGFX_TOOLBAR_ACTION_GO;
    }
  }

  /* 4. Inputs: file, checkbox, radio, select, text/search/password, textarea. */
  {
    size_t ctrl = target;
    if (ctrl < dom->node_count && dom->nodes[ctrl].type == CAPY_DOM_ELEMENT &&
        (in_eq_ci(dom->nodes[ctrl].name, "input") ||
         in_eq_ci(dom->nodes[ctrl].name, "textarea") ||
         in_eq_ci(dom->nodes[ctrl].name, "select"))) {
      size_t toff = 0u, tlen = 0u;
      if (browser_forms_node_disabled(dom, ctrl)) return CAPYGFX_TOOLBAR_ACTION_NONE;
      browser_ime_cancel(&g_app.ime);
      g_app.toolbar.address_focused = 0;
      if (in_eq_ci(dom->nodes[ctrl].name, "input") &&
          capy_dom_find_attr(dom, &dom->nodes[ctrl], "type", &toff, &tlen) &&
          in_eq_ci_range(dom->strings + toff, tlen, "file")) {
        in_current_origin(origin, sizeof(origin));
        (void)browser_file_pick_open(&g_app.file_pick, ctrl, origin);
        capygfx_toolbar_set_detail(&g_app.toolbar,
                                   "Aguardando selecao de arquivo (ESC cancela)");
        *redraw_io = 1;
        return CAPYGFX_TOOLBAR_ACTION_NONE;
      }
      if (browser_forms_toggle_check(&g_app.forms, dom, ctrl) ||
          browser_forms_cycle_select(&g_app.forms, dom, ctrl) ||
          browser_forms_set_focus(&g_app.forms, dom, ctrl)) {
        *redraw_io = 1;
        return CAPYGFX_TOOLBAR_ACTION_NONE;
      }
    }
  }

  /* 5. Links (<a href> and <a download>, honoring iframe sandbox). */
  anc = in_find_ancestor_tag(dom, target, "a");
  if (anc != CAPY_DOM_NONE) {
    size_t hoff = 0u, hlen = 0u, doff = 0u, dlen = 0u;
    if (capy_dom_find_attr(dom, &dom->nodes[anc], "href", &hoff, &hlen) &&
        hlen > 0u) {
      char raw[BROWSER_NAVIGATION_URL_MAX];
      in_copy_n(raw, sizeof(raw), dom->strings + hoff, hlen);
      if (browser_navigation_resolve_redirect(g_app.navigation.current_url, raw,
                                              nav_target, nav_cap) < 0) {
        browser_app_copy_str(nav_target, nav_cap, raw);
      }
      if (capy_dom_find_attr(dom, &dom->nodes[anc], "download", &doff, &dlen)) {
        size_t dl_idx = 0u;
        if (!browser_frames_allows_download(anc)) {
          browser_app_diagnostic("Download bloqueado pelo sandbox do iframe.");
          return CAPYGFX_TOOLBAR_ACTION_NONE;
        }
        capygfx_toolbar_set_detail(&g_app.toolbar, "Baixando arquivo...");
        (void)browser_app_present(window, pixels, width, height);
        if (browser_downloads_start(&g_app.downloads, nav_target,
                                    g_app.fetch.page_origin_host, NULL, NULL,
                                    &dl_idx) == 0) {
          capygfx_toolbar_set_detail(&g_app.toolbar,
                                     "Download salvo em /home/admin/Downloads/");
        } else {
          browser_app_diagnostic("Falha ou bloqueio ao baixar arquivo.");
        }
        *redraw_io = 1;
        return CAPYGFX_TOOLBAR_ACTION_NONE;
      }
      (void)capygfx_toolbar_set_address(&g_app.toolbar, nav_target);
      return CAPYGFX_TOOLBAR_ACTION_GO;
    }
  }

  /* 6. Inline contentEditable focus (T17/E04: typing capy42 -> BS -> 3 -> capy43). */
  anc = in_find_contenteditable_host(dom, target);
  if (anc != CAPY_DOM_NONE && browser_rt_is_active()) {
    struct capygfx_toolbar_layout tl;
    int jrc;
    capygfx_toolbar_compute_layout_ex(&g_app.toolbar, width, height, &tl);
    browser_ime_cancel(&g_app.ime);
    browser_forms_reset(&g_app.forms);
    g_app.toolbar.address_focused = 0;
    browser_rt_edit_focus(target);
    jrc = browser_rt_dispatch_mouse_px(
        g_app.page, g_app.navigation.current_url, width, "click", event->x,
        event->y, tl.page_y, g_app.scroll_y, APP_CELL_W, APP_CELL_H, 0,
        g_app.dl_px, nav_target, nav_cap);
    if (jrc == 2 && nav_target[0]) return CAPYGFX_TOOLBAR_ACTION_GO;
    if (jrc == 1) in_rebuild_px(width, height);
    *redraw_io = 1;
    return CAPYGFX_TOOLBAR_ACTION_NONE;
  }

  return CAPYGFX_TOOLBAR_ACTION_NONE;
}

static enum capygfx_toolbar_action handle_mouse_down(
    const struct capy_gfx_event *event, int window, uint32_t *pixels,
    uint32_t width, uint32_t height, char *nav_target, size_t nav_cap,
    int *redraw_io) {
  struct capygfx_toolbar_layout layout;
  enum capygfx_toolbar_action action = CAPYGFX_TOOLBAR_ACTION_NONE;
  capygfx_toolbar_compute_layout_ex(&g_app.toolbar, width, height, &layout);

  if (g_app.toolbar.security_popover_open && layout.desktop_mode) {
    int open_sec = 0;
    if (capygfx_toolbar_popover_hit(&layout, event->x, event->y, &open_sec)) {
      g_app.toolbar.security_popover_open = 0;
      if (open_sec) {
        browser_app_copy_str(nav_target, nav_cap, "capy://security");
        return CAPYGFX_TOOLBAR_ACTION_GO;
      }
      *redraw_io = 1;
      return CAPYGFX_TOOLBAR_ACTION_NONE;
    }
  }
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
  if (action == CAPYGFX_TOOLBAR_ACTION_SECURITY_POPOVER) {
    *redraw_io = 1;
    return CAPYGFX_TOOLBAR_ACTION_NONE;
  }
  if (action == CAPYGFX_TOOLBAR_ACTION_TAB_NEW) {
    if (capygfx_toolbar_tab_new(&g_app.toolbar, "http://start.capyos/", "Nova guia") >= 0) {
      browser_app_copy_str(nav_target, nav_cap, "http://start.capyos/");
      return CAPYGFX_TOOLBAR_ACTION_GO;
    }
    *redraw_io = 1;
    return CAPYGFX_TOOLBAR_ACTION_NONE;
  }
  if (action == CAPYGFX_TOOLBAR_ACTION_TAB_CLOSE) {
    int next = capygfx_toolbar_tab_close(&g_app.toolbar, g_app.toolbar.action_tab_index);
    if (next >= 0) {
      browser_app_copy_str(nav_target, nav_cap, g_app.toolbar.tabs[next].url);
      return CAPYGFX_TOOLBAR_ACTION_GO;
    }
    *redraw_io = 1;
    return CAPYGFX_TOOLBAR_ACTION_NONE;
  }
  if (action == CAPYGFX_TOOLBAR_ACTION_TAB_SELECT) {
    if (g_app.toolbar.action_tab_index != g_app.toolbar.active_tab) {
      int next = capygfx_toolbar_tab_select(&g_app.toolbar, g_app.toolbar.action_tab_index);
      if (next >= 0) {
        browser_app_copy_str(nav_target, nav_cap, g_app.toolbar.tabs[next].url);
        return CAPYGFX_TOOLBAR_ACTION_GO;
      }
    }
    *redraw_io = 1;
    return CAPYGFX_TOOLBAR_ACTION_NONE;
  }
  if (action == CAPYGFX_TOOLBAR_ACTION_BOOKMARK) {
    char title[BROWSER_HISTORY_TITLE_MAX];
    size_t tlen = capy_dom_get_title(&g_app.page->dom, title, sizeof(title));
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

  if (action == CAPYGFX_TOOLBAR_ACTION_NONE && g_app.have_dl_px && g_app.dl_px &&
      event->y >= (int32_t)layout.page_y) {
    int32_t py = event->y - (int32_t)layout.page_y;
    size_t hit = capy_dl_px_hit_test(g_app.dl_px, g_app.scroll_y, event->x, py);
    if (hit != CAPY_DOM_NONE) {
      action = in_dispatch_hit_node(hit, event, py, window, pixels, width,
                                    height, nav_target, nav_cap, redraw_io);
      if (action != CAPYGFX_TOOLBAR_ACTION_NONE || *redraw_io) return action;
    }
    if (browser_rt_is_active()) {
      int jrc = browser_rt_dispatch_mouse_px(
          g_app.page, g_app.navigation.current_url, width, "click", event->x,
          event->y, layout.page_y, g_app.scroll_y, APP_CELL_W, APP_CELL_H, 0,
          g_app.dl_px, nav_target, nav_cap);
      if (jrc == 2 && nav_target[0]) return CAPYGFX_TOOLBAR_ACTION_GO;
      if (jrc == 1) in_rebuild_px(width, height);
    }
    *redraw_io = 1;
    return CAPYGFX_TOOLBAR_ACTION_NONE;
  }

  if (action == CAPYGFX_TOOLBAR_ACTION_NONE && g_app.display_list) {
    int is_post = 0;
    int frc = browser_forms_mouse_down(
        &g_app.forms, &g_app.page->dom, g_app.display_list,
        g_app.navigation.current_url, event->x, event->y, layout.page_y,
        g_app.scroll_y, APP_CELL_W, APP_CELL_H, nav_target, nav_cap,
        g_app.pending_post_body, sizeof(g_app.pending_post_body), &is_post);
    if (frc == 2) {
      g_app.pending_post = is_post;
      (void)capygfx_toolbar_set_address(&g_app.toolbar, nav_target);
      return CAPYGFX_TOOLBAR_ACTION_GO;
    }
    if (frc == 1) { *redraw_io = 1; return CAPYGFX_TOOLBAR_ACTION_NONE; }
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
          capygfx_toolbar_set_detail(&g_app.toolbar,
                                     "Download salvo em /home/admin/Downloads/");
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
      int jrc = browser_rt_dispatch_mouse_px(
          g_app.page, g_app.navigation.current_url, width, "click", event->x,
          event->y, layout.page_y, g_app.scroll_y, APP_CELL_W, APP_CELL_H, 0,
          NULL, nav_target, nav_cap);
      if (jrc == 2 && nav_target[0]) return CAPYGFX_TOOLBAR_ACTION_GO;
      if (jrc == 1) in_rebuild_px(width, height);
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
    browser_file_pick_revoke(&g_app.file_pick);
    browser_ime_cancel(&g_app.ime);
    *running_io = 0;
    return 0;
  }
  if (event->kind == CAPY_GFX_EV_SCROLL) {
    *redraw_io |= browser_app_scroll_by(-event->dy * (int32_t)(APP_CELL_H * 3u));
    return 0;
  }
  if (event->kind == CAPY_GFX_EV_FILE_PICK_RESULT) {
    /* code==0 cancels/revokes; non-zero needs a path channel (fail-closed). */
    if (event->code == 0u) {
      (void)browser_file_pick_complete(&g_app.file_pick, event->mods, 0, NULL);
      capygfx_toolbar_set_detail(&g_app.toolbar, "Selecao de arquivo cancelada.");
    } else {
      capygfx_toolbar_set_detail(
          &g_app.toolbar, "Selecao pendente: canal de caminho indisponivel.");
    }
    *redraw_io = 1;
    return 0;
  }
  if (event->kind == CAPY_GFX_EV_CLIPBOARD_DATA) {
    /* Only ingest desktop clipboard data while user gesture is fresh. */
    char byte = (char)(event->code & 0xFFu);
    if (byte != '\0') {
      (void)browser_clip_ingest_event_data(&g_app.clipboard,
                                           browser_app_now_ms(), &byte, 1u);
    }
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
    capygfx_toolbar_compute_layout_ex(&g_app.toolbar, rw, rh, &layout);
    if (g_app.navigation.state == BROWSER_NAVIGATION_READY &&
        g_app.page && g_app.navigation.body) {
      browser_app_rebuild_dl_px(rw, layout.page_height);
      if (g_app.have_dl_px && g_app.dl_px) {
        g_app.max_scroll_y = g_app.dl_px->content_height - (int32_t)layout.page_height;
        if (g_app.max_scroll_y < 0) g_app.max_scroll_y = 0;
        if (g_app.scroll_y > g_app.max_scroll_y) g_app.scroll_y = g_app.max_scroll_y;
      }
    }
    if (browser_app_present(window, pixels, rw, rh) != 0) {
      *redraw_io = 1;
      return 0;
    }
    *redraw_io = 0;
    return 0;
  }
  if (event->kind == CAPY_GFX_EV_MOUSE_MOVE) {
    capygfx_toolbar_compute_layout_ex(&g_app.toolbar, *width_io, *height_io, &layout);
    {
      int sb_h = (layout.page_height > 0u && event->y >= (int32_t)layout.page_y &&
                  event->x >= (int32_t)(*width_io > 16u ? *width_io - 16u : 0u));
      if (sb_h != g_app.scrollbar_hover) { g_app.scrollbar_hover = sb_h; *redraw_io = 1; }
    }
    if (g_app.menu_open && layout.desktop_mode) {
      int h = browser_menu_hover(*width_io, *height_io,
                                 layout.menu.x + layout.menu.width,
                                 layout.menu.y + layout.menu.height + 4u,
                                 event->x, event->y);
      if (h != g_app.menu_hover) { g_app.menu_hover = h; *redraw_io = 1; }
      return 0;
    }
    {
      enum capygfx_toolbar_action hov = capygfx_toolbar_hit_test(
          &g_app.toolbar, &layout, event->x, event->y);
      int ht = -1, htc = -1;
      if (layout.desktop_mode) {
        for (size_t ti = 0u; ti < layout.tab_count_layout && ti < CAPYGFX_MAX_TABS; ++ti) {
          const struct capygfx_toolbar_rect *tr = &layout.tab_rects[ti];
          const struct capygfx_toolbar_rect *cr = &layout.tab_close_rects[ti];
          if (event->x >= (int32_t)tr->x && event->x < (int32_t)(tr->x + tr->width) &&
              event->y >= (int32_t)tr->y && event->y < (int32_t)(tr->y + tr->height)) {
            ht = (int)ti;
            if (cr->width && event->x >= (int32_t)cr->x && event->x < (int32_t)(cr->x + cr->width) &&
                event->y >= (int32_t)cr->y && event->y < (int32_t)(cr->y + cr->height)) htc = (int)ti;
            break;
          }
        }
      }
      if (hov != g_app.toolbar.hovered_action || ht != g_app.toolbar.hovered_tab ||
          htc != g_app.toolbar.hovered_tab_close) {
        g_app.toolbar.hovered_action = hov; g_app.toolbar.hovered_tab = ht;
        g_app.toolbar.hovered_tab_close = htc; *redraw_io = 1;
      }
      if (browser_rt_is_active()) {
        char redir[BROWSER_NAVIGATION_URL_MAX];
        if (browser_rt_dispatch_mouse_px(
                g_app.page, g_app.navigation.current_url, *width_io,
                "mousemove", event->x, event->y, layout.page_y, g_app.scroll_y,
                APP_CELL_W, APP_CELL_H, 0,
                g_app.have_dl_px ? g_app.dl_px : NULL,
                redir, sizeof(redir)) == 1) {
          in_rebuild_px(*width_io, *height_io);
          *redraw_io = 1;
        }
      }
    }
    return 0;
  }
  if (event->kind == CAPY_GFX_EV_KEY_DOWN) {
    browser_clip_note_gesture(&g_app.clipboard, browser_app_now_ms());
    action = handle_key_down(event, *width_io, *height_io, nav_target,
                             sizeof(nav_target), redraw_io);
  } else if (event->kind == CAPY_GFX_EV_TEXT_INPUT ||
             event->kind == CAPY_GFX_EV_IME_COMPOSITION) {
    char ime_out[CAPY_IME_PREEDIT_MAX];
    enum capy_ime_result ir;
    if (event->kind == CAPY_GFX_EV_IME_COMPOSITION && event->code == 0u) {
      browser_ime_cancel(&g_app.ime);
      *redraw_io = 1;
    } else {
      int is_dead = (event->kind == CAPY_GFX_EV_IME_COMPOSITION) ||
                    ((event->mods & CAPY_KEY_MOD_DEAD) != 0u);
      ir = browser_ime_feed_key(&g_app.ime, (char)(event->code & 0xFFu),
                                is_dead, ime_out, sizeof(ime_out));
      if (ir == CAPY_IME_COMMIT && ime_out[0] != '\0') {
        size_t ulen = browser_app_len(ime_out);
        if (g_app.toolbar.address_focused) {
          size_t k;
          for (k = 0u; k < ulen; ++k)
            action = capygfx_toolbar_key(&g_app.toolbar,
                                         (uint32_t)(unsigned char)ime_out[k]);
          *redraw_io = 1;
        } else if (g_app.forms.focused_dom_node != CAPY_DOM_NONE) {
          if (browser_forms_insert_utf8(&g_app.forms, &g_app.page->dom,
                                        ime_out, ulen))
            *redraw_io = 1;
        } else if (browser_rt_is_active()) {
          int jrc = browser_rt_edit_insert_utf8(
              g_app.page, g_app.navigation.current_url, *width_io, ime_out,
              ulen, nav_target, sizeof(nav_target));
          if (jrc == 2 && nav_target[0]) {
            action = CAPYGFX_TOOLBAR_ACTION_GO;
          } else if (jrc == 1) {
            in_rebuild_px(*width_io, *height_io);
            *redraw_io = 1;
          }
        }
      } else if (ir == CAPY_IME_NONE) {
        *redraw_io = 1;
      }
    }
  } else if (event->kind == CAPY_GFX_EV_KEY_UP &&
             !g_app.toolbar.address_focused &&
             g_app.forms.focused_dom_node == CAPY_DOM_NONE &&
             browser_rt_is_active()) {
    char redir[BROWSER_NAVIGATION_URL_MAX];
    if (browser_rt_dispatch_key(g_app.page, g_app.navigation.current_url,
                                *width_io, "keyup", event->code, redir,
                                sizeof(redir)) == 1) {
      in_rebuild_px(*width_io, *height_io);
      *redraw_io = 1;
    }
  } else if (event->kind == CAPY_GFX_EV_MOUSE_DOWN) {
    browser_clip_note_gesture(&g_app.clipboard, browser_app_now_ms());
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

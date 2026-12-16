/*
 * userland/bin/capygfx/browser_app_runtime.c — Live persistent CapyJS + Canvas
 * 2D + external script + meta-refresh/JS redirect driver for Navegador Capy.
 * Pure freestanding C (no libc, large state in .bss, <= 350 lines).
 */
#include "browser_app_runtime.h"

#include "drivers/input/keyboard_layout.h"
#include "net/http_csp.h"
#include "net/http_privacy.h"

#define RT_MAX_EXT_SCRIPT_BYTES (64u * 1024u)

/* Lives in .bss (too large for the 64 KiB ring-3 stack). */
static struct capy_js_runtime g_js_rt;
static int g_rt_active;

static char rt_lower(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static int rt_prefix_ci(const char *s, const char *pfx) {
  size_t i = 0u;
  if (!s || !pfx) return 0;
  while (pfx[i]) {
    if (!s[i] || rt_lower(s[i]) != rt_lower(pfx[i])) return 0;
    i++;
  }
  return 1;
}

static int rt_relayout_if_dirty(struct capy_page *page, const char *page_url,
                                uint32_t page_width) {
  long viewport = (long)(page_width / 8u);
  if (!page || !g_js_rt.dom_dirty || viewport < 1) return 0;
  g_js_rt.dom_dirty = 0;
  if (capy_css_cascade(&page->dom, &page->stylesheet, &page->cascade) !=
      CAPY_CSS_CASCADE_OK)
    return 0;
  if (capy_layout(&page->dom, &page->stylesheet, &page->cascade, viewport,
                  &page->layout) != CAPY_LAYOUT_OK)
    return 0;
  if (capy_displaylist(&page->dom, &page->stylesheet, &page->cascade,
                       &page->layout, page_url, &page->display_list) !=
      CAPY_DL_OK)
    return 0;
  return 1;
}

static void rt_extract_host(const char *url, char *host, size_t cap) {
  size_t i = 0u, pos = 0u;
  if (!host || cap == 0u) return;
  host[0] = '\0';
  if (!url) return;
  while (url[i] && !(url[i] == ':' && url[i + 1u] == '/' && url[i + 2u] == '/'))
    i++;
  if (!url[i]) return;
  i += 3u;
  while (url[i] && url[i] != '/' && url[i] != '?' && url[i] != '#' &&
         url[i] != ':' && pos + 1u < cap) {
    host[pos++] = rt_lower(url[i++]);
  }
  host[pos] = '\0';
}

static int rt_validate_and_resolve_redirect(const char *base_url,
                                            const char *raw_target,
                                            char *out_url, size_t out_cap) {
  char resolved[BROWSER_NAVIGATION_URL_MAX];
  char base_host[128];
  char target_host[128];
  if (!raw_target || !raw_target[0] || !out_url || out_cap == 0u) return 0;
  out_url[0] = '\0';
  if (rt_prefix_ci(raw_target, "capy://")) {
    if (!base_url ||
        (!rt_prefix_ci(base_url, "capy://") &&
         !rt_prefix_ci(base_url, "http://start.capyos/") &&
         !rt_prefix_ci(base_url, "https://start.capyos/")))
      return 0;
    size_t i = 0u;
    while (raw_target[i] && i + 1u < out_cap) {
      out_url[i] = raw_target[i];
      i++;
    }
    out_url[i] = '\0';
    return 1;
  }
  if (browser_navigation_resolve_redirect(base_url, raw_target, resolved,
                                          sizeof(resolved)) < 0) {
    if (browser_navigation_normalize_input(raw_target, resolved,
                                           sizeof(resolved)) < 0)
      return 0;
  }
  /* Never allow silent HTTPS -> HTTP downgrade via meta-refresh or JS. */
  if (base_url && rt_prefix_ci(base_url, "https://") &&
      !rt_prefix_ci(resolved, "https://"))
    return 0;
  /* Enforce SSRF / Private-Network-Access on soft redirects. */
  rt_extract_host(base_url, base_host, sizeof(base_host));
  rt_extract_host(resolved, target_host, sizeof(target_host));
  if (base_host[0] != '\0' && target_host[0] != '\0' &&
      !http_privacy_ssrf_allowed(base_host, target_host))
    return 0;
  {
    size_t i = 0u;
    while (resolved[i] && i + 1u < out_cap) {
      out_url[i] = resolved[i];
      i++;
    }
    out_url[i] = '\0';
  }
  return out_url[0] != '\0';
}

static int rt_check_js_redirect(const char *page_url, char *out_redirect,
                                size_t out_redirect_cap) {
  char raw[BROWSER_NAVIGATION_URL_MAX];
  if (!g_rt_active || !out_redirect || out_redirect_cap == 0u) return 0;
  if (!capy_js_runtime_take_redirect(&g_js_rt, raw, sizeof(raw))) return 0;
  return rt_validate_and_resolve_redirect(page_url, raw, out_redirect,
                                          out_redirect_cap);
}

void browser_rt_reset(void) { g_rt_active = 0; }

int browser_rt_is_active(void) { return g_rt_active; }

int browser_rt_start_page(struct capy_page *page,
                          const struct browser_resources *res,
                          struct browser_fetch_ctx *fetch,
                          struct http_response *scratch_resp,
                          const char *page_url, int page_secure,
                          int compatibility_mode, long now_ticks,
                          uint32_t page_width, uint32_t page_height,
                          char *out_redirect, size_t out_redirect_cap) {
  struct capy_js_policy policy;
  struct capy_js_report report;
  char meta_url[BROWSER_NAVIGATION_URL_MAX];
  unsigned int meta_delay = 0u;

  g_rt_active = 0;
  if (out_redirect && out_redirect_cap > 0u) out_redirect[0] = '\0';
  if (!page) return 0;

  /* 1. Check <meta http-equiv="refresh" content="delay;url=..."> first. */
  if (capy_dom_find_meta_refresh(&page->dom, &meta_delay, meta_url,
                                 sizeof(meta_url)) &&
      meta_delay <= 5u &&
      rt_validate_and_resolve_redirect(page_url, meta_url, out_redirect,
                                       out_redirect_cap)) {
    return 1;
  }

  /* 2. Initialize persistent CapyJS runtime for interactive pages/games. */
  capy_js_policy_init_interactive(&policy);
  if (capy_js_runtime_init(&g_js_rt, &page->dom, &policy, page_url) !=
      CAPY_JS_OK)
    return 0;

  g_js_rt.viewport_width = page_width;
  g_js_rt.viewport_height = page_height;
  g_js_rt.now_ms = (uint64_t)(now_ticks > 0 ? now_ticks : 1L) * 10u;
  g_js_rt.prng_seed = (uint32_t)(g_js_rt.now_ms ^ 0x5A3C91E7u);
  if (g_js_rt.prng_seed == 0u) g_js_rt.prng_seed = 0x13579BDFu;
  g_rt_active = 1;

  /* 3. Execute inline scripts only when CSP permits them. */
  if (!fetch || http_csp_allow_inline_script(&fetch->csp)) {
    (void)capy_js_runtime_run_scripts(&g_js_rt, &report);
  } else {
    fetch->privacy.csp_blocked++;
  }

  /* 4. Fetch & run allowed external <script src="..."> (tracker/SSRF/CSP gated). */
  if (res && fetch && scratch_resp && !compatibility_mode) {
    size_t i;
    for (i = 0u; i < res->script_count && i < BROWSER_RESOURCES_MAX_SCRIPTS;
         ++i) {
      const char *surl = res->script_urls[i];
      int rc;
      if (!browser_fetch_subresource_allowed_ex(fetch, page_secure,
                                                HTTP_CSP_SCRIPT_SRC, surl))
        continue;
      rc = browser_fetch_get(fetch, surl, scratch_resp, now_ticks);
      if (rc >= 0 && scratch_resp->status_code >= 200 &&
          scratch_resp->status_code < 300 && scratch_resp->body &&
          scratch_resp->body_len > 0u &&
          scratch_resp->body_len <= RT_MAX_EXT_SCRIPT_BYTES) {
        (void)capy_js_runtime_eval(&g_js_rt, (const char *)scratch_resp->body,
                                   scratch_resp->body_len, &report);
      }
    }
  }

  (void)rt_relayout_if_dirty(page, page_url, page_width);
  if (rt_check_js_redirect(page_url, out_redirect, out_redirect_cap)) return 1;
  return 0;
}

int browser_rt_tick(struct capy_page *page, const char *page_url,
                    uint32_t page_width, uint64_t now_ms,
                    char *out_redirect, size_t out_redirect_cap) {
  struct capy_js_report report;
  int redraw = 0;
  if (!g_rt_active || !page) return 0;
  (void)capy_js_runtime_tick(&g_js_rt, now_ms, &report);
  if (rt_relayout_if_dirty(page, page_url, page_width)) redraw = 1;
  if (g_js_rt.canvas_dirty) {
    g_js_rt.canvas_dirty = 0;
    redraw = 1;
  }
  if (rt_check_js_redirect(page_url, out_redirect, out_redirect_cap)) return 2;
  return redraw;
}

static void rt_map_keycode(uint32_t keycode, char *key_name, size_t cap,
                           int *js_code) {
  const char *name = "";
  int kc = (int)keycode;
  if (keycode == KEY_UP) { name = "ArrowUp"; kc = 38; }
  else if (keycode == KEY_DOWN) { name = "ArrowDown"; kc = 40; }
  else if (keycode == KEY_LEFT) { name = "ArrowLeft"; kc = 37; }
  else if (keycode == KEY_RIGHT) { name = "ArrowRight"; kc = 39; }
  else if (keycode == '\r' || keycode == '\n') { name = "Enter"; kc = 13; }
  else if (keycode == 0x1bu) { name = "Escape"; kc = 27; }
  else if (keycode == ' ') { name = " "; kc = 32; }
  else if (keycode == '\b' || keycode == 0x7fu) { name = "Backspace"; kc = 8; }
  else if (keycode >= 0x20u && keycode <= 0x7eu) {
    if (cap >= 2u) {
      key_name[0] = (char)keycode;
      key_name[1] = '\0';
    }
    if (keycode >= 'a' && keycode <= 'z') kc = (int)(keycode - 'a' + 'A');
    *js_code = kc;
    return;
  }
  {
    size_t i = 0u;
    while (name[i] && i + 1u < cap) {
      key_name[i] = name[i];
      i++;
    }
    if (cap > 0u) key_name[i] = '\0';
  }
  *js_code = kc;
}

int browser_rt_dispatch_key(struct capy_page *page, const char *page_url,
                            uint32_t page_width, const char *event_type,
                            uint32_t keycode, char *out_redirect,
                            size_t out_redirect_cap) {
  char key_name[16];
  int js_code = 0;
  struct capy_js_report report;
  int redraw = 0;
  if (!g_rt_active || !page || !event_type) return 0;
  rt_map_keycode(keycode, key_name, sizeof(key_name), &js_code);
  if (key_name[0] == '\0') return 0;
  (void)capy_js_runtime_dispatch_key(&g_js_rt, event_type, key_name, js_code,
                                     &report);
  if (rt_relayout_if_dirty(page, page_url, page_width)) redraw = 1;
  if (g_js_rt.canvas_dirty) {
    g_js_rt.canvas_dirty = 0;
    redraw = 1;
  }
  if (rt_check_js_redirect(page_url, out_redirect, out_redirect_cap)) return 2;
  return redraw;
}

int browser_rt_dispatch_mouse(struct capy_page *page, const char *page_url,
                              uint32_t page_width, const char *event_type,
                              int32_t mouse_x, int32_t mouse_y,
                              uint32_t page_y, int32_t scroll_y,
                              uint32_t cell_w, uint32_t cell_h, int button,
                              char *out_redirect, size_t out_redirect_cap) {
  size_t i;
  size_t target = CAPY_DOM_NONE;
  int rel_x = (int)mouse_x;
  int rel_y = (int)(mouse_y - (int32_t)page_y + scroll_y);
  struct capy_js_report report;
  int redraw = 0;

  if (!g_rt_active || !page || !event_type || mouse_y < (int32_t)page_y)
    return 0;
  /* Find topmost matching canvas/button/element box for local coordinates. */
  for (i = page->display_list.node_count; i > 0u; --i) {
    const struct capy_dl_node *nd = &page->display_list.nodes[i - 1u];
    int64_t x0, y0, w, h;
    if (nd->dom_node == CAPY_DOM_NONE) continue;
    x0 = (int64_t)nd->x * (int64_t)cell_w;
    y0 = (int64_t)page_y + (int64_t)nd->y * (int64_t)cell_h - (int64_t)scroll_y;
    w = (int64_t)(nd->width > 0 ? nd->width : 1) * (int64_t)cell_w;
    h = (int64_t)(nd->height > 0 ? nd->height : 1) * (int64_t)cell_h;
    if ((int64_t)mouse_x >= x0 && (int64_t)mouse_x < x0 + w &&
        (int64_t)mouse_y >= y0 && (int64_t)mouse_y < y0 + h) {
      target = nd->dom_node;
      if (nd->kind == CAPY_DL_CANVAS) {
        rel_x = (int)((int64_t)mouse_x - x0);
        rel_y = (int)((int64_t)mouse_y - y0);
        break;
      }
    }
  }
  (void)capy_js_runtime_dispatch_mouse(&g_js_rt, event_type, rel_x, rel_y,
                                       button, target, &report);
  if (rt_relayout_if_dirty(page, page_url, page_width)) redraw = 1;
  if (g_js_rt.canvas_dirty) {
    g_js_rt.canvas_dirty = 0;
    redraw = 1;
  }
  if (rt_check_js_redirect(page_url, out_redirect, out_redirect_cap)) return 2;
  return redraw;
}

int browser_rt_resolve_canvas(void *ctx, size_t dom_node,
                              const uint32_t **pixels, uint32_t *width,
                              uint32_t *height) {
  const struct capy_js_canvas *c;
  (void)ctx;
  if (!g_rt_active || !pixels || !width || !height) return 0;
  c = capy_js_runtime_get_canvas(&g_js_rt, dom_node);
  if (!c || !c->in_use || c->width == 0u || c->height == 0u) return 0;
  *pixels = c->pixels;
  *width = c->width;
  *height = c->height;
  return 1;
}

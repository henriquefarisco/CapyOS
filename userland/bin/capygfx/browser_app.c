/*
 * userland/bin/capygfx/browser_app.c — Retained ring-3 Navegador Capy runtime:
 * Omnibox, HTTPS/TLS/gzip/POST, anti-tracking/CSP/SSRF, persistent history &
 * bookmarks, streaming downloads, interactive forms, live CapyJS + Canvas 2D
 * games, <meta refresh>/JS redirects, rich media, and Refinamento-Layout UI.
 */
#include "browser_app.h"
#include "browser_app_internal.h"

#include <capylibc/capylibc.h>
#include <capylibc-net/capy_net_error.h>

#include "browser_app_runtime.h"
#include "browser_pages.h"
#include "browser_render_px.h"
#include "net/http_privacy.h"

extern void browser_rt_cookies_load_disk(struct http_cookie_jar *jar, long now);
extern void browser_rt_cookies_save_disk(const struct http_cookie_jar *jar,
                                         int privacy_strict, long now);

#ifdef CAPYOS_HAVE_CAPYCODECS_IMAGE
#include "browser_image.h"
#endif

#define APP_PAGE_BYTES_MAX (64u * 1024u * 1024u)
#define APP_PAGE_TICKS_MAX 12L
#define APP_GFX_RETRY_MAX 4u
#define APP_POLL_ERROR_MAX 8u
#define APP_SOFT_REDIRECT_MAX 4u

/* Small control struct lives in .bss; bulk arenas use lazy capy_mmap. */
struct browser_app_state g_app;

static void *app_lazy_alloc(size_t bytes) {
  void *p;
  if (bytes == 0u) return NULL;
  p = capy_mmap(NULL, bytes, CAPY_PROT_READ | CAPY_PROT_WRITE, 0u);
  if (!p || p == (void *)-1) return NULL;
  return p;
}

int browser_app_ensure_arenas(void) {
  if (!g_app.page) g_app.page = (struct capy_page *)app_lazy_alloc(sizeof(*g_app.page));
  if (!g_app.resources)
    g_app.resources = (struct browser_resources *)app_lazy_alloc(sizeof(*g_app.resources));
  if (!g_app.document) g_app.document = (uint8_t *)app_lazy_alloc(APP_DOCUMENT_MAX);
  if (!g_app.css) g_app.css = (char *)app_lazy_alloc(BROWSER_RESOURCES_CSS_MAX);
  if (!g_app.style_sheet)
    g_app.style_sheet = (struct capy_style_sheet *)app_lazy_alloc(sizeof(*g_app.style_sheet));
  if (!g_app.style_tree)
    g_app.style_tree = (struct capy_style_tree *)app_lazy_alloc(sizeof(*g_app.style_tree));
  if (!g_app.dl_px) g_app.dl_px = (struct capy_dl_px *)app_lazy_alloc(sizeof(*g_app.dl_px));
  return (g_app.page && g_app.resources && g_app.document && g_app.css &&
          g_app.style_sheet && g_app.style_tree && g_app.dl_px)
             ? 0
             : -1;
}

size_t browser_app_len(const char *s) {
  size_t n = 0u;
  if (!s) return 0u;
  while (s[n]) n++;
  return n;
}

static char app_lower(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

int browser_app_equal(const char *a, const char *b) {
  size_t i = 0u;
  if (!a || !b) return 0;
  while (a[i] && b[i] && a[i] == b[i]) i++;
  return a[i] == '\0' && b[i] == '\0';
}

static int app_prefix_ci(const char *s, const char *prefix) {
  size_t i = 0u;
  if (!s || !prefix) return 0;
  while (prefix[i]) {
    if (!s[i] || app_lower(s[i]) != app_lower(prefix[i])) return 0;
    i++;
  }
  return 1;
}

void browser_app_copy_str(char *dst, size_t cap, const char *src) {
  size_t i = 0u;
  if (!dst || cap == 0u) return;
  if (!src) {
    dst[0] = '\0';
    return;
  }
  while (src[i] && i + 1u < cap) {
    dst[i] = src[i];
    i++;
  }
  dst[i] = '\0';
}

void browser_app_diagnostic(const char *message) {
  static const char prefix[] = "[capybrowser] ";
  char line[160];
  size_t pos = 0u, i;
  if (!message) message = "erro desconhecido";
  capygfx_toolbar_set_detail(&g_app.toolbar, message);
  for (i = 0u; prefix[i] && pos + 1u < sizeof(line); ++i)
    line[pos++] = prefix[i];
  for (i = 0u; message[i] && pos + 2u < sizeof(line); ++i)
    line[pos++] = message[i];
  line[pos++] = '\n';
  line[pos] = '\0';
  capy_write(2, line, pos);
}

static void app_diagnostic_net(int error) {
  static const char prefix[] = "Falha de rede: ";
  const char *cause = capy_net_strerror((capy_net_err_t)error);
  char message[CAPYGFX_TOOLBAR_DETAIL_MAX];
  size_t pos = 0u, i;
  for (i = 0u; prefix[i] && pos + 1u < sizeof(message); ++i)
    message[pos++] = prefix[i];
  for (i = 0u; cause[i] && pos + 1u < sizeof(message); ++i)
    message[pos++] = cause[i];
  message[pos] = '\0';
  browser_app_diagnostic(message);
}

static const char *app_navigation_diagnostic(void) {
  switch (g_app.navigation.state) {
  case BROWSER_NAVIGATION_INVALID_URL:
    return "Endereco invalido. Use http://, https:// ou termos de busca.";
  case BROWSER_NAVIGATION_FETCH_ERROR:
    return "Falha de rede, DNS ou TLS. A janela continua aberta.";
  case BROWSER_NAVIGATION_HTTP_ERROR:
    return "O site retornou um erro HTTP.";
  case BROWSER_NAVIGATION_TOO_LARGE:
    return "Pagina excedeu limite de seguranca; carregamento recusado.";
  case BROWSER_NAVIGATION_UNSUPPORTED_CONTENT:
    return "Tipo de conteudo nao suportado.";
  case BROWSER_NAVIGATION_RENDER_ERROR:
    return "Falha ao renderizar; pagina anterior preservada.";
  case BROWSER_NAVIGATION_REDIRECT_INVALID:
  case BROWSER_NAVIGATION_REDIRECT_LOOP:
  case BROWSER_NAVIGATION_REDIRECT_LIMIT:
  case BROWSER_NAVIGATION_DOWNGRADE_BLOCKED:
    return "Redirecionamento bloqueado por seguranca ou limite.";
  default:
    return "Nao foi possivel abrir este site.";
  }
}

static const char *app_header(const struct http_response *response,
                              const char *name) {
  uint32_t i;
  if (!response || !name) return NULL;
  for (i = 0u; i < response->header_count && i < HTTP_MAX_HEADERS; ++i) {
    size_t j = 0u;
    while (response->headers[i].name[j] && name[j] &&
           app_lower(response->headers[i].name[j]) == app_lower(name[j]))
      j++;
    if (response->headers[i].name[j] == '\0' && name[j] == '\0')
      return response->headers[i].value;
  }
  return NULL;
}

long browser_app_now(void) {
  long now = capy_clock_realtime();
  return now >= 0 ? now : capy_time();
}

uint64_t browser_app_now_ms(void) {
  uint64_t us = capy_clock_monotonic_us();
  if (us > 0u) return us / 1000u;
  return (uint64_t)(capy_time() > 0 ? capy_time() : 1L) * 10u;
}

static int app_page_secure(void) {
  return app_prefix_ci(g_app.navigation.current_url, "https://");
}

struct browser_media_env browser_app_media_env(void) {
  struct browser_media_env env;
  env.fetch = &g_app.fetch;
  env.budget = &g_app.budget;
  env.scratch_resp = &g_app.http_response;
  env.page_secure = app_page_secure();
  env.now_ticks = browser_app_now();
  env.now_ms = browser_app_now_ms();
  return env;
}

static int app_fetch_navigation(void *unused, const char *url, int force_reload,
                                struct browser_navigation_response *out) {
  char effective[BROWSER_FETCH_URL_MAX];
  int hsts_required = 0;
  enum http_fetch_decision decision;
  int result;
  const char *wire_url = url;
  (void)unused;
  if (!url || !out) return -1;

  if (browser_pages_is_internal(url)) {
    size_t len;
    if (browser_app_equal(url, "capy://history-clear")) {
      browser_history_clear(&g_app.history);
      (void)browser_history_save_disk(&g_app.history);
    } else if (browser_app_equal(url, "capy://toggle-private")) {
      g_app.history.private_mode = !g_app.history.private_mode;
      g_app.fetch.privacy_mode = g_app.history.private_mode
                                     ? HTTP_PRIVACY_STRICT
                                     : HTTP_PRIVACY_STANDARD;
      g_app.toolbar.private_mode = g_app.history.private_mode;
      browser_rt_storage_set_private_mode(g_app.history.private_mode);
      if (!g_app.history.private_mode) {
        browser_rt_storage_clear_private();
        browser_rt_idb_clear_private();
      }
    }
    if (browser_app_ensure_arenas() != 0) return -1;
    len = browser_pages_render(url, &g_app.history, &g_app.downloads,
                               &g_app.fetch.privacy, g_app.history.private_mode,
                               (char *)g_app.document, APP_DOCUMENT_MAX);
    out->status_code = 200;
    out->body = g_app.document;
    out->body_len = len;
    out->content_type = "text/html";
    out->location = NULL;
    out->truncated = 0;
    g_app.fetch.last_content_disposition[0] = '\0';
    browser_fetch_set_document_context(&g_app.fetch, url, NULL);
    return 0;
  }

  decision = browser_fetch_plan(&g_app.fetch, url, browser_app_now(), effective,
                                sizeof(effective), &hsts_required);
  if (decision == HTTP_FETCH_BLOCK) {
    g_app.fetch.privacy.dangerous_scheme_blocked++;
    return -1;
  }
  if (!app_prefix_ci(url, "http://") || hsts_required) wire_url = effective;

  /* SSRF / Private-Network-Access check on cross-origin redirects. */
  {
    struct http_request tmp_req;
    if (browser_fetch_fill_request(wire_url, &tmp_req) == 0 &&
        g_app.fetch.page_origin_host[0] != '\0' &&
        !browser_pages_is_internal(g_app.navigation.current_url) &&
        !http_privacy_ssrf_allowed(g_app.fetch.page_origin_host, tmp_req.host)) {
      g_app.fetch.privacy.ssrf_blocked++;
      return -1;
    }
  }

  if (g_app.pending_post) {
    g_app.pending_post = 0;
    result = browser_fetch_post(
        &g_app.fetch, wire_url, "application/x-www-form-urlencoded",
        (const uint8_t *)g_app.pending_post_body,
        browser_app_len(g_app.pending_post_body), &g_app.http_response,
        browser_app_now());
  } else {
    result = force_reload
                 ? browser_fetch_get_reload(&g_app.fetch, wire_url,
                                            &g_app.http_response,
                                            browser_app_now())
                 : browser_fetch_get(&g_app.fetch, wire_url,
                                     &g_app.http_response, browser_app_now());
  }
  if (result < 0) {
    capy_net_err_t net_error = capy_net_last_error();
    return net_error != CAPY_NET_OK ? (int)net_error : -1;
  }

  out->status_code = g_app.http_response.status_code;
  out->body = g_app.http_response.body;
  out->body_len = g_app.http_response.body_len;
  out->content_type = app_header(&g_app.http_response, "Content-Type");
  out->location =
      g_app.http_response.location[0] ? g_app.http_response.location : NULL;
  out->truncated = g_app.http_response.truncated;
  if (g_app.fetch.privacy_mode != HTTP_PRIVACY_STRICT) {
    browser_rt_cookies_save_disk(&g_app.fetch.session.jar, 0,
                                 browser_app_now());
  }

  if (out->status_code >= 200 && out->status_code < 300) {
    size_t i;
    if (browser_app_ensure_arenas() != 0) return -1;
    browser_fetch_set_document_context(&g_app.fetch, wire_url,
                                       &g_app.http_response);
    if (out->body_len > APP_DOCUMENT_MAX) {
      out->truncated = 1;
      return 0;
    }
    for (i = 0u; i < out->body_len; ++i) g_app.document[i] = out->body[i];
    out->body = g_app.document;
  }
  return 0;
}

static int app_media_type_is(const char *content_type, const char *wanted) {
  size_t i = 0u;
  if (!content_type || content_type[0] == '\0') return 1;
  while (wanted[i]) {
    if (!content_type[i] || app_lower(content_type[i]) != app_lower(wanted[i]))
      return 0;
    i++;
  }
  return content_type[i] == '\0' || content_type[i] == ';' ||
         content_type[i] == ' ' || content_type[i] == '\t';
}

static int app_document_type_allowed(const char *content_type) {
  return app_media_type_is(content_type, "text/html") ||
         app_media_type_is(content_type, "application/xhtml+xml") ||
         app_media_type_is(content_type, "text/plain");
}

static int app_css_append(const uint8_t *bytes, size_t len) {
  size_t i, room = BROWSER_RESOURCES_CSS_MAX - g_app.css_len;
  int complete = 1;
  if (!g_app.css || (!bytes && len != 0u)) return 0;
  if (room == 0u) return len == 0u;
  if (len + 1u > room) {
    len = room > 1u ? room - 1u : 0u;
    complete = 0;
  }
  for (i = 0u; i < len; ++i) g_app.css[g_app.css_len++] = (char)bytes[i];
  if (g_app.css_len < BROWSER_RESOURCES_CSS_MAX) g_app.css[g_app.css_len++] = '\n';
  return complete;
}

static void app_update_scroll_bounds(uint32_t page_height) {
  if (g_app.have_dl_px && g_app.dl_px) {
    g_app.max_scroll_y = g_app.dl_px->content_height - (int32_t)page_height;
    if (g_app.max_scroll_y < 0) g_app.max_scroll_y = 0;
    if (g_app.scroll_y > g_app.max_scroll_y) g_app.scroll_y = g_app.max_scroll_y;
    return;
  }
  if (!g_app.display_list) {
    g_app.max_scroll_y = 0;
    return;
  }
  g_app.max_scroll_y =
      (int32_t)((int64_t)g_app.display_list->content_height * APP_CELL_H) -
      (int32_t)page_height;
  if (g_app.max_scroll_y < 0) g_app.max_scroll_y = 0;
  if (g_app.scroll_y > g_app.max_scroll_y) g_app.scroll_y = g_app.max_scroll_y;
}

int browser_app_scroll_by(int32_t delta) {
  int32_t before = g_app.scroll_y;
  g_app.scroll_y += delta;
  if (g_app.scroll_y < 0) g_app.scroll_y = 0;
  if (g_app.scroll_y > g_app.max_scroll_y) g_app.scroll_y = g_app.max_scroll_y;
  if (g_app.toolbar.active_tab < g_app.toolbar.tab_count)
    g_app.toolbar.tabs[g_app.toolbar.active_tab].scroll_y = g_app.scroll_y;
  return before != g_app.scroll_y;
}

static int app_iframe_fetch_cb(void *ctx, const char *url, char *out_html,
                               size_t out_cap, size_t *out_len, int *out_status) {
  int rc; (void)ctx;
  if (!url || !out_html || out_cap == 0u || !out_len || !out_status) return -1;
  if (!browser_fetch_subresource_allowed_ex(&g_app.fetch, g_app.page_secure, HTTP_CSP_DEFAULT_SRC, url)) {
    *out_status = 0; *out_len = 0u; return -1;
  }
  rc = browser_fetch_exchange_into(&g_app.fetch, "GET", url, NULL, NULL, 0u, NULL, 0, NULL,
                                   (uint8_t *)out_html, out_cap, &g_app.http_response, browser_app_now(), 0);
  *out_status = rc >= 0 ? g_app.http_response.status_code : 0;
  *out_len = (rc >= 0 && g_app.http_response.body_len <= out_cap) ? g_app.http_response.body_len : 0u;
  return (rc >= 0 && *out_status >= 200 && *out_status < 300) ? 0 : -1;
}

int browser_app_build_page(uint32_t page_width, uint32_t page_height) {
  long viewport = (long)(page_width / APP_CELL_W);
  if (!g_app.navigation.body || viewport < 1 || browser_app_ensure_arenas() != 0)
    return -1;
  page_budget_init(&g_app.budget, APP_PAGE_BYTES_MAX, APP_PAGE_TICKS_MAX,
                   browser_app_now());
  if (!page_budget_add_bytes(&g_app.budget, g_app.navigation.body_len))
    return -1;
  capy_yield();

  browser_forms_reset(&g_app.forms);
  browser_ime_init(&g_app.ime);
  browser_file_pick_revoke(&g_app.file_pick);
  browser_rt_reset();
  g_app.pending_redirect[0] = '\0';

  /* Discovery needs only a parsed DOM, not a throwaway layout/display list. */
  if (capy_html_parse_mode((const char *)g_app.navigation.body,
                           g_app.navigation.body_len, &g_app.page->dom, 1) !=
      CAPY_DOM_OK)
    return -1;
  if (browser_resources_discover(&g_app.page->dom, g_app.navigation.current_url,
                                 g_app.resources) != 0)
    return -1;
  capy_yield();

  g_app.css_len = 0u;
  g_app.page_secure = app_page_secure();
  g_app.compatibility_mode =
      (g_app.navigation.document_truncated && g_app.navigation.body_len == 0u)
          ? 1
          : 0;
  if (!app_css_append((const uint8_t *)g_app.resources->inline_css,
                      g_app.resources->inline_css_len))
    g_app.resources->truncated = 1;
  {
    struct browser_media_env env = browser_app_media_env();
    browser_media_fetch_css(&env, g_app.resources, g_app.css,
                            BROWSER_RESOURCES_CSS_MAX, &g_app.css_len,
                            g_app.compatibility_mode);
  }
  capy_yield();

  if (capy_page_render_for_runtime(
          (const char *)g_app.navigation.body, g_app.navigation.body_len,
          g_app.css, g_app.css_len, g_app.navigation.current_url, viewport,
          g_app.page) != CAPY_PAGE_OK)
    return -1;

  if (browser_app_ensure_arenas() == 0) {
    browser_app_parse_css(page_width, page_height);
    browser_rt_set_style_ctx(g_app.style_sheet, g_app.style_tree);
  }
  (void)browser_rt_start_page(g_app.page, g_app.resources, &g_app.fetch,
                              &g_app.http_response,
                              g_app.navigation.current_url, g_app.page_secure,
                              g_app.compatibility_mode, browser_app_now(),
                              page_width, page_height, g_app.pending_redirect,
                              sizeof(g_app.pending_redirect));
  if (!g_app.compatibility_mode && !browser_rt_is_active() && browser_frames_count() > 1u)
    (void)browser_frames_fetch_with_cb(app_iframe_fetch_cb, NULL);

  g_app.display_list = &g_app.page->display_list;
  browser_app_rebuild_dl_px(page_width, page_height);
  g_app.scroll_y = 0;
  app_update_scroll_bounds(page_height);
  browser_media_reset(g_app.display_list, &g_app.page->dom,
                      g_app.compatibility_mode);

  if (!browser_pages_is_internal(g_app.navigation.current_url)) {
    char title[BROWSER_HISTORY_TITLE_MAX];
    size_t tlen = capy_dom_get_title(&g_app.page->dom, title, sizeof(title));
    title[tlen < sizeof(title) ? tlen : sizeof(title) - 1u] = '\0';
    if (browser_history_record(&g_app.history, (int64_t)browser_app_now(),
                               title, g_app.navigation.current_url))
      (void)browser_history_save_disk(&g_app.history);
  }

  if (g_app.compatibility_mode) {
    browser_app_diagnostic(
        g_app.navigation.document_truncated
            ? "Modo compatibilidade: conteudo parcial carregado."
            : "Modo compatibilidade: pagina grande simplificada.");
  }
  return 0;
}

static void app_fill(uint32_t *pixels, uint32_t width, uint32_t height,
                     uint32_t color) {
  size_t i;
  for (i = 0u; i < (size_t)width * height; ++i) pixels[i] = color;
}

int browser_app_present(int window, uint32_t *pixels, uint32_t width,
                        uint32_t height) {
  struct capygfx_toolbar_layout layout;
  struct capyos_browser_pixel_stats stats;
  struct capyos_browser_interactive_opts iopts;
  unsigned int attempt;

  capygfx_toolbar_compute_layout_ex(&g_app.toolbar, width, height, &layout);
  app_fill(pixels, width, height, 0xFFFFFFFFu);

  iopts.resolve_canvas = browser_rt_resolve_canvas;
  iopts.canvas_ctx = NULL;
  iopts.focused_input_dom_node = g_app.forms.focused_dom_node;
  iopts.focused_input_text = g_app.forms.text;
  iopts.focused_input_len = g_app.forms.len;
  iopts.focused_input_cursor = g_app.forms.cursor;

  if (g_app.have_dl_px && g_app.page && g_app.dl_px && layout.page_height > 0u) {
    struct browser_render_px_opts ropts;
    for (size_t z = 0u; z < sizeof(ropts); ++z) ((uint8_t *)&ropts)[z] = 0u;
    ropts.resolve_image = browser_media_resolve_image; ropts.image_ctx = &g_app.page_secure;
    ropts.resolve_video = browser_media_resolve_video; ropts.resolve_canvas = browser_rt_resolve_canvas;
    ropts.resolve_iframe = browser_frames_resolve_render;
    ropts.focused_input_dom_node = g_app.forms.focused_dom_node;
    ropts.focused_input_text = g_app.forms.text; ropts.focused_input_len = g_app.forms.len;
    ropts.focused_input_cursor = g_app.forms.cursor; ropts.scrollbar_hovered = g_app.scrollbar_hover;
    (void)browser_forms_selection_range(&g_app.forms, &ropts.focused_sel_start, &ropts.focused_sel_end);
    browser_media_get_video_stats(&ropts.video_muted, &ropts.video_elapsed_sec, &ropts.video_duration_sec);
    if (browser_render_px(&g_app.page->dom, g_app.dl_px, pixels + (size_t)layout.page_y * width,
                          width, layout.page_height, g_app.scroll_y, &ropts) != 0)
      g_app.have_dl_px = 0;
  } else if (g_app.display_list && layout.page_height > 0u) {
    if (capyos_browser_render_pixels_ex(
            g_app.display_list, pixels + (size_t)layout.page_y * width, width,
            layout.page_height, &g_app.pixel_opts, &iopts, 0, g_app.scroll_y,
            &stats) != 0) {
      g_app.display_list = NULL;
      g_app.navigation.state = BROWSER_NAVIGATION_RENDER_ERROR;
      browser_app_diagnostic(
          "Falha ao desenhar este site; browser mantido aberto.");
      app_fill(pixels, width, height, 0xFFFFFFFFu);
    }
  }

  capygfx_toolbar_sync_navigation(&g_app.toolbar, &g_app.navigation);
  g_app.toolbar.is_bookmarked = browser_history_is_bookmarked(
      &g_app.history, g_app.navigation.current_url);
  g_app.toolbar.trackers_blocked =
      g_app.fetch.privacy.trackers_blocked + g_app.fetch.privacy.params_stripped;
  g_app.toolbar.csp_blocked = g_app.fetch.privacy.csp_blocked;
  g_app.toolbar.downloads_count = (uint32_t)g_app.downloads.count;
  g_app.toolbar.private_mode = g_app.history.private_mode;

  if (capygfx_toolbar_draw(&g_app.toolbar, pixels, width, height) != 0) {
    browser_app_diagnostic("Falha interna ao desenhar a barra do navegador.");
    return -1;
  }
  if (g_app.menu_open && layout.desktop_mode) {
    browser_menu_draw(pixels, width, height, layout.menu.x + layout.menu.width,
                      layout.menu.y + layout.menu.height + 4u,
                      g_app.history.private_mode, g_app.menu_hover);
  }
  for (attempt = 0u; attempt < APP_GFX_RETRY_MAX; ++attempt) {
    if (capy_surface_blit(window, pixels, width, height, 0u, 0u) == 0) break;
    capy_sleep(1u + attempt);
  }
  if (attempt == APP_GFX_RETRY_MAX) {
    browser_app_diagnostic(
        "Falha temporaria ao atualizar a superficie da janela.");
    return -1;
  }
  for (attempt = 0u; attempt < APP_GFX_RETRY_MAX; ++attempt) {
    if (capy_window_present(window) == 0) return 0;
    capy_sleep(1u + attempt);
  }
  browser_app_diagnostic("Falha temporaria ao apresentar a janela.");
  return -1;
}

static int app_prepare_target_url(const char *raw_target, char *out,
                                  size_t out_cap) {
  char resolved[BROWSER_NAVIGATION_URL_MAX];
  int stripped;
  if (!raw_target || !out || out_cap == 0u) return -1;
  if (browser_navigation_omnibox_resolve(raw_target, resolved,
                                         sizeof(resolved)) < 0)
    return -1;
  if (browser_pages_is_internal(resolved)) {
    browser_app_copy_str(out, out_cap, resolved);
    return 0;
  }
  stripped = http_privacy_strip_tracking_params(resolved, out, out_cap);
  if (stripped < 0) {
    browser_app_copy_str(out, out_cap, resolved);
    return 0;
  }
  if (stripped > 0) g_app.fetch.privacy.params_stripped += (uint32_t)stripped;
  return 0;
}

static int app_load_internal_page(const char *url, uint32_t width,
                                  uint32_t page_height) {
  struct browser_navigation_response resp;
  size_t i;
  if (app_fetch_navigation(NULL, url, 0, &resp) != 0) return -1;
  browser_app_copy_str(g_app.navigation.current_url,
                       sizeof(g_app.navigation.current_url), url);
  g_app.navigation.body = resp.body;
  g_app.navigation.body_len = resp.body_len;
  browser_app_copy_str(g_app.navigation.content_type,
                       sizeof(g_app.navigation.content_type), "text/html");
  g_app.navigation.document_truncated = 0;
  g_app.navigation.last_http_status = 200;
  g_app.navigation.state = BROWSER_NAVIGATION_READY;
  g_app.navigation.document_generation++;
  if (g_app.navigation.history_count == 0u ||
      !browser_app_equal(g_app.navigation.history[g_app.navigation.history_index],
                         url)) {
    if (g_app.navigation.history_count > 0u)
      g_app.navigation.history_count = g_app.navigation.history_index + 1u;
    if (g_app.navigation.history_count == BROWSER_NAVIGATION_HISTORY_MAX) {
      for (i = 1u; i < g_app.navigation.history_count; ++i)
        browser_app_copy_str(g_app.navigation.history[i - 1u],
                             sizeof(g_app.navigation.history[0]),
                             g_app.navigation.history[i]);
      g_app.navigation.history_count--;
    }
    browser_app_copy_str(
        g_app.navigation.history[g_app.navigation.history_count],
        sizeof(g_app.navigation.history[0]), url);
    g_app.navigation.history_index = g_app.navigation.history_count;
    g_app.navigation.history_count++;
  }
  return browser_app_build_page(width, page_height);
}

int browser_app_do_navigation(enum capygfx_toolbar_action action,
                              const char *target, int window, uint32_t *pixels,
                              uint32_t width, uint32_t height) {
  int rc = -1;
  struct capygfx_toolbar_layout layout;
  char clean_url[BROWSER_NAVIGATION_URL_MAX];

  g_app.menu_open = 0;
  g_app.toolbar.address_focused = 0;
  g_app.toolbar.select_all = 0;
  g_app.toolbar.security_popover_open = 0;
  g_app.toolbar.status_pinned = 0;
  g_app.navigation.state = BROWSER_NAVIGATION_LOADING;
  capygfx_toolbar_set_detail(&g_app.toolbar, "Carregando pagina...");
  if (browser_app_present(window, pixels, width, height) != 0) return -1;
  capy_yield();
  capygfx_toolbar_compute_layout_ex(&g_app.toolbar, width, height, &layout);

  if (action == CAPYGFX_TOOLBAR_ACTION_GO) {
    if (app_prepare_target_url(target, clean_url, sizeof(clean_url)) != 0) {
      g_app.navigation.state = BROWSER_NAVIGATION_INVALID_URL;
      browser_app_diagnostic(app_navigation_diagnostic());
      return browser_app_present(window, pixels, width, height);
    }
    if (browser_pages_is_internal(clean_url)) {
      rc = app_load_internal_page(clean_url, width, layout.page_height);
      if (rc == 0) {
        (void)capygfx_toolbar_set_address(&g_app.toolbar, clean_url);
        capygfx_toolbar_set_detail(&g_app.toolbar, "Pronto: pagina interna");
      } else {
        g_app.navigation.state = BROWSER_NAVIGATION_RENDER_ERROR;
        browser_app_diagnostic(app_navigation_diagnostic());
      }
      return browser_app_present(window, pixels, width, height);
    }
    if (!browser_pages_is_internal(clean_url))
      browser_media_dbg_log("[nav-begin]", 0, 0, clean_url);
    rc = browser_navigation_navigate(&g_app.navigation, clean_url,
                                     app_fetch_navigation, NULL);
    if (!browser_pages_is_internal(clean_url))
      browser_media_dbg_log("[nav-fetch]", g_app.navigation.last_http_status, rc, clean_url);
  } else if (action == CAPYGFX_TOOLBAR_ACTION_BACK) {
    rc = browser_navigation_back(&g_app.navigation, app_fetch_navigation, NULL);
  } else if (action == CAPYGFX_TOOLBAR_ACTION_FORWARD) {
    rc = browser_navigation_forward(&g_app.navigation, app_fetch_navigation,
                                    NULL);
  } else if (action == CAPYGFX_TOOLBAR_ACTION_RELOAD) {
    if (browser_pages_is_internal(g_app.navigation.current_url)) {
      rc = app_load_internal_page(g_app.navigation.current_url, width,
                                  layout.page_height);
      if (rc == 0)
        capygfx_toolbar_set_detail(&g_app.toolbar, "Pronto: pagina interna");
      return browser_app_present(window, pixels, width, height);
    }
    rc = browser_navigation_reload(&g_app.navigation, app_fetch_navigation,
                                   NULL);
  }

  if (rc == 0 &&
      browser_downloads_should_download(g_app.navigation.content_type,
                                        g_app.fetch.last_content_disposition)) {
    size_t dl_idx = 0u;
    if (browser_downloads_save_buffer(&g_app.downloads,
                                      g_app.navigation.current_url,
                                      g_app.fetch.last_content_disposition,
                                      g_app.navigation.body,
                                      g_app.navigation.body_len, &dl_idx) == 0) {
      capygfx_toolbar_set_detail(&g_app.toolbar,
                                 "Download salvo em /home/admin/Downloads/");
      (void)app_load_internal_page("capy://downloads", width,
                                   layout.page_height);
    } else {
      browser_app_diagnostic(
          "Falha ao salvar download em /home/admin/Downloads/.");
    }
    return browser_app_present(window, pixels, width, height);
  }

  if (rc == 0 && !app_document_type_allowed(g_app.navigation.content_type)) {
    g_app.navigation.state = BROWSER_NAVIGATION_UNSUPPORTED_CONTENT;
    g_app.display_list = NULL;
  } else if (rc == 0 && browser_app_build_page(width, layout.page_height) != 0) {
    g_app.navigation.state = BROWSER_NAVIGATION_RENDER_ERROR;
    g_app.display_list = NULL;
  }
  if (!browser_pages_is_internal(g_app.navigation.current_url)) {
    char dbg[192], num[24]; size_t p = 0u, k;
    const char *lbls[4] = {"[nav] st=", " len=", " nodes=", " rc="};
    size_t vals[4];
    vals[0] = (size_t)(g_app.navigation.last_http_status > 0 ? g_app.navigation.last_http_status : 0);
    vals[1] = g_app.navigation.body_len;
    vals[2] = g_app.page ? g_app.page->dom.node_count : 0u;
    vals[3] = (rc == 0) ? 0u : 1u;
    for (int f = 0; f < 4; ++f) {
      int nlen = 0; size_t v = vals[f];
      for (k = 0u; lbls[f][k] && p + 1u < sizeof(dbg); ++k) dbg[p++] = lbls[f][k];
      if (v == 0u) num[nlen++] = '0';
      else while (v > 0u && nlen < 20) { num[nlen++] = (char)('0' + (v % 10u)); v /= 10u; }
      while (nlen > 0 && p + 1u < sizeof(dbg)) dbg[p++] = num[--nlen];
    }
    for (k = 0u; k < 5u && p + 1u < sizeof(dbg); ++k) dbg[p++] = " url="[k];
    for (k = 0u; g_app.navigation.current_url[k] && g_app.navigation.current_url[k] != '?' &&
                 g_app.navigation.current_url[k] != '#' && p + 2u < sizeof(dbg); ++k)
      dbg[p++] = g_app.navigation.current_url[k];
    dbg[p++] = '\n';
    capy_write(1, dbg, p);
    if (rc != 0 || g_app.navigation.state != BROWSER_NAVIGATION_READY)
      browser_media_dbg_log("[nav-fail]", g_app.navigation.last_http_status,
                            g_app.navigation.last_fetch_error, g_app.navigation.current_url);
  }

  /* Follow bounded <meta http-equiv="refresh"> or JS location redirect. */
  if (rc == 0 && g_app.navigation.state == BROWSER_NAVIGATION_READY &&
      g_app.pending_redirect[0] != '\0' &&
      !browser_app_equal(g_app.pending_redirect, g_app.navigation.current_url) &&
      g_app.soft_redirects < APP_SOFT_REDIRECT_MAX) {
    char next_redir[BROWSER_NAVIGATION_URL_MAX];
    browser_app_copy_str(next_redir, sizeof(next_redir), g_app.pending_redirect);
    g_app.pending_redirect[0] = '\0';
    g_app.soft_redirects++;
    return browser_app_do_navigation(CAPYGFX_TOOLBAR_ACTION_GO, next_redir,
                                     window, pixels, width, height);
  }
  g_app.soft_redirects = 0u;

  if (rc != 0 || g_app.navigation.state != BROWSER_NAVIGATION_READY) {
    /* Never display a stale previous page as newly loaded after failure. */
    g_app.display_list = NULL; g_app.have_dl_px = 0;
    g_app.toolbar.status_pinned = 1;
    browser_rt_reset();
    if (g_app.navigation.state == BROWSER_NAVIGATION_FETCH_ERROR &&
        g_app.navigation.last_fetch_error != 0)
      app_diagnostic_net(g_app.navigation.last_fetch_error);
    else
      browser_app_diagnostic(app_navigation_diagnostic());
  } else {
    char ttitle[BROWSER_HISTORY_TITLE_MAX];
    size_t tl = g_app.page ? capy_dom_get_title(&g_app.page->dom, ttitle, sizeof(ttitle)) : 0u;
    ttitle[tl < sizeof(ttitle) ? tl : sizeof(ttitle) - 1u] = '\0';
    capygfx_toolbar_tab_update(&g_app.toolbar, g_app.toolbar.active_tab,
                               g_app.navigation.current_url,
                               ttitle[0] ? ttitle : g_app.navigation.current_url,
                               g_app.scroll_y, app_page_secure(), 0);
    if (!g_app.compatibility_mode) {
      if (browser_rt_error_count() > 0u) {
        char err_summary[CAPYGFX_TOOLBAR_DETAIL_MAX];
        (void)browser_rt_error_summary(err_summary, sizeof(err_summary));
        capygfx_toolbar_set_detail(&g_app.toolbar, err_summary);
        g_app.toolbar.status_pinned = 1;
      } else {
        capygfx_toolbar_set_detail(&g_app.toolbar, app_page_secure() ? "Pronto: conexao HTTPS segura" : "Pronto: conexao HTTP (nao criptografada)");
        g_app.toolbar.status_pinned = 0;
      }
    }
  }
  return browser_app_present(window, pixels, width, height);
}

int capygfx_browser_run(int window, uint32_t *pixels, uint32_t width,
                        uint32_t height) {
  int running = 1;
  int smoke_rc = 0;
  int exit_rc = -1;
  int startup_rc;
  unsigned int poll_errors = 0u;
  if (window <= 0 || !pixels || width == 0u || height == 0u) return -1;
  if (browser_app_ensure_arenas() != 0) return -1;

  browser_fetch_init(&g_app.fetch);
  browser_rt_cookies_load_disk(&g_app.fetch.session.jar, browser_app_now());
  browser_media_set_mse_provider(browser_rt_get_mse_buffer);
  browser_media_set_pcm_sink(browser_app_pcm_sink, NULL);
  browser_navigation_init(&g_app.navigation);
  capygfx_toolbar_init(&g_app.toolbar);
  browser_history_init(&g_app.history, "/home/admin/.config/capybrowser");
  (void)browser_history_load_disk(&g_app.history);
  browser_downloads_init(&g_app.downloads, "/home/admin/Downloads");
  browser_forms_reset(&g_app.forms);
  browser_ime_init(&g_app.ime);
  browser_clip_init(&g_app.clipboard);
  browser_file_pick_init(&g_app.file_pick);
  browser_frames_reset(CAPYGFX_INITIAL_URL, NULL);
  browser_frames_set_fetch_cb(app_iframe_fetch_cb, NULL);
  g_app.display_list = NULL;
  g_app.menu_open = 0;
  g_app.menu_hover = -1;
  g_app.pixel_opts.cell_w = APP_CELL_W;
  g_app.pixel_opts.cell_h = APP_CELL_H;
  g_app.pixel_opts.bg = 0xFFFFFFFFu;
  g_app.pixel_opts.fg = 0xFF111111u;
  g_app.pixel_opts.link = 0xFF0B6BCBu;
  g_app.pixel_opts.resolve_image = browser_media_resolve_image;
  g_app.pixel_opts.image_ctx = &g_app.page_secure;
  g_app.pixel_opts.resolve_video = browser_media_resolve_video;
  g_app.pixel_opts.video_ctx = NULL;
  (void)capygfx_toolbar_set_address(&g_app.toolbar, CAPYGFX_INITIAL_URL);

  startup_rc =
      browser_app_run_startup(window, pixels, width, height, &smoke_rc);
  if (startup_rc < 0) goto cleanup;
  if (startup_rc > 0) { exit_rc = smoke_rc; goto cleanup; }

  capy_write(1, "[smoke] capygfx interactive ready\n", 34u);

  while (running) {
    struct capy_gfx_event event;
    int polled;
    int redraw = 0;
    while ((polled = capy_window_poll_event(window, &event)) > 0) {
      if (browser_app_handle_event(&event, window, pixels, &width, &height,
                                   &running, &redraw) != 0)
        goto cleanup;
      if (!running) break;
    }

    if (polled < 0) {
      poll_errors++;
      if (poll_errors == 1u)
        browser_app_diagnostic(
            "Fila de eventos indisponivel; tentando recuperar.");
      if (poll_errors >= APP_POLL_ERROR_MAX) goto cleanup;
      capy_sleep(5u * poll_errors);
      continue;
    }
    poll_errors = 0u;
    if (!running) break;

    if (g_app.navigation.state == BROWSER_NAVIGATION_READY &&
        browser_media_has_pending_px(g_app.display_list,
                                     g_app.have_dl_px ? g_app.dl_px : NULL)) {
      struct browser_media_env env = browser_app_media_env();
      if (browser_media_prefetch_step_px(&env, g_app.display_list,
                                         g_app.have_dl_px ? g_app.dl_px : NULL,
                                         g_app.compatibility_mode)) {
        struct capygfx_toolbar_layout tl;
        capygfx_toolbar_compute_layout_ex(&g_app.toolbar, width, height, &tl);
        browser_app_rebuild_dl_px(width, tl.page_height);
        app_update_scroll_bounds(tl.page_height);
        redraw = 1;
      }
    }
    redraw |= browser_media_step_playback(browser_app_now_ms());
    if (g_app.navigation.state == BROWSER_NAVIGATION_READY) {
      struct capygfx_toolbar_layout atl;
      capygfx_toolbar_compute_layout_ex(&g_app.toolbar, width, height, &atl);
      redraw |= browser_app_sample_animations(width, atl.page_height,
                                              browser_app_now_ms());
    }

    if (g_app.navigation.state == BROWSER_NAVIGATION_READY &&
        browser_rt_is_active()) {
      char js_redir[BROWSER_NAVIGATION_URL_MAX];
      (void)browser_rt_step_scheduler(16u, browser_app_now_ms());
      int trc = browser_rt_tick(g_app.page, g_app.navigation.current_url,
                                width, browser_app_now_ms(), js_redir,
                                sizeof(js_redir));
      if (trc == 2 && js_redir[0]) {
        if (browser_app_do_navigation(CAPYGFX_TOOLBAR_ACTION_GO, js_redir,
                                      window, pixels, width, height) != 0)
          goto cleanup;
        redraw = 0;
      } else if (trc == 1) {
        struct capygfx_toolbar_layout tl;
        capygfx_toolbar_compute_layout_ex(&g_app.toolbar, width, height, &tl);
        g_app.display_list = &g_app.page->display_list;
        browser_app_rebuild_dl_px(width, tl.page_height);
        if (browser_rt_take_media_dirty()) browser_media_rescan_px();
        redraw = 1;
      }
    }

    if (redraw && browser_app_present(window, pixels, width, height) != 0)
      goto cleanup;
    capy_sleep(browser_rt_is_active() ? 3u : 5u);
  }
  exit_rc = 0;
cleanup:
  browser_app_pcm_close();
  browser_rt_reset();
  browser_fetch_destroy(&g_app.fetch);
  return exit_rc;
}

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
#include "browser_youtube.h"
#include "net/http_privacy.h"

#ifdef CAPYOS_HAVE_CAPYCODECS_IMAGE
#include "browser_image.h"
#endif

#define APP_PAGE_BYTES_MAX (8u * 1024u * 1024u)
#define APP_PAGE_TICKS_MAX 6000L
#define APP_GFX_RETRY_MAX 4u
#define APP_POLL_ERROR_MAX 8u
#define APP_SOFT_REDIRECT_MAX 4u

/* All large state lives in .bss, never on the 64 KiB ring-3 task stack. */
struct browser_app_state g_app;
static struct browser_youtube_video g_yt_video;
static struct browser_youtube_video g_yt_alt;
static struct browser_youtube_item g_yt_items[12];
static char g_yt_html[65536];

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

static void app_extract_yt_query(const char *url, char *out, size_t cap) {
  size_t i = 0u, pos = 0u;
  if (!out || cap == 0u) return;
  out[0] = '\0';
  if (!url) return;
  while (url[i]) {
    if ((i == 0u || url[i - 1u] == '?' || url[i - 1u] == '&') &&
        app_prefix_ci(url + i, "search_query=")) {
      i += 13u;
      while (url[i] && url[i] != '&' && url[i] != '#' && pos + 1u < cap) {
        if (url[i] == '+') {
          out[pos++] = ' ';
          i++;
        } else if (url[i] == '%' && url[i + 1u] && url[i + 2u]) {
          int hi = (url[i + 1u] >= '0' && url[i + 1u] <= '9')
                       ? (url[i + 1u] - '0')
                       : ((app_lower(url[i + 1u]) >= 'a' &&
                           app_lower(url[i + 1u]) <= 'f')
                              ? (app_lower(url[i + 1u]) - 'a' + 10)
                              : -1);
          int lo = (url[i + 2u] >= '0' && url[i + 2u] <= '9')
                       ? (url[i + 2u] - '0')
                       : ((app_lower(url[i + 2u]) >= 'a' &&
                           app_lower(url[i + 2u]) <= 'f')
                              ? (app_lower(url[i + 2u]) - 'a' + 10)
                              : -1);
          if (hi >= 0 && lo >= 0) {
            out[pos++] = (char)((hi << 4) | lo);
            i += 3u;
          } else {
            out[pos++] = url[i++];
          }
        } else {
          out[pos++] = url[i++];
        }
      }
      break;
    }
    i++;
  }
  out[pos] = '\0';
}

static void app_transform_youtube_document(
    const char *url, struct browser_navigation_response *out) {
  char vid[16];
  size_t yt_len = 0u, i;
  if (!url || !out || !browser_youtube_is_url(url)) return;

  if (browser_youtube_extract_video_id(url, vid, sizeof(vid))) {
    size_t rel_count = 0u;
    int got = (browser_youtube_parse_player_json(
                   (const char *)g_app.document, out->body_len, &g_yt_video) ==
               0);
    if (!got || (!g_yt_video.has_direct_mp4 && !g_yt_video.has_storyboard)) {
      static struct browser_youtube_innertube_req it_req;
      char api_key[96];
      static const enum browser_youtube_client k_clients[2] = {
          BROWSER_YT_CLIENT_ANDROID, BROWSER_YT_CLIENT_IOS};
      int ci;
      api_key[0] = '\0';
      (void)browser_youtube_extract_api_key((const char *)g_app.document,
                                            out->body_len, api_key,
                                            sizeof(api_key));
      for (ci = 0; ci < 2; ++ci) {
        struct browser_fetch_header hdrs[2];
        if (browser_youtube_build_innertube_request_ex(
                vid, api_key, k_clients[ci], &it_req) != 0)
          continue;
        hdrs[0].name = "X-YouTube-Client-Name";
        hdrs[0].value = it_req.client_name_hdr;
        hdrs[1].name = "X-YouTube-Client-Version";
        hdrs[1].value = it_req.client_version_hdr;
        if (browser_fetch_post_ex(
                &g_app.fetch, it_req.url, "application/json",
                (const uint8_t *)it_req.body, browser_app_len(it_req.body),
                hdrs, 2, it_req.user_agent, &g_app.http_response,
                browser_app_now()) >= 0 &&
            g_app.http_response.status_code >= 200 &&
            g_app.http_response.status_code < 300 &&
            g_app.http_response.body && g_app.http_response.body_len > 0u) {
          if (browser_youtube_parse_player_json(
                  (const char *)g_app.http_response.body,
                  g_app.http_response.body_len, &g_yt_alt) == 0 &&
              (!got || g_yt_alt.has_direct_mp4 ||
               (!g_yt_video.has_storyboard && g_yt_alt.has_storyboard))) {
            g_yt_video = g_yt_alt;
            got = 1;
            if (g_yt_video.has_direct_mp4) break;
          }
        }
      }
    }
    if (!got) {
      size_t j;
      uint8_t *p = (uint8_t *)&g_yt_video;
      for (j = 0u; j < sizeof(g_yt_video); ++j) p[j] = 0u;
      browser_app_copy_str(g_yt_video.video_id, sizeof(g_yt_video.video_id),
                           vid);
      browser_app_copy_str(g_yt_video.title, sizeof(g_yt_video.title),
                           "Video YouTube");
    }
    (void)browser_youtube_parse_search_html((const char *)g_app.document,
                                            out->body_len, g_yt_items, 12u,
                                            &rel_count);
    yt_len = browser_youtube_render_watch_html(
        &g_yt_video, g_yt_items, rel_count, g_yt_html, sizeof(g_yt_html));
  } else {
    size_t item_count = 0u;
    if (browser_youtube_parse_search_html((const char *)g_app.document,
                                          out->body_len, g_yt_items, 12u,
                                          &item_count) == 0 &&
        item_count > 0u) {
      char query[128];
      app_extract_yt_query(url, query, sizeof(query));
      yt_len = browser_youtube_render_feed_html(
          query, g_yt_items, item_count, g_yt_html, sizeof(g_yt_html));
    }
  }

  if (yt_len > 0u && yt_len <= sizeof(g_app.document)) {
    for (i = 0u; i < yt_len; ++i) g_app.document[i] = (uint8_t)g_yt_html[i];
    out->body = g_app.document;
    out->body_len = yt_len;
    out->content_type = "text/html";
    out->truncated = 0;
  }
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
    }
    len = browser_pages_render(url, &g_app.history, &g_app.downloads,
                               &g_app.fetch.privacy, g_app.history.private_mode,
                               (char *)g_app.document, sizeof(g_app.document));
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

  if (out->status_code >= 200 && out->status_code < 300) {
    size_t i;
    browser_fetch_set_document_context(&g_app.fetch, wire_url,
                                       &g_app.http_response);
    if (out->body_len > sizeof(g_app.document)) {
      out->truncated = 1;
      return 0;
    }
    for (i = 0u; i < out->body_len; ++i) g_app.document[i] = out->body[i];
    out->body = g_app.document;
    app_transform_youtube_document(wire_url, out);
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
  size_t i, room = sizeof(g_app.css) - g_app.css_len;
  int complete = 1;
  if (!bytes && len != 0u) return 0;
  if (room == 0u) return len == 0u;
  if (len + 1u > room) {
    len = room > 1u ? room - 1u : 0u;
    complete = 0;
  }
  for (i = 0u; i < len; ++i) g_app.css[g_app.css_len++] = (char)bytes[i];
  if (g_app.css_len < sizeof(g_app.css)) g_app.css[g_app.css_len++] = '\n';
  return complete;
}

static void app_update_scroll_bounds(uint32_t page_height) {
  if (g_app.have_dl_px) {
    g_app.max_scroll_y = g_app.dl_px.content_height - (int32_t)page_height;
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
  return before != g_app.scroll_y;
}

int browser_app_build_page(uint32_t page_width, uint32_t page_height) {
  long viewport = (long)(page_width / APP_CELL_W);
  if (!g_app.navigation.body || viewport < 1) return -1;
  page_budget_init(&g_app.budget, APP_PAGE_BYTES_MAX, APP_PAGE_TICKS_MAX,
                   browser_app_now());
  if (!page_budget_add_bytes(&g_app.budget, g_app.navigation.body_len))
    return -1;
  capy_yield();

  browser_forms_reset(&g_app.forms);
  browser_rt_reset();
  g_app.pending_redirect[0] = '\0';

  if (capy_page_render((const char *)g_app.navigation.body,
                       g_app.navigation.body_len, NULL, 0u,
                       g_app.navigation.current_url, viewport,
                       &g_app.page) != CAPY_PAGE_OK)
    return -1;
  if (browser_resources_discover(&g_app.page.dom, g_app.navigation.current_url,
                                 &g_app.resources) != 0)
    return -1;
  capy_yield();

  g_app.css_len = 0u;
  g_app.page_secure = app_page_secure();
  g_app.compatibility_mode =
      (g_app.navigation.document_truncated || g_app.page.dom.truncated) ? 1 : 0;
  if (!app_css_append((const uint8_t *)g_app.resources.inline_css,
                      g_app.resources.inline_css_len))
    g_app.resources.truncated = 1;
  {
    struct browser_media_env env = browser_app_media_env();
    browser_media_fetch_css(&env, &g_app.resources, g_app.css,
                            sizeof(g_app.css), &g_app.css_len,
                            g_app.compatibility_mode);
  }
  capy_yield();

  if (capy_page_render((const char *)g_app.navigation.body,
                       g_app.navigation.body_len, g_app.css, g_app.css_len,
                       g_app.navigation.current_url, viewport,
                       &g_app.page) != CAPY_PAGE_OK)
    return -1;

  (void)browser_rt_start_page(&g_app.page, &g_app.resources, &g_app.fetch,
                              &g_app.http_response,
                              g_app.navigation.current_url, g_app.page_secure,
                              g_app.compatibility_mode, browser_app_now(),
                              page_width, page_height, g_app.pending_redirect,
                              sizeof(g_app.pending_redirect));

  g_app.display_list = &g_app.page.display_list;
  browser_app_rebuild_dl_px(page_width, page_height);
  g_app.scroll_y = 0;
  app_update_scroll_bounds(page_height);
  browser_media_reset(g_app.display_list, &g_app.page.dom,
                      g_app.compatibility_mode);

  if (!browser_pages_is_internal(g_app.navigation.current_url)) {
    char title[BROWSER_HISTORY_TITLE_MAX];
    size_t tlen = capy_dom_get_title(&g_app.page.dom, title, sizeof(title));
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

  capygfx_toolbar_compute_layout(width, height, &layout);
  app_fill(pixels, width, height, 0xFFFFFFFFu);

  iopts.resolve_canvas = browser_rt_resolve_canvas;
  iopts.canvas_ctx = NULL;
  iopts.focused_input_dom_node = g_app.forms.focused_dom_node;
  iopts.focused_input_text = g_app.forms.text;
  iopts.focused_input_len = g_app.forms.len;
  iopts.focused_input_cursor = g_app.forms.cursor;

  if (g_app.have_dl_px && layout.page_height > 0u) {
    struct browser_render_px_opts ropts;
    ropts.resolve_image = browser_media_resolve_image;
    ropts.image_ctx = &g_app.page_secure;
    ropts.resolve_video = browser_media_resolve_video;
    ropts.video_ctx = NULL;
    ropts.resolve_canvas = browser_rt_resolve_canvas;
    ropts.canvas_ctx = NULL;
    ropts.focused_input_dom_node = g_app.forms.focused_dom_node;
    ropts.focused_input_text = g_app.forms.text;
    ropts.focused_input_len = g_app.forms.len;
    ropts.focused_input_cursor = g_app.forms.cursor;
    browser_media_get_video_stats(&ropts.video_muted, &ropts.video_elapsed_sec,
                                  &ropts.video_duration_sec);
    if (browser_render_px(&g_app.page.dom, &g_app.dl_px,
                          pixels + (size_t)layout.page_y * width, width,
                          layout.page_height, g_app.scroll_y, &ropts) != 0) {
      g_app.have_dl_px = 0;
    }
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
  char unwrapped[BROWSER_NAVIGATION_URL_MAX];
  char resolved[BROWSER_NAVIGATION_URL_MAX];
  const char *src = raw_target;
  int stripped;
  if (!raw_target || !out || out_cap == 0u) return -1;
  if (browser_pages_unwrap_google_redirect(raw_target, unwrapped,
                                           sizeof(unwrapped))) {
    src = unwrapped;
    g_app.fetch.privacy.trackers_blocked++;
  }
  if (browser_navigation_omnibox_resolve(src, resolved, sizeof(resolved)) < 0)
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
  g_app.navigation.state = BROWSER_NAVIGATION_LOADING;
  capygfx_toolbar_set_detail(&g_app.toolbar, "Carregando pagina...");
  if (browser_app_present(window, pixels, width, height) != 0) return -1;
  capy_yield();
  capygfx_toolbar_compute_layout(width, height, &layout);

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
        capygfx_toolbar_set_detail(
            &g_app.toolbar, "Pronto: recursos externos em modo seguro");
      } else {
        g_app.navigation.state = BROWSER_NAVIGATION_RENDER_ERROR;
        browser_app_diagnostic(app_navigation_diagnostic());
      }
      return browser_app_present(window, pixels, width, height);
    }
    rc = browser_navigation_navigate(&g_app.navigation, clean_url,
                                     app_fetch_navigation, NULL);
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
        capygfx_toolbar_set_detail(
            &g_app.toolbar, "Pronto: recursos externos em modo seguro");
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
    if (g_app.navigation.state == BROWSER_NAVIGATION_FETCH_ERROR &&
        g_app.navigation.last_fetch_error != 0)
      app_diagnostic_net(g_app.navigation.last_fetch_error);
    else
      browser_app_diagnostic(app_navigation_diagnostic());
  } else if (!g_app.compatibility_mode) {
    capygfx_toolbar_set_detail(&g_app.toolbar,
                               "Pronto: recursos externos em modo seguro");
  }
  return browser_app_present(window, pixels, width, height);
}

int capygfx_browser_run(int window, uint32_t *pixels, uint32_t width,
                        uint32_t height) {
  int running = 1;
  int smoke_rc = 0;
  int startup_rc;
  unsigned int poll_errors = 0u;
  if (window <= 0 || !pixels || width == 0u || height == 0u) return -1;

  browser_fetch_init(&g_app.fetch);
  browser_navigation_init(&g_app.navigation);
  capygfx_toolbar_init(&g_app.toolbar);
  browser_history_init(&g_app.history, "/home/admin/.config/capybrowser");
  (void)browser_history_load_disk(&g_app.history);
  browser_downloads_init(&g_app.downloads, "/home/admin/Downloads");
  browser_forms_reset(&g_app.forms);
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
  if (startup_rc < 0) return -1;
  if (startup_rc > 0) return smoke_rc;

  capy_write(1, "[smoke] capygfx interactive ready\n", 34u);

  while (running) {
    struct capy_gfx_event event;
    int polled;
    int redraw = 0;
    while ((polled = capy_window_poll_event(window, &event)) > 0) {
      if (browser_app_handle_event(&event, window, pixels, &width, &height,
                                   &running, &redraw) != 0)
        return -1;
      if (!running) break;
    }

    if (polled < 0) {
      poll_errors++;
      if (poll_errors == 1u)
        browser_app_diagnostic(
            "Fila de eventos indisponivel; tentando recuperar.");
      if (poll_errors >= APP_POLL_ERROR_MAX) return -1;
      capy_sleep(5u * poll_errors);
      continue;
    }
    poll_errors = 0u;
    if (!running) break;

    if (g_app.navigation.state == BROWSER_NAVIGATION_READY &&
        browser_media_has_pending(g_app.display_list)) {
      struct browser_media_env env = browser_app_media_env();
      redraw |= browser_media_prefetch_step(&env, g_app.display_list,
                                            g_app.compatibility_mode);
    }
    redraw |= browser_media_step_playback(browser_app_now_ms());

    if (g_app.navigation.state == BROWSER_NAVIGATION_READY &&
        browser_rt_is_active()) {
      char js_redir[BROWSER_NAVIGATION_URL_MAX];
      int trc = browser_rt_tick(&g_app.page, g_app.navigation.current_url,
                                width, browser_app_now_ms(), js_redir,
                                sizeof(js_redir));
      if (trc == 2 && js_redir[0]) {
        if (browser_app_do_navigation(CAPYGFX_TOOLBAR_ACTION_GO, js_redir,
                                      window, pixels, width, height) != 0)
          return -1;
        redraw = 0;
      } else if (trc == 1) {
        struct capygfx_toolbar_layout tl;
        capygfx_toolbar_compute_layout(width, height, &tl);
        g_app.display_list = &g_app.page.display_list;
        browser_app_rebuild_dl_px(width, tl.page_height);
        redraw = 1;
      }
    }

    if (redraw && browser_app_present(window, pixels, width, height) != 0)
      return -1;
    capy_sleep(browser_rt_is_active() ? 3u : 5u);
  }
  return 0;
}

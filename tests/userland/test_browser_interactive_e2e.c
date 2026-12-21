/*
 * tests/userland/test_browser_interactive_e2e.c — End-to-end host verification
 * of Navegador Capy interactive features:
 *   1. Internal start page + configurable search form click/typing/Enter submit
 *   2. Generic relative/absolute redirect resolution & tracking param stripping
 *   3. capy://games HTML5 <canvas> + CapyJS live game execution, pixel output,
 *      keyboard control, timer/rAF advancement, and RGBA pixel rasterization
 *   4. <meta http-equiv="refresh"> and JS location.href redirect handling
 *   5. HTML5 <video>/<source> display list emission and anti-CSRF capy:// guard
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "browser_app_runtime.h"
#include "browser_downloads.h"
#include "browser_fetch.h"
#include "browser_history.h"
#include "browser_navigation.h"
#include "browser_pages.h"
#include "browser_render_pixel.h"
#include "browser_resources.h"
#include "browser_ui_forms.h"
#include "drivers/input/keyboard_layout.h"
#include "net/http_privacy.h"
#include "page_render.h"

/* Host stub for offline E2E test (no live sockets required). */
struct capy_http_header;
struct capy_http_response;
int capy_http_get_with_headers(const char *url,
                               const struct capy_http_header *req_headers,
                               int req_header_count, uint8_t *body_buf,
                               size_t body_buf_cap,
                               struct capy_http_response *out) {
  (void)url;
  (void)req_headers;
  (void)req_header_count;
  (void)body_buf;
  (void)body_buf_cap;
  (void)out;
  return -1;
}

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond, msg)                                                       \
  do {                                                                         \
    g_checks++;                                                                \
    if (!(cond)) {                                                             \
      fprintf(stderr, "FAIL: %s (line %d)\n", (msg), __LINE__);                \
      g_failures++;                                                            \
    }                                                                          \
  } while (0)

static struct capy_page g_page;
static struct browser_resources g_res;
static struct browser_fetch_ctx g_fetch;
static struct http_response g_resp;
static struct browser_history_store g_hist;
static struct browser_download_manager g_dl;
static struct browser_form_state g_forms;
static char g_html[65536];
static uint32_t g_fb[640u * 400u];

static void test_start_page_and_search_form(void) {
  size_t len;
  char url_out[512];
  char post_out[256];
  int is_post = 0;
  size_t i;
  int found_input = 0;
  int32_t in_x = 0, in_y = 0;

  browser_history_init(&g_hist, "/tmp/capy-test-hist");
  browser_downloads_init(&g_dl, "/tmp/capy-test-dl");
  browser_fetch_init(&g_fetch);
  browser_forms_reset(&g_forms);
  browser_pages_set_search_engine(NULL, NULL);

  len = browser_pages_render("capy://start", &g_hist, &g_dl,
                             &g_fetch.privacy, 0, g_html, sizeof(g_html));
  CHECK(len > 200u, "start page renders non-empty HTML");
  CHECK(capy_page_render(g_html, len, NULL, 0u, "capy://start", 80,
                         &g_page) == CAPY_PAGE_OK,
        "start page parses and lays out cleanly");

  for (i = 0u; i < g_page.display_list.node_count; ++i) {
    const struct capy_dl_node *nd = &g_page.display_list.nodes[i];
    if (nd->kind == CAPY_DL_INPUT) {
      in_x = (int32_t)(nd->x * 8 + 4);
      in_y = (int32_t)(nd->y * 16 + 4);
      found_input = 1;
      break;
    }
  }
  CHECK(found_input, "start page display list exposes search <input>");

  CHECK(browser_forms_mouse_down(&g_forms, &g_page.dom, &g_page.display_list,
                                 "capy://start", in_x, in_y, 0u, 0, 8u,
                                 16u, url_out, sizeof(url_out), post_out,
                                 sizeof(post_out), &is_post) == 1,
        "clicking <input> focuses it");

  const char *query = "capy os";
  for (i = 0u; query[i]; ++i) {
    CHECK(browser_forms_key(&g_forms, &g_page.dom, &g_page.display_list,
                            "capy://start", (uint32_t)(unsigned char)query[i],
                            url_out, sizeof(url_out), post_out, sizeof(post_out),
                            &is_post) == 1,
          "typing into search input updates buffer");
  }
  CHECK(browser_forms_key(&g_forms, &g_page.dom, &g_page.display_list,
                          "capy://start", '\n', url_out,
                          sizeof(url_out), post_out, sizeof(post_out),
                          &is_post) == 2,
        "pressing Enter submits configured search form");
  CHECK(is_post == 0, "search form submits as GET");
  CHECK(strncmp(url_out, BROWSER_PAGES_DEFAULT_SEARCH_ACTION,
                strlen(BROWSER_PAGES_DEFAULT_SEARCH_ACTION)) == 0,
        "submitted URL targets default configured search action");
  CHECK(strstr(url_out, "q=capy+os") != NULL,
        "submitted URL percent-encodes query parameter");

  /* Custom search engine configuration on capy://start. */
  browser_pages_set_search_engine("Custom Search",
                                  "https://search.example/find");
  browser_forms_reset(&g_forms);
  len = browser_pages_render("http://start.capyos/", &g_hist, &g_dl,
                             &g_fetch.privacy, 0, g_html, sizeof(g_html));
  CHECK(capy_page_render(g_html, len, NULL, 0u, "http://start.capyos/", 80,
                         &g_page) == CAPY_PAGE_OK,
        "custom search start page renders cleanly");
  CHECK(strstr(g_html, "https://search.example/find") != NULL,
        "start page renders custom search action");
  browser_pages_set_search_engine(NULL, NULL);
}

static void test_generic_redirect_resolution_and_security(void) {
  char out[512];
  char stripped[512];
  CHECK(browser_navigation_resolve_redirect(
            "https://example.com/articles/10", "../watch?v=demo123&t=42", out,
            sizeof(out)) > 0,
        "resolves generic relative redirect");
  CHECK(strcmp(out, "https://example.com/watch?v=demo123&t=42") == 0,
        "resolved generic redirect matches expected URL");
  CHECK(http_privacy_strip_tracking_params(
            "https://example.com/watch?v=demo123&utm_source=feed&fbclid=xyz&t=42",
            stripped, sizeof(stripped)) == 2,
        "strips generic tracking parameters from URL");
  CHECK(strcmp(stripped, "https://example.com/watch?v=demo123&t=42") == 0,
        "stripped URL preserves non-tracking query parameters");
  CHECK(browser_navigation_resolve_redirect("https://example.com/",
                                            "javascript:alert(1)", out,
                                            sizeof(out)) < 0,
        "blocks javascript: redirect target");
}

static void test_capy_games_canvas_e2e(void) {
  size_t len, i;
  char redir[512];
  const uint32_t *cpx = NULL;
  uint32_t cw = 0u, ch = 0u;
  uint32_t green_before = 0u, red_before = 0u, dark_before = 0u;
  uint32_t diff_pixels = 0u;
  static uint32_t snapshot[400u * 240u];
  struct capyos_browser_pixel_opts opts;
  struct capyos_browser_interactive_opts iopts;
  struct capyos_browser_pixel_stats stats;
  uint32_t non_white_fb = 0u;

  browser_rt_reset();
  len = browser_pages_render("capy://games", &g_hist, &g_dl, &g_fetch.privacy,
                             0, g_html, sizeof(g_html));
  CHECK(len > 200u, "capy://games renders non-empty HTML");
  CHECK(capy_page_render(g_html, len, NULL, 0u, "capy://games", 80, &g_page) ==
            CAPY_PAGE_OK,
        "capy://games parses and lays out cleanly");
  CHECK(browser_resources_discover(&g_page.dom, "capy://games", &g_res) == 0,
        "capy://games resources discovered");

  redir[0] = '\0';
  CHECK(browser_rt_start_page(&g_page, &g_res, &g_fetch, &g_resp, "capy://games",
                              0, 0, 100L, 640u, 400u, redir,
                              sizeof(redir)) == 0,
        "capy://games starts without redirect");
  CHECK(browser_rt_is_active(), "live CapyJS runtime stays active for game loop");

  size_t canvas_dom = CAPY_DOM_NONE;
  for (i = 0u; i < g_page.display_list.node_count; ++i) {
    if (g_page.display_list.nodes[i].kind == CAPY_DL_CANVAS) {
      canvas_dom = g_page.display_list.nodes[i].dom_node;
      break;
    }
  }
  CHECK(canvas_dom != CAPY_DOM_NONE, "display list contains CAPY_DL_CANVAS");
  CHECK(browser_rt_resolve_canvas(NULL, canvas_dom, &cpx, &cw, &ch) == 1,
        "canvas pixel buffer resolves by DOM node");
  CHECK(cw == 400u && ch == 240u && cpx != NULL,
        "canvas dimensions match 400x240");

  for (i = 0u; i < (size_t)cw * ch; ++i) {
    snapshot[i] = cpx[i];
    if (cpx[i] == 0xFF0F172Au) dark_before++;
    else if (cpx[i] == 0xFF22C55Eu || cpx[i] == 0xFF16A34Au) green_before++;
    else if (cpx[i] == 0xFFEF4444u) red_before++;
  }
  CHECK(dark_before > 50000u, "canvas background painted (#0f172a)");
  CHECK(green_before > 100u, "snake body painted (#22c55e/#16a34a)");
  CHECK(red_before > 50u, "food square painted (#ef4444)");

  /* Dispatch ArrowDown key and advance rAF frames -> snake must move! */
  CHECK(browser_rt_dispatch_key(&g_page, "capy://games", 640u, "keydown",
                                KEY_DOWN, redir, sizeof(redir)) >= 0,
        "keydown ArrowDown dispatched into CapyJS");
  for (i = 1u; i <= 6u; ++i) {
    (void)browser_rt_tick(&g_page, "capy://games", 640u, 1000u + i * 32u,
                          redir, sizeof(redir));
  }
  for (i = 0u; i < (size_t)cw * ch; ++i) {
    if (cpx[i] != snapshot[i]) diff_pixels++;
  }
  CHECK(diff_pixels > 50u,
        "snake moved on canvas after ArrowDown + requestAnimationFrame ticks");

  /* Blit full page + live canvas onto RGBA framebuffer. */
  memset(&opts, 0, sizeof(opts));
  opts.cell_w = 8u;
  opts.cell_h = 16u;
  opts.bg = 0xFFFFFFFFu;
  opts.fg = 0xFF111111u;
  opts.link = 0xFF0B6BCBu;
  memset(&iopts, 0, sizeof(iopts));
  iopts.resolve_canvas = browser_rt_resolve_canvas;
  iopts.focused_input_dom_node = CAPY_DOM_NONE;
  for (i = 0u; i < sizeof(g_fb) / sizeof(g_fb[0]); ++i) g_fb[i] = 0xFFFFFFFFu;

  CHECK(capyos_browser_render_pixels_ex(&g_page.display_list, g_fb, 640u, 400u,
                                        &opts, &iopts, 0, 0, &stats) == 0,
        "pixel renderer blits capy://games display list + live canvas");
  for (i = 0u; i < sizeof(g_fb) / sizeof(g_fb[0]); ++i) {
    if (g_fb[i] == 0xFF0F172Au || g_fb[i] == 0xFF22C55Eu) non_white_fb++;
  }
  CHECK(non_white_fb > 20000u,
        "rendered RGBA framebuffer contains live canvas game pixels");
}

static void test_meta_and_js_redirects(void) {
  char redir[512];
  const char *meta_ok =
      "<html><head><meta http-equiv=\"refresh\" "
      "content=\"0; url=https://example.com/landing\"></head><body>wait</body></html>";
  const char *meta_evil =
      "<html><head><meta http-equiv=\"refresh\" "
      "content=\"0; url=javascript:alert(1)\"></head><body>x</body></html>";
  const char *meta_ssrf =
      "<html><head><meta http-equiv=\"refresh\" "
      "content=\"0; url=https://127.0.0.1/secret\"></head><body>x</body></html>";
  const char *meta_downgrade =
      "<html><head><meta http-equiv=\"refresh\" "
      "content=\"0; url=http://example.com/plain\"></head><body>x</body></html>";
  const char *js_ok =
      "<html><body><script>location.href = 'https://example.com/next';</script></body></html>";

  browser_rt_reset();
  CHECK(capy_page_render(meta_ok, strlen(meta_ok), NULL, 0u,
                         "https://example.com/old", 80, &g_page) == CAPY_PAGE_OK,
        "meta refresh page parses");
  (void)browser_resources_discover(&g_page.dom, "https://example.com/old", &g_res);
  CHECK(browser_rt_start_page(&g_page, &g_res, &g_fetch, &g_resp,
                              "https://example.com/old", 1, 0, 100L, 640u,
                              400u, redir, sizeof(redir)) == 1,
        "valid https meta refresh triggers redirect");
  CHECK(strcmp(redir, "https://example.com/landing") == 0,
        "meta refresh resolves target URL");

  browser_rt_reset();
  CHECK(capy_page_render(meta_evil, strlen(meta_evil), NULL, 0u,
                         "https://example.com/", 80, &g_page) == CAPY_PAGE_OK,
        "evil meta refresh parses");
  (void)browser_resources_discover(&g_page.dom, "https://example.com/", &g_res);
  CHECK(browser_rt_start_page(&g_page, &g_res, &g_fetch, &g_resp,
                              "https://example.com/", 1, 0, 100L, 640u, 400u,
                              redir, sizeof(redir)) == 0,
        "javascript: meta refresh is blocked");

  browser_rt_reset();
  CHECK(capy_page_render(meta_ssrf, strlen(meta_ssrf), NULL, 0u,
                         "https://public.example/", 80, &g_page) == CAPY_PAGE_OK,
        "SSRF meta refresh parses");
  (void)browser_resources_discover(&g_page.dom, "https://public.example/", &g_res);
  CHECK(browser_rt_start_page(&g_page, &g_res, &g_fetch, &g_resp,
                              "https://public.example/", 1, 0, 100L, 640u, 400u,
                              redir, sizeof(redir)) == 0,
        "SSRF meta refresh to 127.0.0.1 is blocked");

  browser_rt_reset();
  CHECK(capy_page_render(meta_downgrade, strlen(meta_downgrade), NULL, 0u,
                         "https://example.com/", 80, &g_page) == CAPY_PAGE_OK,
        "downgrade meta refresh parses");
  (void)browser_resources_discover(&g_page.dom, "https://example.com/", &g_res);
  CHECK(browser_rt_start_page(&g_page, &g_res, &g_fetch, &g_resp,
                              "https://example.com/", 1, 0, 100L, 640u, 400u,
                              redir, sizeof(redir)) == 0,
        "HTTPS->HTTP meta refresh downgrade is blocked");

  browser_rt_reset();
  CHECK(capy_page_render(js_ok, strlen(js_ok), NULL, 0u,
                         "https://example.com/start", 80, &g_page) == CAPY_PAGE_OK,
        "JS redirect page parses");
  (void)browser_resources_discover(&g_page.dom, "https://example.com/start", &g_res);
  CHECK(browser_rt_start_page(&g_page, &g_res, &g_fetch, &g_resp,
                              "https://example.com/start", 1, 0, 100L, 640u,
                              400u, redir, sizeof(redir)) == 1,
        "JS location.href triggers redirect");
  CHECK(strcmp(redir, "https://example.com/next") == 0,
        "JS location.href resolves target URL");
}

static void test_video_element_and_capy_link_security(void) {
  size_t page_len, i;
  int found_video_mp4 = 0, found_video_poster = 0, found_video_webm = 0;
  int found_internal_link = 0, found_evil_capy_link = 0;
  const char *video_html =
      "<!doctype html><html><body>"
      "<video width=\"640\" height=\"360\" "
      "poster=\"https://cdn.example.com/poster.jpg\" controls>"
      "<source src=\"https://cdn.example.com/clip.mp4\" type=\"video/mp4\">"
      "</video>"
      "<video src=\"/media/intro.webm\" width=\"320\" height=\"180\"></video>"
      "</body></html>";
  const char *evil_html =
      "<html><body><a href=\"capy://history-clear\">Click</a></body></html>";

  CHECK(capy_page_render(video_html, strlen(video_html), NULL, 0u,
                         "https://example.com/watch", 80,
                         &g_page) == CAPY_PAGE_OK,
        "generic HTML5 <video>/<source> page renders into display list");
  for (i = 0u; i < g_page.display_list.node_count; ++i) {
    const struct capy_dl_node *nd = &g_page.display_list.nodes[i];
    if (nd->kind == CAPY_DL_VIDEO) {
      if (nd->url_len == strlen("https://cdn.example.com/clip.mp4") &&
          strncmp(g_page.display_list.strings + nd->url_off,
                  "https://cdn.example.com/clip.mp4", nd->url_len) == 0) {
        found_video_mp4 = 1;
        if (nd->poster_len == strlen("https://cdn.example.com/poster.jpg") &&
            strncmp(g_page.display_list.strings + nd->poster_off,
                    "https://cdn.example.com/poster.jpg",
                    nd->poster_len) == 0) {
          found_video_poster = 1;
        }
      }
      if (nd->url_len == strlen("https://example.com/media/intro.webm") &&
          strncmp(g_page.display_list.strings + nd->url_off,
                  "https://example.com/media/intro.webm", nd->url_len) == 0) {
        found_video_webm = 1;
      }
    }
  }
  CHECK(found_video_mp4 == 1 && found_video_poster == 1,
        "CAPY_DL_VIDEO preserves <source src> MP4 URL and poster URL");
  CHECK(found_video_webm == 1,
        "CAPY_DL_VIDEO resolves relative <video src> WebM URL");

  /* Internal start page must emit clickable capy:// links. */
  page_len = browser_pages_render("capy://start", &g_hist, &g_dl,
                                  &g_fetch.privacy, 0, g_html, sizeof(g_html));
  CHECK(capy_page_render(g_html, page_len, NULL, 0u, "capy://start", 80,
                         &g_page) == CAPY_PAGE_OK,
        "start page renders for link audit");
  for (i = 0u; i < g_page.display_list.node_count; ++i) {
    const struct capy_dl_node *nd = &g_page.display_list.nodes[i];
    if (nd->kind == CAPY_DL_LINK && nd->url_len == 12u &&
        strncmp(g_page.display_list.strings + nd->url_off, "capy://games",
                12u) == 0)
      found_internal_link = 1;
  }
  CHECK(found_internal_link == 1,
        "internal start page emits clickable capy://games link");

  /* External untrusted site must NOT emit capy:// links (anti-CSRF). */
  CHECK(capy_page_render(evil_html, strlen(evil_html), NULL, 0u,
                         "https://evil.example/", 80, &g_page) == CAPY_PAGE_OK,
        "external page renders");
  for (i = 0u; i < g_page.display_list.node_count; ++i) {
    const struct capy_dl_node *nd = &g_page.display_list.nodes[i];
    if (nd->kind == CAPY_DL_LINK && nd->url_len >= 7u &&
        strncmp(g_page.display_list.strings + nd->url_off, "capy://", 7u) == 0)
      found_evil_capy_link = 1;
  }
  CHECK(found_evil_capy_link == 0,
        "external origin cannot emit capy:// action links");
}

int main(void) {
  test_start_page_and_search_form();
  test_generic_redirect_resolution_and_security();
  test_capy_games_canvas_e2e();
  test_meta_and_js_redirects();
  test_video_element_and_capy_link_security();
  printf("test_browser_interactive_e2e: %d checks, %d failures\n", g_checks,
         g_failures);
  return g_failures == 0 ? 0 : 1;
}

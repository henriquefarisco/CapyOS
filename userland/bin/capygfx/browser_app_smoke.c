/*
 * userland/bin/capygfx/browser_app_smoke.c — Startup & automated smoke drivers
 * for capygfx (site smoke, real-site liveness smoke, desktop load smoke).
 */
#include "browser_app_internal.h"

#include <capylibc/capylibc.h>

#define APP_REAL_SITE_RETRY_MAX 12u
#define APP_REAL_SITE_RETRY_TICKS 10u

#if defined(CAPYGFX_DESKTOP_LOAD_SMOKE) && !defined(CAPYGFX_DESKTOP_LOAD_HTTP)
static uint8_t desktop_load_document[128u * 1024u];

static size_t desktop_load_page(void) {
  const char open[] =
      "<html><head><style>p{color:#293451;} .card{padding:3px;}</style></head><body>";
  const char row[] =
      "<p class='card'><b>Desktop load</b> <a href='/next'>link</a> paragraph.</p>";
  const char close[] = "</body></html>";
  size_t at = 0u, i;
  unsigned int n;
  for (i = 0u; i < sizeof(open) - 1u; ++i) desktop_load_document[at++] = (uint8_t)open[i];
  for (n = 0u; n < 1200u; ++n)
    for (i = 0u; i < sizeof(row) - 1u; ++i)
      desktop_load_document[at++] = (uint8_t)row[i];
  for (i = 0u; i < sizeof(close); ++i) desktop_load_document[at++] = (uint8_t)close[i];
  return at - 1u;
}
#endif

#if defined(CAPYGFX_SITE_SMOKE) || defined(CAPYGFX_REAL_SITE_LIVENESS_SMOKE)
static void smoke_write(const char *text) {
  capy_write(1, text, browser_app_len(text));
}
#endif

#ifdef CAPYGFX_SITE_SMOKE
static int smoke_first_link(char *url, size_t cap) {
  size_t i, j;
  if (!url || cap == 0u || !g_app.display_list) return 0;
  url[0] = '\0';
  for (i = 0u; i < g_app.display_list->node_count; ++i) {
    const struct capy_dl_node *node = &g_app.display_list->nodes[i];
    if (node->kind != CAPY_DL_LINK || node->url_len == 0u ||
        node->url_off > g_app.display_list->string_len ||
        node->url_len > g_app.display_list->string_len - node->url_off ||
        node->url_len + 1u > cap)
      continue;
    for (j = 0u; j < node->url_len; ++j)
      url[j] = g_app.display_list->strings[node->url_off + j];
    url[node->url_len] = '\0';
    return 1;
  }
  return 0;
}

static int run_site_smoke(int window, uint32_t *pixels, uint32_t width,
                          uint32_t height) {
  char link[BROWSER_NAVIGATION_URL_MAX];
  size_t i;
  if (g_app.navigation.state != BROWSER_NAVIGATION_READY ||
      !g_app.display_list || g_app.navigation.last_redirect_count != 1u ||
      g_app.page->stylesheet.rule_count == 0u) {
    smoke_write("capygfx-site: initial/redirect/css failed\n");
    return -1;
  }
  {
    struct browser_media_env env = browser_app_media_env();
    for (i = 0u; i < 16u && browser_media_has_pending(g_app.display_list); ++i)
      (void)browser_media_prefetch_step(&env, g_app.display_list,
                                        g_app.compatibility_mode);
  }
  if (browser_app_present(window, pixels, width, height) != 0) return -1;
  if (!browser_media_any_image_ready() ||
      !smoke_first_link(link, sizeof(link))) {
    smoke_write("capygfx-site: image/link failed\n");
    return -1;
  }
  (void)capygfx_toolbar_set_address(&g_app.toolbar, link);
  if (browser_app_do_navigation(CAPYGFX_TOOLBAR_ACTION_GO,
                                g_app.toolbar.address, window, pixels, width,
                                height) != 0 ||
      g_app.navigation.state != BROWSER_NAVIGATION_READY ||
      !browser_navigation_can_back(&g_app.navigation)) {
    smoke_write("capygfx-site: link navigation failed\n");
    return -1;
  }
  if (browser_app_do_navigation(CAPYGFX_TOOLBAR_ACTION_BACK, NULL, window,
                                pixels, width, height) != 0 ||
      !browser_navigation_can_forward(&g_app.navigation)) {
    smoke_write("capygfx-site: back failed\n");
    return -1;
  }
  if (browser_app_do_navigation(CAPYGFX_TOOLBAR_ACTION_FORWARD, NULL, window,
                                pixels, width, height) != 0 ||
      browser_app_do_navigation(CAPYGFX_TOOLBAR_ACTION_RELOAD, NULL, window,
                                pixels, width, height) != 0) {
    smoke_write("capygfx-site: forward/reload failed\n");
    return -1;
  }
  smoke_write("[smoke] capygfx site redirect+css+image+link+history ready\n");
  return 0;
}
#endif

#ifdef CAPYGFX_REAL_SITE_LIVENESS_SMOKE
static int real_site_next(const char *url, int window, uint32_t *pixels,
                          uint32_t width, uint32_t height) {
  if (browser_app_equal(url, g_app.navigation.current_url))
    return browser_app_do_navigation(CAPYGFX_TOOLBAR_ACTION_RELOAD, NULL,
                                     window, pixels, width, height);
  if (capygfx_toolbar_set_address(&g_app.toolbar, url) != 0) return -1;
  return browser_app_do_navigation(CAPYGFX_TOOLBAR_ACTION_GO,
                                   g_app.toolbar.address, window, pixels, width,
                                   height);
}

static int real_site_wait(const char *url, int window, uint32_t *pixels,
                          uint32_t width, uint32_t height, const char *marker) {
  unsigned int attempt;
  for (attempt = 0u; attempt < APP_REAL_SITE_RETRY_MAX; ++attempt) {
    if (g_app.navigation.state == BROWSER_NAVIGATION_READY &&
        g_app.display_list) {
      if (browser_app_present(window, pixels, width, height) != 0) return 0;
      smoke_write(marker);
      return 1;
    }
    if (attempt + 1u >= APP_REAL_SITE_RETRY_MAX) break;
    smoke_write("capygfx-real-sites: navigation retry\n");
    capy_sleep(APP_REAL_SITE_RETRY_TICKS);
    (void)real_site_next(url, window, pixels, width, height);
  }
  smoke_write("capygfx-real-sites: FAIL document not ready\n");
  return 0;
}

static int run_real_site_liveness_smoke(int window, uint32_t *pixels,
                                        uint32_t width, uint32_t height) {
  unsigned int hb;
  if (!real_site_wait(CAPYGFX_INITIAL_URL, window, pixels, width, height,
                      "[smoke] capygfx real-site 1 rendered\n"))
    return -1;
  (void)real_site_next(CAPYGFX_REAL_SITE_2_URL, window, pixels, width, height);
  if (!real_site_wait(CAPYGFX_REAL_SITE_2_URL, window, pixels, width, height,
                      "[smoke] capygfx real-site 2 rendered\n"))
    return -1;
  (void)real_site_next(CAPYGFX_REAL_SITE_3_URL, window, pixels, width, height);
  if (!real_site_wait(CAPYGFX_REAL_SITE_3_URL, window, pixels, width, height,
                      "[smoke] capygfx real-site 3 rendered\n"))
    return -1;
  for (hb = 1u; hb <= 2u; ++hb) {
    capy_sleep(20u);
    if (browser_app_present(window, pixels, width, height) != 0) return -1;
    smoke_write(hb == 1u ? "[smoke] capygfx real-site heartbeat 1\n"
                         : "[smoke] capygfx real-site heartbeat 2\n");
  }
  smoke_write("[smoke] capygfx real-sites window alive 2\n");
  for (;;) {
    struct capy_gfx_event ev;
    while (capy_window_poll_event(window, &ev) > 0) {}
    capy_sleep(20u);
  }
}
#endif

int browser_app_run_startup(int window, uint32_t *pixels, uint32_t width,
                            uint32_t height, int *exit_rc_out) {
  if (!exit_rc_out) return -1;
  *exit_rc_out = 0;

#ifdef CAPYGFX_DESKTOP_LOAD_SMOKE
  {
    static const char begin[] = "[desktop-load] browser layout begin\n";
    static const char ready[] = "[desktop-load] browser rendered\n";
    static const char fail[] = "[desktop-load] fail browser layout\n";
    extern void capygfx_load_smoke_join_workers(void);
    capy_write(1, begin, sizeof(begin) - 1u);
#ifdef CAPYGFX_DESKTOP_LOAD_HTTP
    int nav_rc = -1;
    unsigned int attempt;
    for (attempt = 0u; attempt < 6u; ++attempt) {
      nav_rc = browser_app_do_navigation(CAPYGFX_TOOLBAR_ACTION_GO,
                                         CAPYGFX_DESKTOP_LOAD_HTTP, window,
                                         pixels, width, height);
      if (nav_rc == 0 && g_app.navigation.state == BROWSER_NAVIGATION_READY &&
          g_app.navigation.body_len >= 70000u)
        break;
      capy_sleep(25u);
    }
    if (nav_rc != 0 || g_app.navigation.state != BROWSER_NAVIGATION_READY ||
        g_app.navigation.body_len < 70000u) {
      capy_write(1, fail, sizeof(fail) - 1u);
      return -1;
    }
    capy_write(1, "[desktop-load] browser HTTP ready\n", 34u);
#else
    struct capygfx_toolbar_layout layout;
    g_app.navigation.body = desktop_load_document;
    g_app.navigation.body_len = desktop_load_page();
    browser_app_copy_str(g_app.navigation.current_url,
                         sizeof(g_app.navigation.current_url),
                         CAPYGFX_START_URL);
    g_app.navigation.state = BROWSER_NAVIGATION_READY;
    capygfx_toolbar_compute_layout_ex(&g_app.toolbar, width, height, &layout);
    if (browser_app_build_page(width, layout.page_height) != 0 ||
        browser_app_present(window, pixels, width, height) != 0) {
      capy_write(1, fail, sizeof(fail) - 1u);
      return -1;
    }
#endif
    capygfx_load_smoke_join_workers();
    capy_write(1, ready, sizeof(ready) - 1u);
  }
#else
  if (browser_app_do_navigation(CAPYGFX_TOOLBAR_ACTION_GO,
                                g_app.toolbar.address, window, pixels, width,
                                height) != 0)
    return -1;
#endif

#ifdef CAPYGFX_SITE_SMOKE
  *exit_rc_out = run_site_smoke(window, pixels, width, height);
  return 1;
#elif defined(CAPYGFX_REAL_SITE_LIVENESS_SMOKE)
  *exit_rc_out = run_real_site_liveness_smoke(window, pixels, width, height);
  return 1;
#else
  return 0;
#endif
}

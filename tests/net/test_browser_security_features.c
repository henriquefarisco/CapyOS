/*
 * tests/net/test_browser_security_features.c — Host tests for CapyBrowser
 * anti-tracking, SSRF/PNA guard, CSP enforcement, persistent history/bookmarks,
 * download filename sanitization, configurable Omnibox search routing, and HTTP
 * gzip/POST/streaming client.
 */
#include <stdio.h>
#include <string.h>

#include "browser_downloads.h"
#include "browser_fetch.h"
#include "browser_history.h"
#include "browser_navigation.h"
#include "net/http_csp.h"
#include "net/http_privacy.h"

static int g_runs = 0;
static int g_failures = 0;

#define CHECK(cond, msg)                                                       \
  do {                                                                         \
    g_runs++;                                                                  \
    if (!(cond)) {                                                             \
      g_failures++;                                                            \
      printf("[FAIL] browser-sec: %s (line %d)\n", msg, __LINE__);             \
    }                                                                          \
  } while (0)

static void test_privacy_trackers_and_params(void) {
  char out[512];
  int stripped;

  CHECK(http_privacy_is_tracker_host("doubleclick.net") == 1,
        "blocks exact tracker domain");
  CHECK(http_privacy_is_tracker_host("stats.g.doubleclick.net") == 1,
        "blocks tracker subdomain");
  CHECK(http_privacy_is_tracker_host("www.google-analytics.com") == 1,
        "blocks google-analytics");
  CHECK(http_privacy_is_tracker_host("connect.facebook.net") == 1,
        "blocks facebook tracker");
  CHECK(http_privacy_is_tracker_host("www.example.com") == 0,
        "allows public site host");
  CHECK(http_privacy_is_tracker_host("docs.example.org") == 0,
        "allows docs subdomain");
  CHECK(http_privacy_is_tracker_host("cdn.example.net") == 0,
        "allows cdn asset host");

  stripped = http_privacy_strip_tracking_params(
      "https://www.example.com/watch?v=demo123&utm_source=x&fbclid=abc&si=123&t=42",
      out, sizeof(out));
  CHECK(stripped == 3 &&
            strcmp(out, "https://www.example.com/watch?v=demo123&t=42") == 0,
        "strips utm/fbclid/si while preserving v and t");

  stripped = http_privacy_strip_tracking_params(
      "https://example.com/page?utm_campaign=ad&gclid=999", out, sizeof(out));
  CHECK(stripped == 2 && strcmp(out, "https://example.com/page") == 0,
        "strips all tracking params leaving clean URL");

  CHECK(http_privacy_is_same_site("www.example.com", "m.example.com") == 1,
        "same-site matches sibling subdomains");
  CHECK(http_privacy_is_same_site("www.example.com.br", "mail.example.com.br") == 1,
        "same-site handles ccSLD .com.br");
  CHECK(http_privacy_is_same_site("www.example.com", "doubleclick.net") == 0,
        "cross-site tracker cookies isolated");
}

static void test_ssrf_and_referrer(void) {
  char ref[256];

  CHECK(http_privacy_is_private_host("127.0.0.1") == 1, "loopback private");
  CHECK(http_privacy_is_private_host("10.0.2.2") == 1, "RFC1918 10/8 private");
  CHECK(http_privacy_is_private_host("169.254.169.254") == 1,
        "cloud metadata link-local private");
  CHECK(http_privacy_is_private_host("192.168.1.1") == 1, "192.168 private");
  CHECK(http_privacy_is_private_host("172.16.0.5") == 1, "172.16/12 private");
  CHECK(http_privacy_is_private_host("localhost") == 1, "localhost private");
  CHECK(http_privacy_is_private_host("www.example.com") == 0, "example public");

  CHECK(http_privacy_ssrf_allowed("evil.example", "127.0.0.1") == 0,
        "blocks public->loopback SSRF");
  CHECK(http_privacy_ssrf_allowed("evil.example", "169.254.169.254") == 0,
        "blocks public->metadata SSRF");
  CHECK(http_privacy_ssrf_allowed("evil.example", "10.0.2.2") == 0,
        "blocks public->RFC1918 SSRF");
  CHECK(http_privacy_ssrf_allowed("10.0.2.2", "10.0.2.2") == 1,
        "allows local->local QEMU smoke");
  CHECK(http_privacy_ssrf_allowed("www.example.com", "cdn.example.net") == 1,
        "allows public->public");

  CHECK(http_privacy_compute_referer(
            HTTP_PRIVACY_STANDARD, "https://a.example/secret?x=1#frag",
            "https://b.example/dest", ref, sizeof(ref)) == 1 &&
            strcmp(ref, "https://a.example/") == 0,
        "cross-origin referrer sends origin only");
  CHECK(http_privacy_compute_referer(
            HTTP_PRIVACY_STANDARD, "https://a.example/page",
            "http://b.example/plain", ref, sizeof(ref)) == 0,
        "HTTPS->HTTP omits Referer");
  CHECK(http_privacy_compute_referer(
            HTTP_PRIVACY_STRICT, "https://a.example/page",
            "https://a.example/next", ref, sizeof(ref)) == 0,
        "strict/private mode omits Referer");
}

static void test_csp_enforcement(void) {
  struct http_csp_policy csp;
  http_csp_init(&csp);
  http_csp_parse_header(
      &csp,
      "default-src 'self'; img-src 'self' https://cdn.example.net data:; "
      "script-src 'self' *.example.com; media-src https:");
  CHECK(csp.has_policy == 1, "CSP parsed");
  CHECK(http_csp_allow_inline_script(&csp) == 0,
        "inline script blocked without unsafe-inline");
  CHECK(http_csp_allow_url(&csp, HTTP_CSP_IMG_SRC, "www.example.com", 1,
                           "https://cdn.example.net/img/thumb.jpg") == 1,
        "whitelisted img-src allowed");
  CHECK(http_csp_allow_url(&csp, HTTP_CSP_IMG_SRC, "www.example.com", 1,
                           "https://evil.tracker/pixel.gif") == 0,
        "unlisted img-src blocked");
  CHECK(http_csp_allow_url(&csp, HTTP_CSP_SCRIPT_SRC, "app.example.com", 1,
                           "https://cdn.example.com/game.js") == 1,
        "wildcard subdomain script-src allowed");
  CHECK(http_csp_allow_url(&csp, HTTP_CSP_MEDIA_SRC, "www.example.com", 1,
                           "https://media.example.net/videoplayback") == 1,
        "https: media-src allowed");
  CHECK(http_csp_allow_url(&csp, HTTP_CSP_MEDIA_SRC, "www.example.com", 1,
                           "http://insecure.example/v.mp4") == 0,
        "http media blocked by https: media-src");
}

static void test_history_and_bookmarks(void) {
  static struct browser_history_store s1, s2;
  char buf[8192];
  size_t len, idxs[8], found;

  browser_history_init(&s1, "/home/admin/.config/capybrowser");
  CHECK(browser_history_record(&s1, 1700000001, "Example", "https://www.example.com/") == 1,
        "records example visit");
  CHECK(browser_history_record(&s1, 1700000002, "MediaPortal", "https://media.example.org/watch?v=abc") == 1,
        "records media portal visit");
  s1.private_mode = 1;
  CHECK(browser_history_record(&s1, 1700000003, "Secret", "https://secret.example/") == 0,
        "private mode suppresses history recording");
  s1.private_mode = 0;

  found = browser_history_search(&s1, "portal", idxs, 8u);
  CHECK(found == 1u && strcmp(s1.entries[idxs[0]].title, "MediaPortal") == 0,
        "history search finds matching entry");

  CHECK(browser_history_toggle_bookmark(&s1, "MediaPortal",
                                        "https://media.example.org/watch?v=abc") == 1,
        "bookmark added");
  CHECK(browser_history_is_bookmarked(&s1, "https://media.example.org/watch?v=abc") == 1,
        "bookmark detected");

  len = browser_history_serialize(&s1, buf, sizeof(buf));
  browser_history_init(&s2, "/home/admin/.config/capybrowser");
  CHECK(browser_history_deserialize(&s2, buf, len) == 2u &&
            strcmp(s2.entries[1].url, "https://media.example.org/watch?v=abc") == 0,
        "history TSV round-trips cleanly");

  len = browser_bookmarks_serialize(&s1, buf, sizeof(buf));
  CHECK(browser_bookmarks_deserialize(&s2, buf, len) == 1u &&
            browser_history_is_bookmarked(&s2, "https://media.example.org/watch?v=abc") == 1,
        "bookmarks TSV round-trips cleanly");
}

static void test_downloads_and_omnibox(void) {
  struct browser_download_manager mgr;
  char name[128], path[256], url[BROWSER_NAVIGATION_URL_MAX];

  browser_downloads_init(&mgr, "/home/admin/Downloads");
  CHECK(browser_downloads_should_download("application/pdf", NULL) == 1,
        "PDF triggers download");
  CHECK(browser_downloads_should_download("text/html",
                                          "attachment; filename=\"report.html\"") == 1,
        "Content-Disposition attachment triggers download");
  CHECK(browser_downloads_should_download("text/html; charset=utf-8", NULL) == 0,
        "normal HTML renders instead of downloading");

  CHECK(browser_downloads_sanitize_filename(
            "https://example.com/get?id=1",
            "attachment; filename=\"../../etc/passwd\"", name, sizeof(name)) == 0 &&
            strcmp(name, "passwd") == 0,
        "path traversal stripped to safe basename");
  CHECK(browser_downloads_sanitize_filename(
            "https://example.com/files/game.zip?dl=1", NULL, name, sizeof(name)) == 0 &&
            strcmp(name, "game.zip") == 0,
        "URL basename extracted cleanly");
  CHECK(browser_downloads_build_path(&mgr, name, path, sizeof(path)) == 0 &&
            strcmp(path, "/home/admin/Downloads/game.zip") == 0,
        "download destination placed inside /home/admin/Downloads");
  CHECK(browser_downloads_build_path(&mgr, "../evil", path, sizeof(path)) == -1,
        "build_path rejects traversal defense-in-depth");

  CHECK(browser_navigation_set_search_template(NULL) == 0,
        "resets default omnibox search template");
  CHECK(browser_navigation_omnibox_resolve("capybara video", url, sizeof(url)) > 0 &&
            strcmp(url, "https://duckduckgo.com/?q=capybara+video") == 0,
        "omnibox routes free-text query via default search template");
  CHECK(browser_navigation_set_search_template("https://search.example/find?q=%s&lang=en") == 0,
        "accepts custom omnibox search template");
  CHECK(browser_navigation_omnibox_resolve("capybara video", url, sizeof(url)) > 0 &&
            strcmp(url, "https://search.example/find?q=capybara+video&lang=en") == 0,
        "omnibox substitutes %s in custom search template");
  CHECK(browser_navigation_set_search_template("javascript:alert(1)") < 0,
        "rejects unsafe search template scheme");
  CHECK(browser_navigation_set_search_template(NULL) == 0,
        "restores default omnibox search template");
  CHECK(browser_navigation_omnibox_resolve("example.org", url, sizeof(url)) > 0 &&
            strcmp(url, "https://example.org/") == 0,
        "omnibox promotes bare domain to HTTPS");
  CHECK(browser_navigation_omnibox_resolve("capy://history", url, sizeof(url)) > 0 &&
            strcmp(url, "capy://history") == 0,
        "omnibox accepts internal capy:// routes");
  CHECK(browser_navigation_omnibox_resolve("javascript:alert(1)", url, sizeof(url)) < 0,
        "omnibox rejects javascript: scheme fail-closed");
}

int main(void) {
  test_privacy_trackers_and_params();
  test_ssrf_and_referrer();
  test_csp_enforcement();
  test_history_and_bookmarks();
  test_downloads_and_omnibox();
  printf("[test_browser_security_features] runs=%d failures=%d\n",
         g_runs, g_failures);
  return g_failures == 0 ? 0 : 1;
}

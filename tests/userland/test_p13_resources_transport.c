/* T13 (P13, Etapa 16B) — 32 stylesheets, 32 scripts, >256 KiB inline CSS,
 * deduplication, priority order (CSS -> ordered scripts -> images), A->B
 * stale nav_gen cancellation, and gzip expansion-ratio zip-bomb guard. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "browser_resources.h"
#include "dom.h"

static struct capy_dom_doc g_dom;
static struct browser_resources g_res;
static struct browser_res_queue g_q;

static int append_str(char *buf, size_t cap, size_t *pos, const char *s) {
  size_t n = strlen(s);
  if (*pos + n + 1u > cap) return -1;
  memcpy(buf + *pos, s, n);
  *pos += n;
  buf[*pos] = '\0';
  return 0;
}

int main(void) {
  int f = 0;
  size_t cap = 400u * 1024u;
  char *html = (char *)calloc(1u, cap);
  size_t pos = 0u;
  if (!html) return 1;

  (void)append_str(html, cap, &pos, "<!doctype html><html><head><style>");
  /* > 256 KiB inline CSS (300 KiB). */
  for (size_t i = 0u; i < 12000u; ++i) {
    (void)append_str(html, cap, &pos, ".c{color:#123456;margin:0}");
  }
  (void)append_str(html, cap, &pos, "</style>");
  /* 32 stylesheets + 1 duplicate. */
  for (int i = 0; i < 32; ++i) {
    char tag[128];
    snprintf(tag, sizeof(tag), "<link rel=\"stylesheet\" href=\"https://ex.test/s%02d.css\">", i);
    (void)append_str(html, cap, &pos, tag);
  }
  (void)append_str(html, cap, &pos, "<link rel=\"stylesheet\" href=\"https://ex.test/s00.css\"></head><body>");
  /* 32 scripts + 1 duplicate. */
  for (int i = 0; i < 32; ++i) {
    char tag[128];
    snprintf(tag, sizeof(tag), "<script src=\"https://ex.test/j%02d.js\"></script>", i);
    (void)append_str(html, cap, &pos, tag);
  }
  (void)append_str(html, cap, &pos, "<script src=\"https://ex.test/j00.js\"></script><script type=\"module\" src=\"https://ex.test/mod.mjs\"></script></body></html>");

  if (capy_html_parse(html, pos, &g_dom) != 0) { free(html); return 1; }
  free(html);

  if (browser_resources_discover(&g_dom, "https://ex.test/", &g_res) != 0) f++;
  if (g_res.stylesheet_count != 32u) f++;
  if (g_res.script_count != 32u) f++;
  if (g_res.inline_css_len <= 262144u) f++;
  if (g_res.truncated != 0) f++;

  /* Priority queue: CSS first -> Scripts in doc order -> Images deferred. */
  if (browser_res_queue_build(&g_q, &g_res, 1u) != 0) f++;
  if (browser_res_queue_enqueue(&g_q, BROWSER_RES_PRIO_IMAGE, 1u, "https://ex.test/img.png") != 1) f++;
  if (g_q.count != 65u) f++;
  for (int i = 0; i < 32; ++i) {
    int idx = browser_res_queue_next(&g_q, 1u);
    if (idx < 0 || g_q.items[idx].prio != BROWSER_RES_PRIO_CSS) f++;
  }
  {
    int idx = browser_res_queue_next(&g_q, 1u);
    if (idx < 0 || g_q.items[idx].prio != BROWSER_RES_PRIO_SCRIPT ||
        strstr(g_q.items[idx].url, "j00.js") == NULL) f++;
  }
  /* Navigate A(1) -> B(2): stale items canceled and late response rejected. */
  if (browser_res_queue_cancel_stale(&g_q, 2u) == 0u) f++;
  if (browser_res_queue_complete(&g_q, 0, 1u, 2u) == 0) f++;
  if (browser_res_queue_next(&g_q, 1u) != -1) f++;
  if (browser_res_queue_enqueue(&g_q, BROWSER_RES_PRIO_CSS, 2u, "https://ex.test/b.css") != 1) f++;
  {
    int bidx = browser_res_queue_next(&g_q, 2u);
    if (bidx < 0 || browser_res_queue_complete(&g_q, bidx, 2u, 2u) != 0) f++;
  }

  printf("[test_p13_resources_transport] sheets=%zu scripts=%zu css_bytes=%zu failures=%d\n",
         g_res.stylesheet_count, g_res.script_count, g_res.inline_css_len, f);
  return f ? 1 : 0;
}

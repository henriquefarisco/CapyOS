/*
 * tests/userland/test_p16_iframe_sandbox.c — P16b-1 host ASan/UBSan test for
 * iframe sandbox flags, opaque origin derivation, and postMessage filtering.
 */
#include <stdio.h>
#include <string.h>

#include "browser_iframe_sandbox.h"

int main(void) {
  int f = 0;
  uint32_t sbx;
  char origin[64];
  struct capy_pm_queue q;
  struct capy_post_message msg;

  /* 1. Unrestricted vs empty sandbox vs allow-scripts + allow-forms. */
  sbx = browser_sandbox_parse(0, NULL);
  if (!browser_sandbox_allows_script(sbx) || !browser_sandbox_allows_top_nav(sbx)) f++;
  if (browser_sandbox_effective_origin(sbx, "https://app.test", origin, sizeof(origin)) != 0 ||
      strcmp(origin, "https://app.test") != 0) f++;

  sbx = browser_sandbox_parse(1, "");
  if (browser_sandbox_allows_script(sbx) || browser_sandbox_allows_form(sbx) ||
      browser_sandbox_allows_top_nav(sbx) || browser_sandbox_allows_download(sbx)) f++;
  if (browser_sandbox_effective_origin(sbx, "https://app.test", origin, sizeof(origin)) != 0 ||
      strcmp(origin, "null") != 0) f++;

  sbx = browser_sandbox_parse(1, "allow-scripts allow-forms unknown-token");
  if (!browser_sandbox_allows_script(sbx) || !browser_sandbox_allows_form(sbx) ||
      browser_sandbox_allows_top_nav(sbx) || browser_sandbox_allows_download(sbx)) f++;
  if (browser_sandbox_effective_origin(sbx, "https://app.test", origin, sizeof(origin)) != 0 ||
      strcmp(origin, "null") != 0) f++;

  sbx = browser_sandbox_parse(1, "ALLOW-SAME-ORIGIN allow-scripts");
  if (browser_sandbox_effective_origin(sbx, "https://app.test", origin, sizeof(origin)) != 0 ||
      strcmp(origin, "https://app.test") != 0) f++;

  /* 2. postMessage origin checks & opaque "null" blocking. */
  browser_pm_queue_init(&q);
  if (browser_pm_post(&q, 2u, "https://a.test", "https://b.test",
                      "https://c.test", "secret") != -1) f++;
  if (browser_pm_post(&q, 2u, "https://a.test", "null", "null", "x") != -1) f++;
  if (browser_pm_post(&q, 2u, "https://a.test", "https://b.test",
                      "null", "x") != -1) f++;
  if (browser_pm_post(&q, 2u, "https://a.test", "*", "null", "pub") != 0) f++;
  if (browser_pm_post(&q, 3u, "https://a.test", "https://B.test",
                      "https://b.test", "hi") != 0) f++;
  if (browser_pm_dequeue(&q, &msg) != 1 || strcmp(msg.data, "pub") != 0) f++;
  if (browser_pm_dequeue(&q, &msg) != 1 || msg.target_frame_id != 3u ||
      strcmp(msg.data, "hi") != 0) f++;
  if (browser_pm_dequeue(&q, &msg) != 0) f++;

  /* 3. Backpressure when queue reaches CAPY_PM_MAX_QUEUE. */
  for (size_t i = 0u; i < CAPY_PM_MAX_QUEUE; ++i) {
    if (browser_pm_post(&q, (uint32_t)i, "https://a.test", "https://b.test",
                        "https://b.test", "m") != 0) f++;
  }
  if (browser_pm_post(&q, 99u, "https://a.test", "https://b.test",
                      "https://b.test", "overflow") != -2) f++;

  printf("[test_p16_iframe_sandbox] failures=%d\n", f);
  return f ? 1 : 0;
}

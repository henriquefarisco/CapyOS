/*
 * userland/bin/capyjs_smoke/main.c — Ring-3 Etapa 12 acceptance binary.
 *
 * Exercises the freestanding CapyJS engine + versioned DOM bridge ABI v1 inside
 * an isolated CapyOS ring-3 user process (zero network/filesystem dependencies)
 * and exits 0 iff all five Etapa 12 invariants hold:
 *   1. Valid inline script mutates document.title and DOM elements reflected in
 *      the rendered display list;
 *   2. Infinite loop (`while (true)`) terminates cleanly via step budget;
 *   3. Hostile JS (`syscall`, `eval`, `document.cookie`, `innerHTML`,
 *      `onclick`, `javascript:` href) is blocked by the sandbox with zero
 *      DOM mutations;
 *   4. Missing capability bits are denied via `CAPY_JS_ERR_CAPABILITY`;
 *   5. Bridge ABI mismatch fails closed before script execution.
 */

#include <capylibc/capylibc.h>

#include "browser_pipeline.h"

static size_t sm_len(const char *s) {
  size_t n = 0u;
  if (!s) return 0u;
  while (s[n]) n++;
  return n;
}

static void sm_out(const char *s) { capy_write(1, s, sm_len(s)); }

static int sm_streq(const char *a, const char *b) {
  size_t i = 0u;
  if (!a || !b) return 0;
  while (a[i] && b[i] && a[i] == b[i]) i++;
  return a[i] == '\0' && b[i] == '\0';
}

static int sm_dl_has_text(const struct capy_dl *dl, const char *needle) {
  size_t i;
  size_t nlen = sm_len(needle);
  if (!dl || !needle) return 0;
  for (i = 0u; i < dl->node_count; ++i) {
    const struct capy_dl_node *n = &dl->nodes[i];
    if (n->kind == CAPY_DL_TEXT && n->text_len == nlen) {
      size_t k;
      int eq = 1;
      for (k = 0u; k < nlen; ++k) {
        if (dl->strings[n->text_off + k] != needle[k]) {
          eq = 0;
          break;
        }
      }
      if (eq) return 1;
    }
  }
  return 0;
}

static int verify_mutable_dom(void) {
  static const char html[] =
      "<!doctype html><html><head><title>Before</title></head><body>"
      "<h1 id=\"title\">Old</h1><p id=\"status\">init</p>"
      "<script>"
      "document.title = \"After JS\";"
      "var h = document.getElementById(\"title\");"
      "h.textContent = \"Etapa12 OK\";"
      "var p = document.getElementById(\"status\");"
      "p.textContent = \"DOM mutated\";"
      "p.setAttribute(\"data-ok\", \"1\");"
      "</script></body></html>";
  struct capy_js_policy policy;
  struct capy_js_report rep;
  struct capyos_browser_pipeline_stats st;
  const struct capy_dl *dl;
  char title[64];

  capyos_browser_default_js_policy(&policy);
  dl = capyos_browser_build_display_list_js(
      html, sizeof(html) - 1u, "", 0u, "https://capy.example/", 80, &policy,
      &st, &rep);
  if (!dl || st.stage_failed != 0 || rep.status != CAPY_JS_OK ||
      rep.dom_mutations != 4u) {
    sm_out("capyjs_smoke: mutable DOM case failed\n");
    return 0;
  }
  if (capyos_browser_last_title(title, sizeof(title)) != 8u ||
      !sm_streq(title, "After JS")) {
    sm_out("capyjs_smoke: document.title mutation failed\n");
    return 0;
  }
  if (!sm_dl_has_text(dl, "Etapa12 OK") ||
      !sm_dl_has_text(dl, "DOM mutated")) {
    sm_out("capyjs_smoke: display list missing mutated DOM text\n");
    return 0;
  }
  return 1;
}

static int verify_loop_budget(void) {
  static const char html[] =
      "<!doctype html><html><head><title>Loop</title></head><body>"
      "<p>Still Renders</p>"
      "<script>var i = 0; while (true) { i = i + 1; }</script>"
      "</body></html>";
  struct capy_js_policy policy;
  struct capy_js_report rep;
  struct capyos_browser_pipeline_stats st;
  const struct capy_dl *dl;

  capyos_browser_default_js_policy(&policy);
  policy.budget.max_steps = 250u;
  dl = capyos_browser_build_display_list_js(
      html, sizeof(html) - 1u, "", 0u, "https://capy.example/", 80, &policy,
      &st, &rep);
  if (!dl || rep.status != CAPY_JS_ERR_BUDGET_STEPS ||
      rep.steps_used != 250u || !sm_dl_has_text(dl, "Still Renders")) {
    sm_out("capyjs_smoke: loop budget check failed\n");
    return 0;
  }
  return 1;
}

static int verify_hostile_sandbox(void) {
  static const char html[] =
      "<!doctype html><html><head><title>Safe</title></head><body>"
      "<a id=\"a\" href=\"https://capy.example/\">Keep</a>"
      "<script>syscall(1);</script>"
      "<script>eval(\"1+1\");</script>"
      "<script>process.exit(1);</script>"
      "<script>document.cookie;</script>"
      "<script>var e=document.getElementById(\"a\");"
      "e.innerHTML=\"<b>x</b>\";</script>"
      "<script>var e=document.getElementById(\"a\");"
      "e.setAttribute(\"onclick\",\"bad()\");</script>"
      "<script>var e=document.getElementById(\"a\");"
      "e.setAttribute(\"href\",\"javascript:alert(1)\");</script>"
      "</body></html>";
  struct capy_js_policy policy;
  struct capy_js_report rep;
  struct capyos_browser_pipeline_stats st;
  const struct capy_dl *dl;
  char title[32];

  capyos_browser_default_js_policy(&policy);
  dl = capyos_browser_build_display_list_js(
      html, sizeof(html) - 1u, "", 0u, "https://capy.example/", 80, &policy,
      &st, &rep);
  if (!dl || rep.status != CAPY_JS_ERR_SANDBOX || rep.sandbox_violations < 7u ||
      rep.dom_mutations != 0u ||
      capyos_browser_last_title(title, sizeof(title)) != 4u ||
      !sm_streq(title, "Safe") || !sm_dl_has_text(dl, "Keep")) {
    sm_out("capyjs_smoke: hostile JS sandbox check failed\n");
    return 0;
  }
  return 1;
}

static int verify_capabilities_and_abi(void) {
  static const char html[] =
      "<html><head><title>Cap</title></head><body>"
      "<script>document.title=\"Blocked\";</script></body></html>";
  struct capy_js_policy policy;
  struct capy_js_report rep;
  struct capyos_browser_pipeline_stats st;
  const struct capy_dl *dl;

  capyos_browser_default_js_policy(&policy);
  policy.capabilities = CAPY_JS_CAP_READ_TITLE | CAPY_JS_CAP_GET_BY_ID;
  dl = capyos_browser_build_display_list_js(
      html, sizeof(html) - 1u, "", 0u, "https://capy.example/", 80, &policy,
      &st, &rep);
  if (!dl || rep.status != CAPY_JS_ERR_CAPABILITY ||
      rep.capability_denials != 1u) {
    sm_out("capyjs_smoke: capability check failed\n");
    return 0;
  }

  policy.bridge_abi_version = 99u;
  dl = capyos_browser_build_display_list_js(
      html, sizeof(html) - 1u, "", 0u, "https://capy.example/", 80, &policy,
      &st, &rep);
  if (dl != NULL || rep.status != CAPY_JS_ERR_ABI_MISMATCH) {
    sm_out("capyjs_smoke: ABI fail-closed check failed\n");
    return 0;
  }
  return 1;
}

int main(int rank) {
  (void)rank;
  if (!verify_mutable_dom()) capy_exit(1);
  if (!verify_loop_budget()) capy_exit(2);
  if (!verify_hostile_sandbox()) capy_exit(3);
  if (!verify_capabilities_and_abi()) capy_exit(4);
  sm_out("[smoke] browser-js-dom ready\n");
  capy_exit(0);
  return 0;
}

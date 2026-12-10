/* Host test for CapyOS Etapa 12 CapyJS sandboxed engine + DOM bridge ABI v1. */

#include <stdio.h>
#include <string.h>

#include "browser_pipeline.h"

static int g_runs = 0;
static int g_passes = 0;

#define CHECK(cond, msg)                                                 \
  do {                                                                   \
    g_runs++;                                                            \
    if (cond) {                                                          \
      g_passes++;                                                        \
    } else {                                                             \
      fprintf(stderr, "FAIL: %s (%s:%d)\n", (msg), __FILE__, __LINE__); \
    }                                                                    \
  } while (0)

static int dl_has_text(const struct capy_dl *dl, const char *needle) {
  size_t i;
  size_t nlen = strlen(needle);
  if (!dl || !needle) return 0;
  for (i = 0u; i < dl->node_count; ++i) {
    const struct capy_dl_node *n = &dl->nodes[i];
    if (n->kind == CAPY_DL_TEXT && n->text_len == nlen &&
        memcmp(dl->strings + n->text_off, needle, nlen) == 0) {
      return 1;
    }
  }
  return 0;
}

int main(void) {
  struct capy_js_policy policy;
  struct capy_js_report rep;
  struct capyos_browser_pipeline_stats st;
  const struct capy_dl *dl;
  char title[64];

  printf("[test_browser_js_dom]\n");

  /* 1. Script mutates <title> and DOM body reflected in display list. */
  {
    static const char html[] =
        "<!doctype html><html><head><title>Before</title></head><body>"
        "<h1 id=\"t\">Old</h1><p id=\"s\">pending</p>"
        "<script>"
        "document.title = \"CapyOS Etapa12\";"
        "var h = document.getElementById(\"t\");"
        "h.textContent = \"DOM Ready\";"
        "var p = document.getElementById(\"s\");"
        "p.textContent = \"Bridge v1 Active\";"
        "p.setAttribute(\"data-ok\", \"1\");"
        "</script></body></html>";
    capyos_browser_default_js_policy(&policy);
    dl = capyos_browser_build_display_list_js(
        html, sizeof(html) - 1u, "", 0u, "https://capy.example/", 80, &policy,
        &st, &rep);
    CHECK(dl != NULL, "mutable DOM page produces display list");
    CHECK(st.stage_failed == 0, "pipeline succeeds cleanly");
    CHECK(rep.status == CAPY_JS_OK, "js status == OK");
    CHECK(rep.dom_mutations == 4u, "4 DOM mutations recorded");
    CHECK(capyos_browser_last_title(title, sizeof(title)) == 14u &&
              strcmp(title, "CapyOS Etapa12") == 0,
          "title updated via DOM bridge");
    CHECK(dl_has_text(dl, "DOM Ready"), "display list reflects mutated h1");
    CHECK(dl_has_text(dl, "Bridge v1 Active"), "display list reflects mutated p");
  }

  /* 2. Infinite loop stopped by deterministic execution budget. */
  {
    static const char inf_html[] =
        "<!doctype html><html><head><title>LoopSafe</title></head><body>"
        "<p>Body OK</p><script>var i = 0; while (true) { i = i + 1; }</script>"
        "</body></html>";
    capyos_browser_default_js_policy(&policy);
    policy.budget.max_steps = 300u;
    dl = capyos_browser_build_display_list_js(
        inf_html, sizeof(inf_html) - 1u, "", 0u, "https://capy.example/", 80,
        &policy, &st, &rep);
    CHECK(dl != NULL, "page still renders after loop budget stop");
    CHECK(rep.status == CAPY_JS_ERR_BUDGET_STEPS,
          "infinite loop interrupted by BUDGET_STEPS");
    CHECK(rep.steps_used == 300u, "step counter matches cap");
    CHECK(dl_has_text(dl, "Body OK"), "static content intact");
  }

  /* 3. Hostile JS fails inside sandbox without mutating DOM or crashing. */
  {
    static const char hostile_html[] =
        "<!doctype html><html><head><title>Untouched</title></head><body>"
        "<a id=\"lnk\" href=\"https://capy.example/\">Safe Link</a>"
        "<script>syscall(1);</script>"
        "<script>document.cookie;</script>"
        "<script>var l=document.getElementById(\"lnk\");"
        "l.setAttribute(\"href\",\"javascript:alert(1)\");</script>"
        "<script>eval(\"1+1\");</script>"
        "</body></html>";
    capyos_browser_default_js_policy(&policy);
    dl = capyos_browser_build_display_list_js(
        hostile_html, sizeof(hostile_html) - 1u, "", 0u,
        "https://capy.example/", 80, &policy, &st, &rep);
    CHECK(dl != NULL, "hostile page contained and rendered safely");
    CHECK(rep.status == CAPY_JS_ERR_SANDBOX, "hostile script blocked");
    CHECK(rep.sandbox_violations >= 4u, "all hostile attempts flagged");
    CHECK(rep.dom_mutations == 0u, "zero DOM mutations from hostile scripts");
    CHECK(capyos_browser_last_title(title, sizeof(title)) == 9u &&
              strcmp(title, "Untouched") == 0,
          "title preserved across hostile scripts");
  }

  /* 4. Capability restriction and ABI mismatch fail-closed. */
  {
    static const char html[] =
        "<html><head><title>Cap</title></head><body>"
        "<script>document.title=\"Denied\";</script></body></html>";
    capyos_browser_default_js_policy(&policy);
    policy.capabilities = CAPY_JS_CAP_READ_TITLE | CAPY_JS_CAP_GET_BY_ID;
    dl = capyos_browser_build_display_list_js(
        html, sizeof(html) - 1u, "", 0u, "https://capy.example/", 80, &policy,
        &st, &rep);
    CHECK(dl != NULL, "capability denial contained");
    CHECK(rep.status == CAPY_JS_ERR_CAPABILITY && rep.capability_denials == 1u,
          "write_title denied when capability omitted");

    policy.bridge_abi_version = 99u;
    dl = capyos_browser_build_display_list_js(
        html, sizeof(html) - 1u, "", 0u, "https://capy.example/", 80, &policy,
        &st, &rep);
    CHECK(dl == NULL && rep.status == CAPY_JS_ERR_ABI_MISMATCH,
          "wrong bridge ABI fails closed with NULL");
  }

  printf("[test_browser_js_dom] %d/%d checks passed\n", g_passes, g_runs);
  return (g_passes == g_runs) ? 0 : 1;
}

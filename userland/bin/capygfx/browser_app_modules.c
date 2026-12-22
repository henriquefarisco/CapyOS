/*
 * userland/bin/capygfx/browser_app_modules.c — P15b-2b adapter connecting
 * CapyBrowser's ES <script type="module"> runner (`capy_js2_mod_run`) to
 * CapyOS's CSP/mixed-content/SSRF/CORS-gated fetch runtime.
 *
 * `g_mod_graph` lives in .bss (never on the 64 KiB ring-3 stack).
 */
#include "capy_js2_mod_run.h"

static struct capy_mod_graph g_mod_graph;

int browser_app_run_modules(struct j2_vm *vm, const char *base_url,
                            j2_mod_fetch_fn fetch_fn,
                            j2_mod_allow_inline_fn allow_inline_fn,
                            void *cb_ctx) {
  if (!vm || !vm->doc) return 0;
  return j2_run_page_modules(vm, base_url, fetch_fn, allow_inline_fn, cb_ctx,
                             &g_mod_graph);
}

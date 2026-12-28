/*
 * userland/bin/capygfx/browser_app_modules.h
 *
 * P15b-2g (Etapa 16B): ES <script type="module"> runner, dynamic `import()`
 * resolver/cache, cooperative task/microtask/rAF scheduler slices (no UI
 * starvation), and structured runtime error log (never silently drop failed
 * scripts/resources or show stale page as loaded).
 *
 * Pure freestanding C11; large graph lives in .bss (never on 64 KiB stack).
 */
#ifndef CAPYOS_CAPYGFX_BROWSER_APP_MODULES_H
#define CAPYOS_CAPYGFX_BROWSER_APP_MODULES_H

#include <stddef.h>
#include <stdint.h>

#include "capy_js2_mod_run.h"

#define BROWSER_SCHED_MAX_TASKS      32u
#define BROWSER_SCHED_MAX_MICROTASKS 64u
#define BROWSER_SCHED_MAX_RAF        16u
#define BROWSER_RT_ERR_MAX           16u
#define BROWSER_RT_ERR_URL_MAX       160u
#define BROWSER_RT_ERR_MSG_MAX       128u

enum browser_sched_kind {
  BROWSER_SCHED_MACROTASK = 0,
  BROWSER_SCHED_MICROTASK = 1,
  BROWSER_SCHED_RAF       = 2
};

typedef void (*browser_sched_cb_fn)(void *ctx, uint64_t now_ms);

struct browser_sched_stats {
  uint32_t tasks_run;
  uint32_t microtasks_run;
  uint32_t raf_run;
  uint32_t deferred_slices;
  uint32_t canceled_stale;
  uint64_t max_slice_ms;
  size_t pending_total;
};

enum browser_rt_err_kind {
  BROWSER_ERR_NONE = 0,
  BROWSER_ERR_SCRIPT_FETCH,
  BROWSER_ERR_SCRIPT_RUNTIME,
  BROWSER_ERR_MODULE_LOAD,
  BROWSER_ERR_MODULE_EVAL,
  BROWSER_ERR_CSS_LOAD,
  BROWSER_ERR_IMAGE_LOAD,
  BROWSER_ERR_CSP_BLOCKED,
  BROWSER_ERR_CORS_BLOCKED,
  BROWSER_ERR_BUDGET_EXCEEDED,
  BROWSER_ERR_SANDBOX_BLOCKED
};

struct browser_rt_error_entry {
  enum browser_rt_err_kind kind;
  uint32_t nav_gen;
  int status_code;
  char url[BROWSER_RT_ERR_URL_MAX];
  char message[BROWSER_RT_ERR_MSG_MAX];
};

/* ---- ES Modules & Dynamic import() -------------------------------------- */

int browser_app_run_modules(struct j2_vm *vm, const char *base_url,
                            j2_mod_fetch_fn fetch_fn,
                            j2_mod_allow_inline_fn allow_inline_fn,
                            void *cb_ctx);

/* Dynamic import() consumer hook: resolves `specifier` against `base_url`,
 * caches single evaluation inside `g_mod_graph`, fetches via CSP/CORS-gated
 * `fetch_fn`, and NEVER falls back to executing as a classic script.
 * Returns 0 on success (cached or evaluated), -1 on error (recorded in log). */
int browser_mod_dynamic_import(struct j2_vm *vm, const char *base_url,
                               const char *specifier, j2_mod_fetch_fn fetch_fn,
                               void *cb_ctx, char *out_err, size_t out_err_cap);

uint16_t browser_mod_eval_count_url(const char *resolved_url);
uint32_t browser_mod_loaded_count(void);
uint32_t browser_mod_failed_count(void);

/* ---- Cooperative Task / Microtask / rAF Scheduler ----------------------- */

void browser_sched_init(uint32_t nav_gen);
void browser_sched_cancel_stale(uint32_t current_nav_gen);
int browser_sched_enqueue(enum browser_sched_kind kind, uint32_t nav_gen,
                          browser_sched_cb_fn fn, void *ctx);
/* Execute pending callbacks within `budget_ms` & `max_tasks` (leaves remaining
 * callbacks queued for next frame — never starves UI or drops callbacks). */
int browser_sched_run_slice(uint32_t budget_ms, uint32_t max_tasks,
                            uint64_t now_ms, void (*yield_fn)(void *),
                            void *yield_ctx);
size_t browser_sched_pending_count(void);
void browser_sched_get_stats(struct browser_sched_stats *out);

/* ---- Structured Error Reporting ----------------------------------------- */

void browser_rt_errors_reset(uint32_t nav_gen);
void browser_rt_error_record(enum browser_rt_err_kind kind, const char *url,
                             int status_code, const char *msg);
size_t browser_rt_error_count(void);
const struct browser_rt_error_entry *browser_rt_error_get(size_t idx);
size_t browser_rt_error_summary(char *out, size_t out_cap);

/* Shared CapyOS keycode -> DOM KeyboardEvent.key/keyCode mapper. */
void browser_rt_map_keycode(uint32_t keycode, char *key_name, size_t cap,
                            int *js_code);

/* P18b-c/P19b-2: Continuous PCM ring-buffer sink backed by SYS_AUDIO_STREAM.
 * Returns >= 0 on success, < 0 when unavailable (caller falls back cleanly). */
int browser_app_pcm_sink(const int16_t *pcm, uint32_t frames,
                         uint32_t sample_rate, uint32_t channels,
                         int muted, int paused, void *ctx);
void browser_app_pcm_close(void);

/* Wave 2 runtime adapters for CapyJS 2.0 extended fetch + MSE hooks. */
struct browser_fetch_header;
struct http_response;
int browser_rt_parse_headers_raw(const char *raw,
                                 struct browser_fetch_header *out,
                                 int max_out);
const char *browser_rt_serialize_resp_headers(const struct http_response *resp);
const char *browser_rt_media_can_play_cb(void *ctx, const char *mime);
void browser_rt_mse_reset(void);
int browser_rt_mse_lookup_blob(const char *blob_url, const uint8_t **out_bytes,
                               size_t *out_len, char *mime_out,
                               size_t mime_cap);
int browser_rt_mse_create_cb(void *ctx, uint32_t *out_id,
                             char *out_url, size_t url_cap);
int browser_rt_mse_is_supported_cb(void *ctx, const char *mime);
int browser_rt_mse_add_buf_cb(void *ctx, uint32_t src_id, const char *mime,
                              int *out_sb_idx);
int browser_rt_mse_append_cb(void *ctx, uint32_t src_id, int sb_idx,
                             const uint8_t *data, size_t len);
int browser_rt_mse_end_cb(void *ctx, uint32_t src_id);
int browser_rt_mse_revoke_cb(void *ctx, const char *blob_url);

/* Wave 3 runtime adapters: SHA-256, <video> DOM state, abort poll, CSP nonce. */
struct browser_fetch_ctx;
struct j2_media_state;
struct j2_fetch_req;
int browser_rt_sha256_cb(void *ctx, const uint8_t *data, size_t len,
                         uint8_t out[32]);
void browser_rt_set_media_ctx(const struct capy_dom_doc *doc,
                              const char *base_url);
int browser_rt_media_get_state_cb(void *ctx, uint32_t node_id,
                                  const char *src, struct j2_media_state *out);
void browser_rt_abort_poll_begin(struct browser_fetch_ctx *fetch,
                                 struct j2_vm *vm,
                                 const struct j2_fetch_req *req,
                                 uint64_t (*now_ms_fn)(void));
void browser_rt_abort_poll_end(struct browser_fetch_ctx *fetch);
int browser_rt_run_inline_scripts_csp(struct j2_vm *vm,
                                      struct browser_fetch_ctx *fetch,
                                      const char *page_url);

#endif /* CAPYOS_CAPYGFX_BROWSER_APP_MODULES_H */

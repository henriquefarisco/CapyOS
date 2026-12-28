/*
 * userland/bin/capygfx/browser_app_modules.c — P15b-2b/2g adapter connecting
 * CapyBrowser's ES <script type="module"> runner (`capy_js2_mod_run`),
 * dynamic `import()`, cooperative task/microtask/rAF scheduler slices, and
 * structured error reporting to CapyOS's gated fetch runtime.
 *
 * `g_mod_graph` lives in .bss (never on the 64 KiB ring-3 stack).
 */
#include "browser_app_modules.h"
#include "browser_fetch.h"
#include "browser_media.h"
#include "browser_media_mse.h"
#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
#include "browser_video.h"
#endif
#include "browser_navigation.h"
#include "drivers/input/keyboard_layout.h"
#if !defined(__STDC_HOSTED__) || (__STDC_HOSTED__ != 1)
#include <capylibc/capylibc.h>
#include "kernel/media_stream_abi.h"
#include <bearssl_hash.h>
#elif defined(CAPYOS_HAVE_BEARSSL)
#include <bearssl_hash.h>
#endif

static struct capy_mod_graph g_mod_graph;
static uint32_t g_mod_loaded_count;
static uint32_t g_mod_failed_count;

struct sched_item {
  uint8_t used;
  uint32_t nav_gen;
  browser_sched_cb_fn fn;
  void *ctx;
};

struct sched_ring {
  struct sched_item *items;
  size_t cap;
  size_t head;
  size_t tail;
  size_t count;
};

static struct sched_item g_macro_buf[BROWSER_SCHED_MAX_TASKS];
static struct sched_item g_micro_buf[BROWSER_SCHED_MAX_MICROTASKS];
static struct sched_item g_raf_buf[BROWSER_SCHED_MAX_RAF];
static struct sched_ring g_macro_q;
static struct sched_ring g_micro_q;
static struct sched_ring g_raf_q;
static uint32_t g_sched_nav_gen;
static struct browser_sched_stats g_sched_stats;

static struct browser_rt_error_entry g_errors[BROWSER_RT_ERR_MAX];
static size_t g_error_count;
static uint32_t g_error_nav_gen;

static void bm_copy(char *dst, size_t cap, const char *src) {
  size_t i = 0u;
  if (!dst || cap == 0u) return;
  if (!src) { dst[0] = '\0'; return; }
  while (src[i] && i + 1u < cap) { dst[i] = src[i]; i++; }
  dst[i] = '\0';
}

static size_t bm_append(char *dst, size_t cap, size_t pos, const char *src) {
  size_t i = 0u;
  if (!dst || !src || cap == 0u || pos >= cap) return pos;
  while (src[i] && pos + 1u < cap) dst[pos++] = src[i++];
  dst[pos] = '\0';
  return pos;
}

static size_t bm_append_u32(char *dst, size_t cap, size_t pos, uint32_t val) {
  char digits[16];
  int n = 0;
  if (val == 0u) {
    digits[n++] = '0';
  } else {
    while (val > 0u && n < 15) {
      digits[n++] = (char)('0' + (val % 10u));
      val /= 10u;
    }
  }
  while (n > 0 && pos + 1u < cap) dst[pos++] = digits[--n];
  if (pos < cap) dst[pos] = '\0';
  return pos;
}

static void bm_zero_ring(struct sched_ring *r, struct sched_item *buf,
                         size_t cap) {
  size_t i;
  r->items = buf;
  r->cap = cap;
  r->head = 0u;
  r->tail = 0u;
  r->count = 0u;
  for (i = 0u; i < cap; ++i) {
    buf[i].used = 0u;
    buf[i].nav_gen = 0u;
    buf[i].fn = NULL;
    buf[i].ctx = NULL;
  }
}

/* ---- Structured Error Reporting ----------------------------------------- */

void browser_rt_errors_reset(uint32_t nav_gen) {
  size_t i;
  g_error_count = 0u;
  g_error_nav_gen = nav_gen;
  for (i = 0u; i < BROWSER_RT_ERR_MAX; ++i) {
    g_errors[i].kind = BROWSER_ERR_NONE;
    g_errors[i].nav_gen = nav_gen;
    g_errors[i].status_code = 0;
    g_errors[i].url[0] = '\0';
    g_errors[i].message[0] = '\0';
  }
}

void browser_rt_error_record(enum browser_rt_err_kind kind, const char *url,
                             int status_code, const char *msg) {
  struct browser_rt_error_entry *e;
  if (kind == BROWSER_ERR_NONE) return;
  if (g_error_count < BROWSER_RT_ERR_MAX) {
    e = &g_errors[g_error_count++];
  } else {
    /* Keep first error + overwrite tail slot to avoid silent drop. */
    e = &g_errors[BROWSER_RT_ERR_MAX - 1u];
  }
  e->kind = kind;
  e->nav_gen = g_error_nav_gen;
  e->status_code = status_code;
  bm_copy(e->url, sizeof(e->url), url ? url : "");
  bm_copy(e->message, sizeof(e->message), (msg && msg[0]) ? msg : "erro de execucao");
}

size_t browser_rt_error_count(void) { return g_error_count; }

const struct browser_rt_error_entry *browser_rt_error_get(size_t idx) {
  if (idx >= g_error_count) return NULL;
  return &g_errors[idx];
}

size_t browser_rt_error_summary(char *out, size_t out_cap) {
  size_t pos = 0u;
  if (!out || out_cap == 0u) return 0u;
  out[0] = '\0';
  if (g_error_count == 0u) return 0u;
  pos = bm_append(out, out_cap, pos, "Carregado com ");
  pos = bm_append_u32(out, out_cap, pos, (uint32_t)g_error_count);
  pos = bm_append(out, out_cap, pos, " falha(s): ");
  pos = bm_append(out, out_cap, pos, g_errors[0].message);
  return pos;
}

/* ---- ES Modules & Dynamic import() -------------------------------------- */

int browser_app_run_modules(struct j2_vm *vm, const char *base_url,
                            j2_mod_fetch_fn fetch_fn,
                            j2_mod_allow_inline_fn allow_inline_fn,
                            void *cb_ctx) {
  int rc;
  size_t i;
  g_mod_loaded_count = 0u;
  g_mod_failed_count = 0u;
  if (!vm || !vm->doc) return 0;
  rc = j2_run_page_modules(vm, base_url, fetch_fn, allow_inline_fn, cb_ctx,
                           &g_mod_graph);
  if (rc < 0) {
    g_mod_failed_count++;
    browser_rt_error_record(BROWSER_ERR_MODULE_EVAL, base_url, 0,
                            "Falha fatal ao executar modulo ES");
    return rc;
  }
  g_mod_loaded_count = (uint32_t)rc;
  for (i = 0u; i < g_mod_graph.count && i < CAPY_MOD_MAX_MODULES; ++i) {
    if (g_mod_graph.entries[i].used &&
        g_mod_graph.entries[i].state == CAPY_MOD_ERROR) {
      g_mod_failed_count++;
      browser_rt_error_record(BROWSER_ERR_MODULE_LOAD,
                              g_mod_graph.entries[i].url,
                              g_mod_graph.entries[i].error_code,
                              "Erro ao carregar/ligar modulo ES");
    }
  }
  return rc;
}

struct dyn_import_ctx {
  struct j2_vm *vm;
  const char *src;
  size_t src_len;
  int eval_failed;
};

static int dyn_import_eval_cb(const char *url, void *ctx) {
  struct dyn_import_ctx *dc = (struct dyn_import_ctx *)ctx;
  struct j2_val rv;
  int ev_rc;
  (void)url;
  if (!dc || !dc->vm || !dc->src) return -1;
  dc->vm->last_error[0] = '\0';
  ev_rc = j2_eval(dc->vm, dc->src, dc->src_len, &rv);
  if ((ev_rc != 0 && !dc->vm->has_error) || (dc->vm->has_error && dc->vm->flow == 4)) {
    dc->eval_failed = 1;
    return -1;
  }
  j2_drain_microtasks(dc->vm);
  return 0;
}

int browser_mod_dynamic_import(struct j2_vm *vm, const char *base_url,
                               const char *specifier, j2_mod_fetch_fn fetch_fn,
                               void *cb_ctx, char *out_err,
                               size_t out_err_cap) {
  char resolved[CAPY_MOD_URL_MAX];
  const char *src = NULL;
  size_t src_len = 0u;
  struct dyn_import_ctx dc;
  int rc;
  if (out_err && out_err_cap > 0u) out_err[0] = '\0';
  if (!vm || !specifier || !specifier[0]) {
    bm_copy(out_err, out_err_cap, "Especificador import() invalido");
    browser_rt_error_record(BROWSER_ERR_MODULE_LOAD, specifier, -1,
                            "Especificador import() invalido");
    g_mod_failed_count++;
    return -1;
  }
  if (capy_mod_resolve_url(base_url ? base_url : "", specifier, resolved,
                           sizeof(resolved)) != 0) {
    bm_copy(out_err, out_err_cap, "Falha ao resolver URL de import()");
    browser_rt_error_record(BROWSER_ERR_MODULE_LOAD, specifier, -1,
                            "Falha ao resolver URL de import()");
    g_mod_failed_count++;
    return -1;
  }
  /* Already evaluated? Single evaluation guarantee per module URL. */
  if (capy_mod_eval_count(&g_mod_graph, resolved) > 0u) return 0;
  if (!fetch_fn || fetch_fn(cb_ctx, resolved, &src, &src_len) != 0 ||
      !src || src_len == 0u) {
    bm_copy(out_err, out_err_cap, "Modulo dinamico indisponivel ou bloqueado");
    browser_rt_error_record(BROWSER_ERR_MODULE_LOAD, resolved, -1,
                            "Modulo dinamico indisponivel ou bloqueado");
    g_mod_failed_count++;
    return -1;
  }
  if (capy_mod_register(&g_mod_graph, resolved) != 0) {
    bm_copy(out_err, out_err_cap, "Tabela de modulos lotada");
    browser_rt_error_record(BROWSER_ERR_BUDGET_EXCEEDED, resolved, -1,
                            "Tabela de modulos lotada");
    g_mod_failed_count++;
    return -1;
  }
  dc.vm = vm;
  dc.src = src;
  dc.src_len = src_len;
  dc.eval_failed = 0;
  rc = capy_mod_evaluate(&g_mod_graph, resolved, dyn_import_eval_cb, &dc);
  if (rc != 0 || dc.eval_failed) {
    bm_copy(out_err, out_err_cap, "Erro ao avaliar modulo dinamico");
    browser_rt_error_record(BROWSER_ERR_MODULE_EVAL, resolved, -1,
                            "Erro ao avaliar modulo dinamico");
    g_mod_failed_count++;
    return -1;
  }
  g_mod_loaded_count++;
  return 0;
}

uint16_t browser_mod_eval_count_url(const char *resolved_url) {
  return resolved_url ? capy_mod_eval_count(&g_mod_graph, resolved_url) : 0u;
}

uint32_t browser_mod_loaded_count(void) { return g_mod_loaded_count; }
uint32_t browser_mod_failed_count(void) { return g_mod_failed_count; }

/* ---- Cooperative Task / Microtask / rAF Scheduler ----------------------- */

static struct sched_ring *sched_pick_ring(enum browser_sched_kind kind) {
  if (kind == BROWSER_SCHED_MICROTASK) return &g_micro_q;
  if (kind == BROWSER_SCHED_RAF) return &g_raf_q;
  return &g_macro_q;
}

void browser_sched_init(uint32_t nav_gen) {
  bm_zero_ring(&g_macro_q, g_macro_buf, BROWSER_SCHED_MAX_TASKS);
  bm_zero_ring(&g_micro_q, g_micro_buf, BROWSER_SCHED_MAX_MICROTASKS);
  bm_zero_ring(&g_raf_q, g_raf_buf, BROWSER_SCHED_MAX_RAF);
  g_sched_nav_gen = nav_gen;
  g_sched_stats.tasks_run = 0u;
  g_sched_stats.microtasks_run = 0u;
  g_sched_stats.raf_run = 0u;
  g_sched_stats.deferred_slices = 0u;
  g_sched_stats.canceled_stale = 0u;
  g_sched_stats.max_slice_ms = 0u;
  g_sched_stats.pending_total = 0u;
}

static void sched_cancel_ring(struct sched_ring *r, uint32_t current_nav_gen) {
  size_t i;
  for (i = 0u; i < r->cap; ++i) {
    if (r->items[i].used && r->items[i].nav_gen != current_nav_gen) {
      r->items[i].used = 0u;
      r->items[i].fn = NULL;
      g_sched_stats.canceled_stale++;
    }
  }
}

void browser_sched_cancel_stale(uint32_t current_nav_gen) {
  g_sched_nav_gen = current_nav_gen;
  sched_cancel_ring(&g_macro_q, current_nav_gen);
  sched_cancel_ring(&g_micro_q, current_nav_gen);
  sched_cancel_ring(&g_raf_q, current_nav_gen);
}

int browser_sched_enqueue(enum browser_sched_kind kind, uint32_t nav_gen,
                          browser_sched_cb_fn fn, void *ctx) {
  struct sched_ring *r = sched_pick_ring(kind);
  struct sched_item *slot;
  if (!fn || !r->items || r->count >= r->cap) return -1;
  slot = &r->items[r->tail];
  slot->used = 1u;
  slot->nav_gen = nav_gen;
  slot->fn = fn;
  slot->ctx = ctx;
  r->tail = (r->tail + 1u) % r->cap;
  r->count++;
  return 0;
}

static int sched_pop(struct sched_ring *r, struct sched_item *out) {
  while (r->count > 0u) {
    struct sched_item *slot = &r->items[r->head];
    r->head = (r->head + 1u) % r->cap;
    r->count--;
    if (slot->used && slot->fn && slot->nav_gen == g_sched_nav_gen) {
      *out = *slot;
      slot->used = 0u;
      slot->fn = NULL;
      return 1;
    }
    slot->used = 0u;
    slot->fn = NULL;
  }
  return 0;
}

int browser_sched_run_slice(uint32_t budget_ms, uint32_t max_tasks,
                            uint64_t now_ms, void (*yield_fn)(void *),
                            void *yield_ctx) {
  uint32_t ran = 0u;
  uint64_t elapsed = 0u;
  struct sched_item it;
  int did_work = 0;
  size_t raf_limit = g_raf_q.count;
  if (!g_macro_q.items) browser_sched_init(g_sched_nav_gen);
  if (max_tasks == 0u) max_tasks = 8u;

  /* 1. Drain microtasks first within slice budget. */
  while (ran < max_tasks && sched_pop(&g_micro_q, &it)) {
    it.fn(it.ctx, now_ms);
    g_sched_stats.microtasks_run++;
    ran++;
    did_work = 1;
    if (yield_fn) yield_fn(yield_ctx);
    if (budget_ms > 0u && ran >= budget_ms) break;
  }

  /* 2. Run queued macrotasks up to max_tasks (never discard overflow). */
  while (ran < max_tasks && sched_pop(&g_macro_q, &it)) {
    it.fn(it.ctx, now_ms);
    g_sched_stats.tasks_run++;
    ran++;
    did_work = 1;
    if (yield_fn) yield_fn(yield_ctx);
    /* Checkpoint microtasks queued by this macrotask. */
    while (ran < max_tasks && sched_pop(&g_micro_q, &it)) {
      it.fn(it.ctx, now_ms);
      g_sched_stats.microtasks_run++;
      ran++;
    }
  }

  /* 3. Run at most the snapshot of current rAF callbacks (no infinite loop). */
  while (raf_limit > 0u && ran < max_tasks && sched_pop(&g_raf_q, &it)) {
    raf_limit--;
    it.fn(it.ctx, now_ms);
    g_sched_stats.raf_run++;
    ran++;
    did_work = 1;
    if (yield_fn) yield_fn(yield_ctx);
  }

  g_sched_stats.pending_total = browser_sched_pending_count();
  if (g_sched_stats.pending_total > 0u && ran >= max_tasks)
    g_sched_stats.deferred_slices++;
  elapsed = (uint64_t)ran;
  if (elapsed > g_sched_stats.max_slice_ms) g_sched_stats.max_slice_ms = elapsed;
  return did_work;
}

size_t browser_sched_pending_count(void) {
  return g_macro_q.count + g_micro_q.count + g_raf_q.count;
}

void browser_sched_get_stats(struct browser_sched_stats *out) {
  if (!out) return;
  g_sched_stats.pending_total = browser_sched_pending_count();
  *out = g_sched_stats;
}

void browser_rt_map_keycode(uint32_t keycode, char *key_name, size_t cap,
                            int *js_code) {
  const char *name = "";
  int kc = (int)keycode;
  if (keycode == KEY_UP) { name = "ArrowUp"; kc = 38; }
  else if (keycode == KEY_DOWN) { name = "ArrowDown"; kc = 40; }
  else if (keycode == KEY_LEFT) { name = "ArrowLeft"; kc = 37; }
  else if (keycode == KEY_RIGHT) { name = "ArrowRight"; kc = 39; }
  else if (keycode == '\r' || keycode == '\n') { name = "Enter"; kc = 13; }
  else if (keycode == 0x1bu) { name = "Escape"; kc = 27; }
  else if (keycode == ' ') { name = " "; kc = 32; }
  else if (keycode == '\b' || keycode == 0x7fu) { name = "Backspace"; kc = 8; }
  else if (keycode >= 0x20u && keycode <= 0x7eu) {
    if (cap >= 2u) { key_name[0] = (char)keycode; key_name[1] = '\0'; }
    if (keycode >= 'a' && keycode <= 'z') kc = (int)(keycode - 'a' + 'A');
    *js_code = kc;
    return;
  }
  bm_copy(key_name, cap, name);
  *js_code = kc;
}

/* ---- Continuous PCM sink over SYS_AUDIO_STREAM (graceful fallback) ------ */

#if !defined(__STDC_HOSTED__) || (__STDC_HOSTED__ != 1)
static int32_t g_pcm_sid = -1;
static uint32_t g_pcm_rate;
static uint32_t g_pcm_ch;
static uint32_t g_pcm_flags;
static int g_pcm_unavail;

static void pcm_req_init(struct capy_audio_stream_req *req, uint32_t op) {
  size_t i;
  uint8_t *p = (uint8_t *)req;
  for (i = 0u; i < sizeof(*req); ++i) p[i] = 0u;
  req->abi_version = CAPY_AUDIO_STREAM_ABI_VERSION;
  req->struct_size = (uint32_t)sizeof(*req);
  req->op = op;
  req->stream_id = g_pcm_sid;
}
#endif

void browser_app_pcm_close(void) {
#if !defined(__STDC_HOSTED__) || (__STDC_HOSTED__ != 1)
  if (g_pcm_sid >= 0) {
    struct capy_audio_stream_req req;
    pcm_req_init(&req, CAPY_AUDIO_STREAM_OP_CLOSE);
    (void)capy_audio_stream(&req);
    g_pcm_sid = -1;
    g_pcm_rate = 0u;
    g_pcm_ch = 0u;
    g_pcm_flags = 0u;
  }
#endif
}

int browser_app_pcm_sink(const int16_t *pcm, uint32_t frames,
                         uint32_t sample_rate, uint32_t channels,
                         int muted, int paused, void *ctx) {
  (void)ctx;
#if defined(__STDC_HOSTED__) && (__STDC_HOSTED__ == 1)
  (void)pcm; (void)frames; (void)sample_rate; (void)channels;
  (void)muted; (void)paused;
  return -1;
#else
  struct capy_audio_stream_req req;
  uint32_t want_flags = (paused ? CAPY_AUDIO_STREAM_FLAG_PAUSED : 0u) |
                        (muted ? CAPY_AUDIO_STREAM_FLAG_MUTED : 0u);
  uint32_t rate = sample_rate ? sample_rate : 48000u;
  uint32_t ch = (channels == 1u) ? 1u : 2u;
  if (g_pcm_unavail) return -1;
  if (g_pcm_sid >= 0 && (rate != g_pcm_rate || ch != g_pcm_ch))
    browser_app_pcm_close();
  if (g_pcm_sid < 0) {
    int64_t sid;
    if (paused && (!pcm || frames == 0u)) return 0;
    pcm_req_init(&req, CAPY_AUDIO_STREAM_OP_OPEN);
    req.sample_rate = rate;
    req.channels = ch;
    req.flags = 0u;
    sid = capy_audio_stream(&req);
    if (sid < 0) {
      g_pcm_unavail = 1;
      return -1;
    }
    g_pcm_sid = (int32_t)sid;
    g_pcm_rate = rate;
    g_pcm_ch = ch;
    g_pcm_flags = 0u;
  }
  if ((want_flags ^ g_pcm_flags) & CAPY_AUDIO_STREAM_FLAG_MUTED) {
    pcm_req_init(&req, CAPY_AUDIO_STREAM_OP_MUTE);
    req.flags = want_flags & CAPY_AUDIO_STREAM_FLAG_MUTED;
    (void)capy_audio_stream(&req);
  }
  if ((want_flags ^ g_pcm_flags) & CAPY_AUDIO_STREAM_FLAG_PAUSED) {
    pcm_req_init(&req, CAPY_AUDIO_STREAM_OP_PAUSE);
    req.flags = want_flags & CAPY_AUDIO_STREAM_FLAG_PAUSED;
    (void)capy_audio_stream(&req);
  }
  g_pcm_flags = want_flags;
  if (pcm && frames > 0u) {
    uint32_t chunk = frames;
    if (chunk > CAPY_AUDIO_STREAM_MAX_WRITE_FRAMES)
      chunk = CAPY_AUDIO_STREAM_MAX_WRITE_FRAMES;
    pcm_req_init(&req, CAPY_AUDIO_STREAM_OP_WRITE);
    req.flags = 0u;
    req.sample_rate = rate;
    req.channels = ch;
    req.frames = chunk;
    req.pcm_ptr = (uint64_t)(uintptr_t)pcm;
    if (capy_audio_stream(&req) < 0) return -1;
  }
  return 0;
#endif
}

/* ---- Wave 2 extended fetch headers + MSE hook adapters ------------------ */

#define RT_HDR_ADAPT_MAX 16
static char g_rt_req_hname[RT_HDR_ADAPT_MAX][64];
static char g_rt_req_hval[RT_HDR_ADAPT_MAX][512];
static char g_rt_resp_hdrs_raw[8192];

static int bm_eq_ci(const char *a, const char *b) {
  size_t i = 0u;
  while (a[i] && b[i]) {
    char ca = (a[i] >= 'A' && a[i] <= 'Z') ? (char)(a[i] + 32) : a[i];
    char cb = (b[i] >= 'A' && b[i] <= 'Z') ? (char)(b[i] + 32) : b[i];
    if (ca != cb) return 0;
    i++;
  }
  return a[i] == b[i];
}

static int bm_is_forbidden_req_hdr(const char *name) {
  return bm_eq_ci(name, "host") || bm_eq_ci(name, "cookie") ||
         bm_eq_ci(name, "origin") || bm_eq_ci(name, "referer") ||
         bm_eq_ci(name, "content-length") ||
         bm_eq_ci(name, "transfer-encoding") || bm_eq_ci(name, "connection");
}

int browser_rt_parse_headers_raw(const char *raw,
                                 struct browser_fetch_header *out,
                                 int max_out) {
  int count = 0;
  const char *p = raw;
  if (!raw || !out || max_out <= 0) return 0;
  if (max_out > RT_HDR_ADAPT_MAX) max_out = RT_HDR_ADAPT_MAX;
  while (*p && count < max_out) {
    size_t ni = 0u, vi = 0u;
    while (*p == '\r' || *p == '\n' || *p == ' ' || *p == '\t') p++;
    if (!*p) break;
    while (*p && *p != ':' && *p != '\r' && *p != '\n') {
      if (ni + 1u < sizeof(g_rt_req_hname[0])) g_rt_req_hname[count][ni++] = *p;
      p++;
    }
    while (ni > 0u && (g_rt_req_hname[count][ni - 1u] == ' ' ||
                       g_rt_req_hname[count][ni - 1u] == '\t')) ni--;
    g_rt_req_hname[count][ni] = '\0';
    if (*p != ':') {
      while (*p && *p != '\r' && *p != '\n') p++;
      continue;
    }
    p++;
    while (*p == ' ' || *p == '\t') p++;
    while (*p && *p != '\r' && *p != '\n') {
      if (vi + 1u < sizeof(g_rt_req_hval[0])) g_rt_req_hval[count][vi++] = *p;
      p++;
    }
    while (vi > 0u && (g_rt_req_hval[count][vi - 1u] == ' ' ||
                       g_rt_req_hval[count][vi - 1u] == '\t')) vi--;
    g_rt_req_hval[count][vi] = '\0';
    if (ni > 0u && vi > 0u && !bm_is_forbidden_req_hdr(g_rt_req_hname[count])) {
      out[count].name = g_rt_req_hname[count];
      out[count].value = g_rt_req_hval[count];
      count++;
    }
  }
  return count;
}

const char *browser_rt_serialize_resp_headers(const struct http_response *resp) {
  size_t pos = 0u;
  uint32_t i;
  g_rt_resp_hdrs_raw[0] = '\0';
  if (!resp) return NULL;
  for (i = 0u; i < resp->header_count && i < HTTP_MAX_HEADERS; ++i) {
    if (!resp->headers[i].name[0]) continue;
    pos = bm_append(g_rt_resp_hdrs_raw, sizeof(g_rt_resp_hdrs_raw), pos,
                    resp->headers[i].name);
    pos = bm_append(g_rt_resp_hdrs_raw, sizeof(g_rt_resp_hdrs_raw), pos, ": ");
    pos = bm_append(g_rt_resp_hdrs_raw, sizeof(g_rt_resp_hdrs_raw), pos,
                    resp->headers[i].value);
    pos = bm_append(g_rt_resp_hdrs_raw, sizeof(g_rt_resp_hdrs_raw), pos, "\r\n");
  }
  return pos > 0u ? g_rt_resp_hdrs_raw : NULL;
}

const char *browser_rt_media_can_play_cb(void *ctx, const char *mime) {
  (void)ctx; return browser_media_can_play_type(mime);
}
void browser_rt_mse_reset(void) { mse_registry_init(); }
int browser_rt_mse_lookup_blob(const char *blob_url, const uint8_t **out_bytes,
                               size_t *out_len, char *mime_out, size_t mime_cap) {
  return mse_provider_lookup(blob_url, out_bytes, out_len, mime_out, mime_cap);
}
int browser_rt_mse_create_cb(void *ctx, uint32_t *out_id, char *out_url, size_t url_cap) {
  (void)ctx; return mse_source_create(out_id, out_url, url_cap);
}
int browser_rt_mse_is_supported_cb(void *ctx, const char *mime) {
  (void)ctx; return browser_media_is_type_supported(mime);
}
int browser_rt_mse_add_buf_cb(void *ctx, uint32_t src_id, const char *mime, int *out_sb_idx) {
  (void)ctx; return mse_source_add_buffer(src_id, mime, MSE_BUF_DEFAULT_CAP, out_sb_idx);
}
int browser_rt_mse_append_cb(void *ctx, uint32_t src_id, int sb_idx,
                             const uint8_t *data, size_t len) {
  int rc = mse_sb_append_buffer(src_id, sb_idx, data, len, 0.0);
  (void)ctx;
#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
  if (rc == 0) {
    struct mse_media_source *ms = mse_source_lookup(src_id);
    if (ms && sb_idx >= 0 && (size_t)sb_idx < ms->buffer_count) {
      struct mse_source_buffer *sb = &ms->buffers[sb_idx];
      struct capyos_video_info info;
      if (sb->bytes && sb->len > 0u && capyos_video_probe(sb->bytes, sb->len, &info) == 0 && info.frame_count > 0u) {
        double d = (info.fps_num > 0u && info.fps_den > 0u)
                       ? ((double)info.frame_count * (double)info.fps_den) / (double)info.fps_num
                       : ((double)info.frame_count * 0.066);
        sb->duration_sec = d; sb->buffered_start_s = 0.0; sb->buffered_end_s = d;
      }
    }
  }
#endif
  return rc;
}
int browser_rt_mse_end_cb(void *ctx, uint32_t src_id) { (void)ctx; return mse_source_end_of_stream(src_id); }
int browser_rt_mse_revoke_cb(void *ctx, const char *blob_url) { (void)ctx; return mse_source_revoke_url(blob_url); }

/* ---- Wave 3 runtime adapters: SHA-256, media state, abort poll, nonce --- */

int browser_rt_sha256_cb(void *ctx, const uint8_t *data, size_t len,
                         uint8_t out[32]) {
  (void)ctx;
  if (!out || (!data && len > 0u)) return -1;
#if !defined(__STDC_HOSTED__) || (__STDC_HOSTED__ != 1) || defined(CAPYOS_HAVE_BEARSSL)
  {
    br_sha256_context sctx;
    br_sha256_init(&sctx);
    if (len > 0u) br_sha256_update(&sctx, data, len);
    br_sha256_out(&sctx, out);
    return 0;
  }
#else
  (void)data; (void)len;
  return -1;
#endif
}

static int bm_eq_ci_n(const char *a, size_t alen, const char *lit) {
  size_t i = 0u;
  while (i < alen && lit[i]) {
    char ca = (a[i] >= 'A' && a[i] <= 'Z') ? (char)(a[i] + 32) : a[i];
    char cb = (lit[i] >= 'A' && lit[i] <= 'Z') ? (char)(lit[i] + 32) : lit[i];
    if (ca != cb) return 0;
    i++;
  }
  return i == alen && lit[i] == '\0';
}

static void bm_copy_n(char *dst, size_t cap, const char *src, size_t len) {
  size_t i = 0u;
  if (!dst || cap == 0u) return;
  while (src && i < len && i + 1u < cap) { dst[i] = src[i]; i++; }
  dst[i] = '\0';
}

/* Note: ctx is `struct rt_ctx *` passed via j2_hooks.user_ctx; we inspect the
 * active VM page_url via a small helper set by browser_rt_start_page or use
 * `g_rt_media_vm` set during start/tick? Better: store page_url in a tiny
 * `.bss` mirror inside `browser_rt_media_get_state_cb`? No, we pass the VM
 * base URL via `browser_rt_abort_poll_begin` / keep `g_rt_page_url` mirror! */
static const struct capy_dom_doc *g_rt_media_doc;
static char g_rt_media_base_url[BROWSER_NAVIGATION_URL_MAX];

void browser_rt_set_media_ctx(const struct capy_dom_doc *doc,
                              const char *base_url) {
  g_rt_media_doc = doc;
  bm_copy(g_rt_media_base_url, sizeof(g_rt_media_base_url), base_url);
}

int browser_rt_media_get_state_cb(void *ctx, uint32_t node_id,
                                  const char *src, struct j2_media_state *out) {
  char raw[BROWSER_NAVIGATION_URL_MAX];
  char resolved[BROWSER_NAVIGATION_URL_MAX];
  const char *lookup = src;
  (void)ctx;
  if (!out) return 0;
  raw[0] = '\0';
  if ((!lookup || !lookup[0]) && g_rt_media_doc &&
      node_id < g_rt_media_doc->node_count) {
    size_t c = g_rt_media_doc->nodes[node_id].first_child;
    while (c != CAPY_DOM_NONE && c < g_rt_media_doc->node_count) {
      const struct capy_dom_node *cn = &g_rt_media_doc->nodes[c];
      size_t off = 0u, len = 0u;
      if (cn->type == CAPY_DOM_ELEMENT && bm_eq_ci(cn->name, "source") &&
          capy_dom_find_attr(g_rt_media_doc, cn, "src", &off, &len) &&
          off <= g_rt_media_doc->string_len &&
          len <= g_rt_media_doc->string_len - off) {
        bm_copy_n(raw, sizeof(raw), g_rt_media_doc->strings + off, len);
        lookup = raw;
        break;
      }
      c = cn->next_sibling;
    }
  }
  if (lookup && lookup[0] && g_rt_media_base_url[0] &&
      browser_navigation_resolve_redirect(g_rt_media_base_url, lookup,
                                          resolved, sizeof(resolved)) >= 0 &&
      resolved[0]) {
    lookup = resolved;
  }
  return browser_media_get_js_state(lookup, &out->ready_state,
                                    &out->current_time, &out->duration,
                                    &out->video_width, &out->video_height,
                                    &out->error_code, &out->buffered_start,
                                    &out->buffered_end, &out->has_buffered);
}

struct bm_abort_poll_state {
  struct j2_vm *vm;
  const struct j2_fetch_req *req;
  uint64_t (*now_ms_fn)(void);
  uint64_t last_pump_ms;
  int busy;
};

static struct bm_abort_poll_state g_abort_poll;

static int bm_abort_poll_cb(void *ctx) {
  struct bm_abort_poll_state *ps = (struct bm_abort_poll_state *)ctx;
  uint64_t now_ms;
  if (!ps || !ps->req || ps->busy) return 0;
  if (ps->req->is_aborted && ps->req->is_aborted(ps->req->sig_ctx)) return 1;
  if (!ps->vm || !ps->now_ms_fn) return 0;
  now_ms = ps->now_ms_fn();
  if (ps->last_pump_ms == 0u || now_ms < ps->last_pump_ms ||
      (now_ms - ps->last_pump_ms) >= 15u) {
    ps->last_pump_ms = now_ms;
    ps->busy = 1;
    (void)j2_pump_timers_abort(ps->vm, now_ms);
    ps->busy = 0;
  }
  return (ps->req->is_aborted && ps->req->is_aborted(ps->req->sig_ctx)) ? 1 : 0;
}

void browser_rt_abort_poll_begin(struct browser_fetch_ctx *fetch,
                                 struct j2_vm *vm,
                                 const struct j2_fetch_req *req,
                                 uint64_t (*now_ms_fn)(void)) {
  if (!fetch) return;
  g_abort_poll.vm = vm;
  g_abort_poll.req = req;
  g_abort_poll.now_ms_fn = now_ms_fn;
  g_abort_poll.last_pump_ms = now_ms_fn ? now_ms_fn() : 0u;
  g_abort_poll.busy = 0;
  if (req && req->is_aborted)
    browser_fetch_set_poll_cb(fetch, bm_abort_poll_cb, &g_abort_poll);
  else
    browser_fetch_set_poll_cb(fetch, NULL, NULL);
}

void browser_rt_abort_poll_end(struct browser_fetch_ctx *fetch) {
  if (fetch) browser_fetch_set_poll_cb(fetch, NULL, NULL);
  g_abort_poll.vm = NULL;
  g_abort_poll.req = NULL;
  g_abort_poll.now_ms_fn = NULL;
  g_abort_poll.busy = 0;
}

static size_t g_script_walk_stack[256];

static int bm_script_type_is_classic_js(const struct capy_dom_doc *doc,
                                        const struct capy_dom_node *nd) {
  size_t off = 0u, len = 0u;
  const char *t;
  if (!capy_dom_find_attr(doc, nd, "type", &off, &len) || len == 0u) return 1;
  if (off > doc->string_len || len > doc->string_len - off) return 0;
  t = doc->strings + off;
  while (len > 0u && (*t == ' ' || *t == '\t')) { t++; len--; }
  while (len > 0u && (t[len - 1u] == ' ' || t[len - 1u] == '\t')) len--;
  if (len == 0u) return 1;
  return bm_eq_ci_n(t, len, "text/javascript") ||
         bm_eq_ci_n(t, len, "application/javascript") ||
         bm_eq_ci_n(t, len, "text/ecmascript") ||
         bm_eq_ci_n(t, len, "application/ecmascript");
}

static uint64_t bm_inline_now_ms(void) {
#if !defined(__STDC_HOSTED__) || (__STDC_HOSTED__ == 0)
  uint64_t us = capy_clock_monotonic_us();
  return us > 0u ? (us / 1000u) : 0u;
#else
  return g_abort_poll.now_ms_fn ? g_abort_poll.now_ms_fn() : 0u;
#endif
}

int browser_rt_run_inline_scripts_csp(struct j2_vm *vm, struct browser_fetch_ctx *fetch, const char *page_url) {
  size_t sp = 0u, total_steps = 0u;
  int ran = 0;
  uint64_t start_ms = bm_inline_now_ms();
  if (!vm || !vm->doc || vm->doc->node_count == 0u) return 0;
  g_script_walk_stack[sp++] = vm->doc->root;
  while (sp > 0u) {
    size_t idx = g_script_walk_stack[--sp];
    const struct capy_dom_node *nd;
    if (idx >= vm->doc->node_count) continue;
    nd = &vm->doc->nodes[idx];
    if (nd->type == CAPY_DOM_ELEMENT && (bm_eq_ci(nd->name, "template") || bm_eq_ci(nd->name, "noscript"))) continue;
    if (nd->type == CAPY_DOM_ELEMENT && bm_eq_ci(nd->name, "script")) {
      size_t off = 0u, len = 0u;
      if (!capy_dom_find_attr(vm->doc, nd, "src", &off, &len) &&
          !capy_dom_find_attr(vm->doc, nd, "nomodule", &off, &len) &&
          bm_script_type_is_classic_js(vm->doc, nd)) {
        int allowed = (!fetch || http_csp_allow_inline_script(&fetch->csp));
        if (!allowed && capy_dom_find_attr(vm->doc, nd, "nonce", &off, &len) &&
            off <= vm->doc->string_len && len <= vm->doc->string_len - off) {
          char nonce[HTTP_CSP_NONCE_MAX];
          if (len > 0u && len < sizeof(nonce)) {
            bm_copy_n(nonce, sizeof(nonce), vm->doc->strings + off, len);
            allowed = http_csp_allow_inline_script_nonce(&fetch->csp, nonce);
          }
        }
        if (allowed) {
          size_t c = nd->first_child;
          uint64_t now_ms = bm_inline_now_ms();
          if (total_steps >= 1500000u ||
              (start_ms > 0u && now_ms >= start_ms && (now_ms - start_ms) >= 2500u)) {
            browser_rt_error_record(BROWSER_ERR_BUDGET_EXCEEDED, page_url, 0, "Orcamento de scripts inline esgotado");
            break;
          }
          if (vm->hooks.yield) vm->hooks.yield(vm->hooks.user_ctx);
          vm->steps = 0u; vm->flow = 0; vm->has_error = 0; vm->last_error[0] = '\0';
          while (c != CAPY_DOM_NONE && c < vm->doc->node_count) {
            const struct capy_dom_node *cn = &vm->doc->nodes[c];
            if (cn->type == CAPY_DOM_TEXT && cn->text_len > 0u &&
                cn->text_off <= vm->doc->string_len && cn->text_len <= vm->doc->string_len - cn->text_off) {
              int ev_rc = j2_eval(vm, vm->doc->strings + cn->text_off, cn->text_len, NULL);
              total_steps += vm->steps;
              if ((ev_rc != 0 && !vm->has_error) || (vm->has_error && vm->flow == 4))
                browser_rt_error_record(BROWSER_ERR_SCRIPT_RUNTIME, page_url, 0,
                                        vm->last_error[0] ? vm->last_error : "Excecao nao capturada");
              ran++;
            }
            c = cn->next_sibling;
          }
        } else {
          if (fetch) fetch->privacy.csp_blocked++;
          browser_rt_error_record(BROWSER_ERR_CSP_BLOCKED, page_url, 0,
                                  "Script inline bloqueado por CSP");
        }
      }
      continue;
    }
    {
      size_t start = sp, c = nd->first_child;
      while (c != CAPY_DOM_NONE && c < vm->doc->node_count && sp < 256u) {
        g_script_walk_stack[sp++] = c;
        c = vm->doc->nodes[c].next_sibling;
      }
      /* Reverse pushed siblings so DFS visits document order. */
      if (sp > start + 1u) {
        size_t a = start, b = sp - 1u;
        while (a < b) {
          size_t tmp = g_script_walk_stack[a];
          g_script_walk_stack[a++] = g_script_walk_stack[b];
          g_script_walk_stack[b--] = tmp;
        }
      }
    }
  }
  j2_drain_microtasks(vm);
  return ran;
}

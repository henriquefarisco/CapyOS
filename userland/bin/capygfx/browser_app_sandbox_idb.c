/*
 * userland/bin/capygfx/browser_app_sandbox_idb.c
 *
 * P16b-3 (Etapa 16B): Runtime glue for nested sandboxed iframes,
 * postMessage targetOrigin routing, focus routing, and origin-scoped
 * transactional IndexedDB with strict in-memory private mode.
 */
#include "browser_app_sandbox_idb.h"
#include "capy_js2.h"

#if defined(__STDC_HOSTED__) && (__STDC_HOSTED__ == 1)
#include <stdlib.h>
#define SBX_HOST_BUILD 1
#else
#include <capylibc/capylibc.h>
#define SBX_HOST_BUILD 0
#endif

static struct browser_frame_entry g_frames[CAPY_FRAMES_MAX];
static size_t g_frame_count;
static uint32_t g_next_frame_id = 1u;
static uint32_t g_focused_frame_id;
static struct capy_pm_queue g_pm_queue;
static uint32_t g_pm_src_fid[CAPY_PM_MAX_QUEUE];
static browser_frame_fetch_fn g_frame_fetch_cb;
static void *g_frame_fetch_ctx;

/* Lazily allocated bulk engines (keeps .bss and ring-3 stack small). */
struct browser_live_frame {
  uint8_t used, fetched, loaded, failed, load_fired;
  uint32_t frame_id;
  size_t dom_node;
  int http_status;
  uint32_t bg_argb, fg_argb;
  char src[BROWSER_NAVIGATION_URL_MAX];
  char text[CAPY_LIVE_IFRAME_TEXT_MAX];
  size_t text_len;
  char html[CAPY_LIVE_IFRAME_HTML_MAX];
  size_t html_len;
};
struct browser_frame_vm {
  struct capy_dom_doc doc;
  struct j2_vm vm;
  uint8_t js_init;
  uint32_t frame_id;
  size_t dom_node;
};
static struct browser_live_frame *g_live_frames;
static struct browser_frame_vm *g_frame_vms[CAPY_LIVE_IFRAMES_MAX];
static char g_frames_sbx_buf[256];
static char g_frames_raw_src[BROWSER_NAVIGATION_URL_MAX];
static char g_frames_resolved[BROWSER_NAVIGATION_URL_MAX];

static char sbx_rt_lower(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static int sbx_rt_eq_ci_range(const char *s, size_t len, const char *lit) {
  size_t i = 0u;
  if (!s || !lit) return 0;
  while (i < len && lit[i]) {
    if (sbx_rt_lower(s[i]) != sbx_rt_lower(lit[i])) return 0;
    i++;
  }
  return i == len && lit[i] == '\0';
}

static int sbx_rt_eq_c(const char *a, const char *b) {
  size_t i = 0u;
  if (!a || !b) return 0;
  while (a[i] && b[i]) {
    if (a[i] != b[i]) return 0;
    i++;
  }
  return a[i] == b[i];
}

static void sbx_rt_copy(char *dst, size_t cap, const char *src) {
  size_t i = 0u;
  if (!dst || cap == 0u) return;
  if (!src) { dst[0] = '\0'; return; }
  while (src[i] && i + 1u < cap) { dst[i] = src[i]; i++; }
  dst[i] = '\0';
}

static void sbx_rt_copy_n(char *dst, size_t cap, const char *src, size_t len) {
  size_t i = 0u;
  if (!dst || cap == 0u) return;
  while (src && i < len && i + 1u < cap) { dst[i] = src[i]; i++; }
  dst[i] = '\0';
}

static void sbx_rt_origin_from_url(const char *url, const char *fallback,
                                   char *out, size_t out_cap) {
  size_t i = 0u, pos = 0u;
  if (!out || out_cap == 0u) return;
  out[0] = '\0';
  if (!url || !url[0]) {
    sbx_rt_copy(out, out_cap, fallback && fallback[0] ? fallback : "null");
    return;
  }
  while (url[i] && !(url[i] == ':' && url[i + 1u] == '/' && url[i + 2u] == '/'))
    i++;
  if (!url[i]) {
    sbx_rt_copy(out, out_cap, fallback && fallback[0] ? fallback : "null");
    return;
  }
  i += 3u;
  while (url[i] && url[i] != '/' && url[i] != '?' && url[i] != '#') i++;
  if (i == 0u || i + 1u > out_cap) {
    sbx_rt_copy(out, out_cap, "null");
    return;
  }
  while (pos < i && pos + 1u < out_cap) {
    out[pos] = sbx_rt_lower(url[pos]);
    pos++;
  }
  out[pos] = '\0';
}

static void sbx_rt_zero(void *p, size_t n) {
  uint8_t *b = (uint8_t *)p;
  for (size_t i = 0u; i < n; ++i) b[i] = 0u;
}

/* ---- Nested Iframe Sandbox & postMessage -------------------------------- */

void browser_frames_reset(const char *top_url, const char *top_origin) {
  sbx_rt_zero(g_frames, sizeof(g_frames));
  browser_frames_clear_live();
  g_frame_count = 0u;
  g_next_frame_id = 1u;
  g_focused_frame_id = 0u;
  browser_pm_queue_init(&g_pm_queue);

  g_frames[0].used = 1u;
  g_frames[0].is_top = 1u;
  g_frames[0].focused = 1u;
  g_frames[0].frame_id = 0u;
  g_frames[0].parent_frame_id = 0u;
  g_frames[0].dom_node = CAPY_DOM_NONE;
  g_frames[0].sbx_flags = 0u;
  sbx_rt_copy(g_frames[0].src, sizeof(g_frames[0].src), top_url ? top_url : "");
  if (top_origin && top_origin[0]) {
    sbx_rt_copy(g_frames[0].doc_origin, sizeof(g_frames[0].doc_origin),
                top_origin);
  } else {
    sbx_rt_origin_from_url(top_url, "null", g_frames[0].doc_origin,
                           sizeof(g_frames[0].doc_origin));
  }
  sbx_rt_copy(g_frames[0].effective_origin,
              sizeof(g_frames[0].effective_origin), g_frames[0].doc_origin);
  g_frame_count = 1u;
}

static void frames_walk_dom(const struct capy_dom_doc *doc, size_t node_idx,
                            uint32_t parent_fid, uint32_t parent_sbx,
                            const char *parent_origin, const char *base_url,
                            uint8_t depth) {
  size_t child;
  if (!doc || node_idx >= doc->node_count || depth > CAPY_FRAMES_MAX_DEPTH)
    return;
  if (g_frame_count >= CAPY_FRAMES_MAX) return;
  child = doc->nodes[node_idx].first_child;
  while (child != CAPY_DOM_NONE && child < doc->node_count) {
    const struct capy_dom_node *nd = &doc->nodes[child];
    uint32_t next_fid = parent_fid;
    uint32_t next_sbx = parent_sbx;
    const char *next_orig = parent_origin;
    uint8_t next_depth = depth;

    if (nd->type == CAPY_DOM_ELEMENT &&
        sbx_rt_eq_ci_range(nd->name, 6u, "iframe") && nd->name[6] == '\0' &&
        g_frame_count < CAPY_FRAMES_MAX) {
      struct browser_frame_entry *fe = &g_frames[g_frame_count++];
      size_t soff = 0u, slen = 0u, xoff = 0u, xlen = 0u;
      uint32_t own_sbx = 0u;
      int has_sbx = 0;

      sbx_rt_zero(fe, sizeof(*fe));
      fe->used = 1u;
      fe->frame_id = g_next_frame_id++;
      fe->parent_frame_id = parent_fid;
      fe->dom_node = child;
      fe->depth = (uint8_t)(depth + 1u);

      if (capy_dom_find_attr(doc, nd, "sandbox", &xoff, &xlen)) {
        has_sbx = 1;
        sbx_rt_copy_n(g_frames_sbx_buf, sizeof(g_frames_sbx_buf),
                      doc->strings + xoff, xlen);
        own_sbx = browser_sandbox_parse(has_sbx, g_frames_sbx_buf);
      }
      /* Nested iframes inherit parent sandbox restrictions monotonically. */
      if ((parent_sbx & CAPY_SBX_PRESENT) != 0u) {
        if (has_sbx) {
          fe->sbx_flags = CAPY_SBX_PRESENT | (parent_sbx & own_sbx);
        } else {
          fe->sbx_flags = parent_sbx;
        }
      } else {
        fe->sbx_flags = own_sbx;
      }

      if (capy_dom_find_attr(doc, nd, "src", &soff, &slen) && slen > 0u) {
        sbx_rt_copy_n(g_frames_raw_src, sizeof(g_frames_raw_src),
                      doc->strings + soff, slen);
        if (base_url &&
            browser_navigation_resolve_redirect(base_url, g_frames_raw_src,
                                                g_frames_resolved,
                                                sizeof(g_frames_resolved)) >= 0) {
          sbx_rt_copy(fe->src, sizeof(fe->src), g_frames_resolved);
        } else {
          sbx_rt_copy(fe->src, sizeof(fe->src), g_frames_raw_src);
        }
      }
      sbx_rt_origin_from_url(fe->src, parent_origin, fe->doc_origin,
                             sizeof(fe->doc_origin));
      if (browser_sandbox_effective_origin(fe->sbx_flags, fe->doc_origin,
                                           fe->effective_origin,
                                           sizeof(fe->effective_origin)) != 0) {
        sbx_rt_copy(fe->effective_origin, sizeof(fe->effective_origin), "null");
      }
      /* Parent opaque origin propagates down to nested children. */
      if (sbx_rt_eq_c(parent_origin, "null")) {
        sbx_rt_copy(fe->effective_origin, sizeof(fe->effective_origin), "null");
      }
      next_fid = fe->frame_id;
      next_sbx = fe->sbx_flags;
      next_orig = fe->effective_origin;
      next_depth = fe->depth;
    }
    frames_walk_dom(doc, child, next_fid, next_sbx, next_orig, base_url,
                    next_depth);
    child = nd->next_sibling;
  }
}

size_t browser_frames_discover(const struct capy_dom_doc *doc,
                               const char *base_url, const char *doc_origin) {
  browser_frames_reset(base_url, doc_origin);
  if (!doc || doc->node_count == 0u) return g_frame_count;
  frames_walk_dom(doc, 0u, 0u, 0u, g_frames[0].effective_origin, base_url, 0u);
  return g_frame_count;
}

const struct browser_frame_entry *browser_frames_find_by_dom(size_t dom_node) {
  size_t i;
  if (dom_node == CAPY_DOM_NONE) return NULL;
  for (i = 1u; i < g_frame_count; ++i) {
    if (g_frames[i].used && g_frames[i].dom_node == dom_node) return &g_frames[i];
  }
  return NULL;
}

const struct browser_frame_entry *browser_frames_find_by_id(uint32_t frame_id) {
  size_t i;
  for (i = 0u; i < g_frame_count; ++i) {
    if (g_frames[i].used && g_frames[i].frame_id == frame_id) return &g_frames[i];
  }
  return NULL;
}

size_t browser_frames_count(void) { return g_frame_count; }

int browser_frames_focus_node(size_t dom_node) {
  size_t i;
  int found = 0;
  for (i = 0u; i < g_frame_count; ++i) {
    if (g_frames[i].used && g_frames[i].dom_node == dom_node &&
        dom_node != CAPY_DOM_NONE) {
      g_frames[i].focused = 1u;
      g_focused_frame_id = g_frames[i].frame_id;
      found = 1;
    } else {
      g_frames[i].focused = 0u;
    }
  }
  if (!found && g_frame_count > 0u) {
    g_frames[0].focused = 1u;
    g_focused_frame_id = 0u;
  }
  return found;
}

void browser_frames_blur(void) {
  size_t i;
  for (i = 0u; i < g_frame_count; ++i) g_frames[i].focused = 0u;
  if (g_frame_count > 0u) g_frames[0].focused = 1u;
  g_focused_frame_id = 0u;
}

uint32_t browser_frames_focused_id(void) { return g_focused_frame_id; }

const struct browser_frame_entry *browser_frames_focused_entry(void) {
  return browser_frames_find_by_id(g_focused_frame_id);
}

int browser_frames_allows_script(size_t dom_node) {
  const struct browser_frame_entry *fe = browser_frames_find_by_dom(dom_node);
  return fe ? browser_sandbox_allows_script(fe->sbx_flags) : 1;
}

int browser_frames_allows_form(size_t dom_node) {
  const struct browser_frame_entry *fe = browser_frames_find_by_dom(dom_node);
  return fe ? browser_sandbox_allows_form(fe->sbx_flags) : 1;
}

int browser_frames_allows_top_nav(size_t dom_node) {
  const struct browser_frame_entry *fe = browser_frames_find_by_dom(dom_node);
  return fe ? browser_sandbox_allows_top_nav(fe->sbx_flags) : 1;
}

int browser_frames_allows_download(size_t dom_node) {
  const struct browser_frame_entry *fe = browser_frames_find_by_dom(dom_node);
  return fe ? browser_sandbox_allows_download(fe->sbx_flags) : 1;
}

int browser_frames_post_message(uint32_t src_frame_id, uint32_t dst_frame_id,
                                const char *target_origin, const char *data) {
  const struct browser_frame_entry *src = browser_frames_find_by_id(src_frame_id);
  const struct browser_frame_entry *dst = browser_frames_find_by_id(dst_frame_id);
  size_t slot = g_pm_queue.tail;
  int rc;
  if (!src || !dst || !target_origin || !data) return -1;
  rc = browser_pm_post(&g_pm_queue, dst_frame_id, src->effective_origin,
                       target_origin, dst->effective_origin, data);
  if (rc == 0 && slot < CAPY_PM_MAX_QUEUE) g_pm_src_fid[slot] = src_frame_id;
  return rc;
}

static int frames_pm_pop_ex(struct capy_post_message *out, uint32_t *out_src_fid) {
  size_t head = g_pm_queue.head;
  int ok = browser_pm_dequeue(&g_pm_queue, out);
  if (ok && out_src_fid) *out_src_fid = (head < CAPY_PM_MAX_QUEUE) ? g_pm_src_fid[head] : 0u;
  return ok;
}

int browser_frames_dequeue_message(struct capy_post_message *out) {
  return frames_pm_pop_ex(out, NULL);
}

void browser_frames_set_fetch_cb(browser_frame_fetch_fn fn, void *ctx) {
  g_frame_fetch_cb = fn; g_frame_fetch_ctx = ctx;
}

int browser_frames_post_message_node(size_t iframe_dom_node,
                                     const char *target_origin,
                                     const char *data, size_t data_len) {
  const struct browser_frame_entry *fe = browser_frames_find_by_dom(iframe_dom_node);
  char buf[CAPY_PM_DATA_MAX];
  if (!fe || !target_origin || !data) return -1;
  sbx_rt_copy_n(buf, sizeof(buf), data, data_len);
  return browser_frames_post_message(0u, fe->frame_id, target_origin, buf);
}

/* ---- Live Cross-Origin Iframe Fetch & Bounded HTML Preview -------------- */

static struct browser_live_frame *frames_ensure_live(void) {
  size_t bytes = sizeof(struct browser_live_frame) * CAPY_LIVE_IFRAMES_MAX;
  if (g_live_frames) return g_live_frames;
#if SBX_HOST_BUILD
  g_live_frames = (struct browser_live_frame *)calloc(CAPY_LIVE_IFRAMES_MAX,
                                                      sizeof(*g_live_frames));
#else
  {
    void *p = capy_mmap(NULL, bytes, CAPY_PROT_READ | CAPY_PROT_WRITE, 0u);
    if (p && p != (void *)-1) {
      g_live_frames = (struct browser_live_frame *)p;
      sbx_rt_zero(g_live_frames, bytes);
    }
  }
#endif
  (void)bytes;
  return g_live_frames;
}

static void frames_destroy_vm(size_t idx) {
  if (idx >= CAPY_LIVE_IFRAMES_MAX || !g_frame_vms[idx]) return;
  if (g_frame_vms[idx]->js_init) j2_destroy(&g_frame_vms[idx]->vm);
  g_frame_vms[idx]->js_init = 0u;
  g_frame_vms[idx]->frame_id = 0u;
  g_frame_vms[idx]->dom_node = CAPY_DOM_NONE;
}

static struct browser_frame_vm *frames_ensure_vm(size_t idx) {
  if (idx >= CAPY_LIVE_IFRAMES_MAX) return NULL;
  if (g_frame_vms[idx]) return g_frame_vms[idx];
#if SBX_HOST_BUILD
  g_frame_vms[idx] = (struct browser_frame_vm *)calloc(1u, sizeof(**g_frame_vms));
#else
  {
    void *p = capy_mmap(NULL, sizeof(**g_frame_vms), CAPY_PROT_READ | CAPY_PROT_WRITE, 0u);
    if (p && p != (void *)-1) { g_frame_vms[idx] = (struct browser_frame_vm *)p; sbx_rt_zero(g_frame_vms[idx], sizeof(**g_frame_vms)); }
  }
#endif
  return g_frame_vms[idx];
}

void browser_frames_clear_live(void) {
  for (size_t i = 0u; i < CAPY_LIVE_IFRAMES_MAX; ++i) {
    frames_destroy_vm(i);
#if SBX_HOST_BUILD
    free(g_frame_vms[i]); g_frame_vms[i] = NULL;
#endif
  }
  if (g_live_frames) {
#if SBX_HOST_BUILD
    free(g_live_frames); g_live_frames = NULL;
#else
    sbx_rt_zero(g_live_frames, sizeof(struct browser_live_frame) * CAPY_LIVE_IFRAMES_MAX);
#endif
  }
}

static void frames_doc_body_text(const struct capy_dom_doc *doc, size_t node,
                                 int in_body, char *out, size_t cap,
                                 size_t *len_io, int *sp_io) {
  size_t ch;
  if (!doc || node >= doc->node_count || *len_io + 1u >= cap) return;
  const struct capy_dom_node *nd = &doc->nodes[node];
  if (nd->type == CAPY_DOM_ELEMENT) {
    if (sbx_rt_eq_ci_range(nd->name, 6u, "script") && nd->name[6] == '\0') return;
    if (sbx_rt_eq_ci_range(nd->name, 5u, "style") && nd->name[5] == '\0') return;
    if (sbx_rt_eq_ci_range(nd->name, 4u, "body") && nd->name[4] == '\0') in_body = 1;
  } else if (nd->type == CAPY_DOM_TEXT && in_body && nd->text_len > 0u) {
    for (size_t k = 0u; k < nd->text_len && *len_io + 1u < cap; ++k) {
      char c = doc->strings[nd->text_off + k];
      if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
        if (!*sp_io) { out[(*len_io)++] = ' '; *sp_io = 1; }
      } else if ((unsigned char)c >= 0x20u) { out[(*len_io)++] = c; *sp_io = 0; }
    }
    return;
  }
  for (ch = nd->first_child; ch != CAPY_DOM_NONE && ch < doc->node_count; ch = doc->nodes[ch].next_sibling)
    frames_doc_body_text(doc, ch, in_body, out, cap, len_io, sp_io);
}

static void frames_refresh_text(struct browser_live_frame *lf, const struct browser_frame_vm *cvm) {
  size_t p = 0u; int sp = 1;
  frames_doc_body_text(&cvm->doc, 0u, 0, lf->text, sizeof(lf->text), &p, &sp);
  while (p > 0u && lf->text[p - 1u] == ' ') p--;
  lf->text[p] = '\0'; lf->text_len = p;
}

static int frames_child_pm_cb(void *ctx, size_t node_id, const char *to, const char *msg, size_t len) {
  struct browser_frame_vm *cvm = (struct browser_frame_vm *)ctx;
  char buf[CAPY_PM_DATA_MAX];
  (void)node_id;
  if (!cvm || !to || !msg) return -1;
  sbx_rt_copy_n(buf, sizeof(buf), msg, len);
  return browser_frames_post_message(cvm->frame_id, 0u, to, buf);
}

static void frames_run_inline_scripts(struct j2_vm *vm, const struct capy_dom_doc *doc, size_t node) {
  size_t ch;
  if (!vm || !doc || node >= doc->node_count) return;
  const struct capy_dom_node *nd = &doc->nodes[node];
  if (nd->type == CAPY_DOM_ELEMENT && sbx_rt_eq_ci_range(nd->name, 6u, "script") && nd->name[6] == '\0') {
    size_t so = 0u, sl = 0u, tc = nd->first_child;
    if (!capy_dom_find_attr(doc, nd, "src", &so, &sl)) {
      while (tc != CAPY_DOM_NONE && tc < doc->node_count) {
        if (doc->nodes[tc].type == CAPY_DOM_TEXT && doc->nodes[tc].text_len > 0u) {
          struct j2_val rv;
          vm->steps = 0u; vm->flow = 0; vm->has_error = 0;
          (void)j2_eval(vm, doc->strings + doc->nodes[tc].text_off, doc->nodes[tc].text_len, &rv);
          j2_drain_microtasks(vm);
        }
        tc = doc->nodes[tc].next_sibling;
      }
    }
    return;
  }
  for (ch = nd->first_child; ch != CAPY_DOM_NONE && ch < doc->node_count; ch = doc->nodes[ch].next_sibling)
    frames_run_inline_scripts(vm, doc, ch);
}

static int frames_is_http_url(const char *url);
static void frames_extract_preview(const char *html, size_t len, uint32_t *bg_io,
                                   uint32_t *fg_io, char *out_text, size_t out_cap, size_t *out_len);

int browser_frames_pump(struct j2_vm *parent_vm, const struct capy_dom_doc *parent_doc,
                        const char *parent_url, const char *parent_origin,
                        void *(*alloc_fn)(void *, size_t), void (*free_fn)(void *, void *, size_t),
                        void (*yield_fn)(void *)) {
  struct browser_live_frame *arr;
  size_t i, hop;
  int changed = 0;
  if (!parent_vm || !parent_doc) return 0;
  if (g_frame_count == 0u) browser_frames_discover(parent_doc, parent_url, parent_origin);
  else {
    /* Re-scan parent DOM for dynamic ifr.src updates while preserving live slots. */
    g_frame_count = 1u; g_next_frame_id = 1u;
    frames_walk_dom(parent_doc, 0u, 0u, 0u, g_frames[0].effective_origin, parent_url, 0u);
  }
  arr = (g_frame_count > 1u) ? frames_ensure_live() : g_live_frames;
  if (!arr) return 0;
  for (i = 1u; i < g_frame_count && i <= CAPY_LIVE_IFRAMES_MAX; ++i) {
    const struct browser_frame_entry *fe = &g_frames[i];
    size_t idx = i - 1u;
    struct browser_live_frame *lf = &arr[idx];
    if (!fe->used || fe->is_top || !frames_is_http_url(fe->src)) continue;
    if (!lf->used || lf->dom_node != fe->dom_node || !sbx_rt_eq_c(lf->src, fe->src)) {
      frames_destroy_vm(idx);
      sbx_rt_zero(lf, sizeof(*lf));
      lf->used = 1u; lf->frame_id = fe->frame_id; lf->dom_node = fe->dom_node;
      lf->bg_argb = 0xFFFFFFFFu; lf->fg_argb = 0xFF0F172Au;
      sbx_rt_copy(lf->src, sizeof(lf->src), fe->src);
    } else {
      lf->frame_id = fe->frame_id;
    }
    if (!lf->fetched && g_frame_fetch_cb) {
      size_t got = 0u; int st = 0;
      lf->fetched = 1u;
      if (g_frame_fetch_cb(g_frame_fetch_ctx, fe->src, lf->html, CAPY_LIVE_IFRAME_HTML_MAX - 1u, &got, &st) == 0 &&
          st >= 200 && st < 300 && got > 0u) {
        lf->html[got] = '\0'; lf->html_len = got; lf->http_status = st; lf->loaded = 1u;
        frames_extract_preview(lf->html, lf->html_len, &lf->bg_argb, &lf->fg_argb, lf->text, sizeof(lf->text), &lf->text_len);
      } else {
        lf->http_status = st; lf->failed = 1u;
        sbx_rt_copy(lf->text, sizeof(lf->text), "iframe indisponivel"); lf->text_len = 19u;
      }
      changed = 1;
    }
    if (lf->loaded && browser_frames_allows_script(fe->dom_node) && (!g_frame_vms[idx] || !g_frame_vms[idx]->js_init)) {
      struct browser_frame_vm *cvm = frames_ensure_vm(idx);
      if (cvm && capy_html_parse_mode(lf->html, lf->html_len, &cvm->doc, 1) == CAPY_DOM_OK) {
        struct j2_hooks ch = {0};
        ch.alloc = alloc_fn; ch.free = free_fn; ch.yield = yield_fn;
        ch.iframe_post_message = frames_child_pm_cb; ch.user_ctx = cvm;
        cvm->frame_id = fe->frame_id; cvm->dom_node = fe->dom_node;
        if (j2_init(&cvm->vm, &cvm->doc, fe->src, &ch) == 0) {
          cvm->vm.max_steps = 200000u; cvm->js_init = 1u;
          frames_run_inline_scripts(&cvm->vm, &cvm->doc, 0u);
          (void)j2_dispatch_simple(&cvm->vm, "DOMContentLoaded", CAPY_DOM_NONE);
          (void)j2_dispatch_simple(&cvm->vm, "load", CAPY_DOM_NONE);
          frames_refresh_text(lf, cvm);
          changed = 1;
        }
      }
    }
    if ((lf->loaded || lf->failed) && !lf->load_fired) {
      lf->load_fired = 1u;
      if (j2_dispatch_iframe_load(parent_vm, fe->dom_node)) changed = 1;
    }
  }
  for (hop = 0u; hop < 16u; ++hop) {
    struct capy_post_message msg; uint32_t src_fid = 0u; size_t dlen = 0u;
    if (!frames_pm_pop_ex(&msg, &src_fid)) break;
    while (msg.data[dlen] && dlen < sizeof(msg.data)) dlen++;
    if (msg.target_frame_id == 0u) {
      const struct browser_frame_entry *sf = browser_frames_find_by_id(src_fid);
      (void)j2_dispatch_message_event(parent_vm, sf ? sf->dom_node : CAPY_DOM_NONE, msg.source_origin, msg.data, dlen);
      changed = 1;
    } else {
      for (i = 0u; i < CAPY_LIVE_IFRAMES_MAX; ++i) {
        if (arr[i].used && arr[i].frame_id == msg.target_frame_id && g_frame_vms[i] && g_frame_vms[i]->js_init &&
            browser_frames_allows_script(g_frame_vms[i]->dom_node)) {
          (void)j2_dispatch_message_event(&g_frame_vms[i]->vm, 0u, msg.source_origin, msg.data, dlen);
          j2_drain_microtasks(&g_frame_vms[i]->vm);
          frames_refresh_text(&arr[i], g_frame_vms[i]);
          changed = 1; break;
        }
      }
    }
  }
  return changed;
}

static struct browser_live_frame *frames_slot_for(uint32_t frame_id,
                                                  size_t dom_node, int create) {
  struct browser_live_frame *arr = create ? frames_ensure_live() : g_live_frames;
  size_t i;
  if (!arr) return NULL;
  for (i = 0u; i < CAPY_LIVE_IFRAMES_MAX; ++i)
    if (arr[i].used && arr[i].frame_id == frame_id) return &arr[i];
  if (!create) return NULL;
  for (i = 0u; i < CAPY_LIVE_IFRAMES_MAX; ++i) {
    if (!arr[i].used) {
      sbx_rt_zero(&arr[i], sizeof(arr[i]));
      arr[i].used = 1u;
      arr[i].frame_id = frame_id;
      arr[i].dom_node = dom_node;
      arr[i].bg_argb = 0xFFFFFFFFu;
      arr[i].fg_argb = 0xFF0F172Au;
      return &arr[i];
    }
  }
  return NULL;
}

static int frames_is_http_url(const char *url) {
  const char *p = url;
  if (!p) return 0;
  if (sbx_rt_eq_ci_range(p, 7u, "http://") ||
      sbx_rt_eq_ci_range(p, 8u, "https://"))
    return 1;
  return 0;
}

static int frames_hex_val(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static int frames_parse_hex_color(const char *s, size_t n, uint32_t *out) {
  uint32_t r, g, b;
  int d[6];
  size_t i;
  if (!s || !out || n < 4u || s[0] != '#') return 0;
  if (n == 4u) {
    for (i = 0u; i < 3u; ++i) {
      d[i] = frames_hex_val(s[1u + i]);
      if (d[i] < 0) return 0;
    }
    r = (uint32_t)(d[0] * 17); g = (uint32_t)(d[1] * 17); b = (uint32_t)(d[2] * 17);
  } else if (n >= 7u) {
    for (i = 0u; i < 6u; ++i) {
      d[i] = frames_hex_val(s[1u + i]);
      if (d[i] < 0) return 0;
    }
    r = (uint32_t)((d[0] << 4) | d[1]);
    g = (uint32_t)((d[2] << 4) | d[3]);
    b = (uint32_t)((d[4] << 4) | d[5]);
  } else {
    return 0;
  }
  *out = 0xFF000000u | (r << 16) | (g << 8) | b;
  return 1;
}

static int frames_match_ci_at(const char *s, size_t len, size_t pos,
                              const char *lit) {
  size_t k = 0u;
  while (lit[k]) {
    if (pos + k >= len || sbx_rt_lower(s[pos + k]) != sbx_rt_lower(lit[k]))
      return 0;
    k++;
  }
  return 1;
}

static void frames_extract_css_color(const char *css, size_t len,
                                     const char *prop, uint32_t *out) {
  size_t plen = 0u, i;
  while (prop[plen]) plen++;
  for (i = 0u; i + plen + 4u < len; ++i) {
    size_t j, hstart, hend;
    if (!frames_match_ci_at(css, len, i, prop)) continue;
    if (i > 0u && css[i - 1u] != ';' && css[i - 1u] != '{' &&
        css[i - 1u] != ' ' && css[i - 1u] != '\t' && css[i - 1u] != '\n' &&
        css[i - 1u] != '\r')
      continue;
    j = i + plen;
    while (j < len && (css[j] == ' ' || css[j] == '\t')) j++;
    if (j >= len || css[j] != ':') continue;
    j++;
    while (j < len && (css[j] == ' ' || css[j] == '\t')) j++;
    if (j >= len || css[j] != '#') continue;
    hstart = j; hend = j + 1u;
    while (hend < len && frames_hex_val(css[hend]) >= 0 && hend - hstart < 7u)
      hend++;
    if (frames_parse_hex_color(css + hstart, hend - hstart, out)) return;
  }
}

static void frames_extract_preview(const char *html, size_t len,
                                   uint32_t *bg_io, uint32_t *fg_io,
                                   char *out_text, size_t out_cap,
                                   size_t *out_len) {
  size_t i = 0u, p = 0u;
  int in_body = 0, saw_body = 0, sp = 1;
  for (i = 0u; i < len; ++i) {
    if (html[i] == '<' && frames_match_ci_at(html, len, i, "<body")) {
      saw_body = 1; break;
    }
  }
  for (i = 0u; i < len;) {
    if (html[i] == '<') {
      if (frames_match_ci_at(html, len, i, "<!--")) {
        i += 4u;
        while (i + 2u < len && !(html[i] == '-' && html[i + 1u] == '-' &&
                                 html[i + 2u] == '>'))
          i++;
        i = (i + 2u < len) ? (i + 3u) : len;
        continue;
      }
      if (frames_match_ci_at(html, len, i, "<style")) {
        size_t s0, s1;
        while (i < len && html[i] != '>') i++;
        if (i < len) i++;
        s0 = i;
        while (i < len && !frames_match_ci_at(html, len, i, "</style")) i++;
        s1 = i;
        frames_extract_css_color(html + s0, s1 - s0, "background", bg_io);
        frames_extract_css_color(html + s0, s1 - s0, "background-color", bg_io);
        frames_extract_css_color(html + s0, s1 - s0, "color", fg_io);
        while (i < len && html[i] != '>') i++;
        if (i < len) i++;
        continue;
      }
      if (frames_match_ci_at(html, len, i, "<script")) {
        while (i < len && !frames_match_ci_at(html, len, i, "</script")) i++;
        while (i < len && html[i] != '>') i++;
        if (i < len) i++;
        continue;
      }
      if (frames_match_ci_at(html, len, i, "<body")) in_body = 1;
      else if (frames_match_ci_at(html, len, i, "</body")) in_body = 0;
      while (i < len && html[i] != '>') i++;
      if (i < len) i++;
      if (!sp && p > 0u && p + 1u < out_cap) { out_text[p++] = ' '; sp = 1; }
      continue;
    }
    if (!saw_body || in_body) {
      char ch = html[i++];
      if (ch == '&') {
        if (frames_match_ci_at(html, len, i, "lt;")) { ch = '<'; i += 3u; }
        else if (frames_match_ci_at(html, len, i, "gt;")) { ch = '>'; i += 3u; }
        else if (frames_match_ci_at(html, len, i, "amp;")) { ch = '&'; i += 4u; }
        else if (frames_match_ci_at(html, len, i, "quot;")) { ch = '"'; i += 5u; }
        else if (frames_match_ci_at(html, len, i, "#39;")) { ch = '\''; i += 4u; }
      }
      if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') {
        if (!sp && p + 1u < out_cap) { out_text[p++] = ' '; sp = 1; }
      } else if ((unsigned char)ch >= 0x20u && p + 1u < out_cap) {
        out_text[p++] = ch; sp = 0;
      }
    } else {
      i++;
    }
  }
  while (p > 0u && out_text[p - 1u] == ' ') p--;
  out_text[p] = '\0';
  if (out_len) *out_len = p;
}

int browser_frames_ingest_html(uint32_t frame_id, const char *html,
                               size_t html_len, int http_status) {
  const struct browser_frame_entry *fe = browser_frames_find_by_id(frame_id);
  struct browser_live_frame *lf;
  size_t copy_n;
  if (!fe || fe->is_top || !html) return -1;
  lf = frames_slot_for(frame_id, fe->dom_node, 1);
  if (!lf) return -1;
  copy_n = html_len < (CAPY_LIVE_IFRAME_HTML_MAX - 1u)
               ? html_len
               : (CAPY_LIVE_IFRAME_HTML_MAX - 1u);
  for (size_t i = 0u; i < copy_n; ++i) lf->html[i] = html[i];
  lf->html[copy_n] = '\0';
  lf->html_len = copy_n;
  lf->http_status = http_status;
  lf->loaded = (http_status >= 200 && http_status < 300) ? 1u : 0u;
  lf->failed = lf->loaded ? 0u : 1u;
  lf->bg_argb = 0xFFFFFFFFu;
  lf->fg_argb = 0xFF0F172Au;
  frames_extract_preview(lf->html, lf->html_len, &lf->bg_argb, &lf->fg_argb,
                         lf->text, sizeof(lf->text), &lf->text_len);
  return lf->loaded ? 0 : -1;
}

int browser_frames_set_text(uint32_t frame_id, const char *text) {
  struct browser_live_frame *lf = frames_slot_for(frame_id, CAPY_DOM_NONE, 0);
  size_t i = 0u;
  if (!lf || !text) return -1;
  while (text[i] && i + 1u < sizeof(lf->text)) {
    lf->text[i] = text[i]; i++;
  }
  lf->text[i] = '\0';
  lf->text_len = i;
  return 0;
}

size_t browser_frames_fetch_with_cb(browser_frame_fetch_fn fn, void *ctx) {
  size_t i, ok = 0u;
  if (!fn || g_frame_count <= 1u) return 0u;
  for (i = 1u; i < g_frame_count && ok < CAPY_LIVE_IFRAMES_MAX; ++i) {
    const struct browser_frame_entry *fe = &g_frames[i];
    struct browser_live_frame *lf;
    size_t got_len = 0u;
    int st = 0;
    if (!fe->used || fe->is_top || !frames_is_http_url(fe->src)) continue;
    lf = frames_slot_for(fe->frame_id, fe->dom_node, 1);
    if (!lf) break;
    if (fn(ctx, fe->src, lf->html, CAPY_LIVE_IFRAME_HTML_MAX - 1u,
           &got_len, &st) == 0 && st >= 200 && st < 300 && got_len > 0u) {
      lf->html[got_len] = '\0';
      lf->html_len = got_len;
      lf->http_status = st;
      lf->loaded = 1u;
      lf->failed = 0u;
      frames_extract_preview(lf->html, lf->html_len, &lf->bg_argb, &lf->fg_argb,
                             lf->text, sizeof(lf->text), &lf->text_len);
      ok++;
    } else {
      lf->http_status = st;
      lf->loaded = 0u;
      lf->failed = 1u;
      sbx_rt_copy(lf->text, sizeof(lf->text), "iframe indisponivel");
      lf->text_len = 19u;
    }
  }
  return ok;
}

int browser_frames_resolve_render(void *ctx, size_t dom_node,
                                  const char **out_text, size_t *out_len,
                                  uint32_t *out_bg, uint32_t *out_fg,
                                  const char **out_origin, int *out_loaded) {
  const struct browser_frame_entry *fe;
  size_t i;
  (void)ctx;
  if (dom_node == CAPY_DOM_NONE) return 0;
  fe = browser_frames_find_by_dom(dom_node);
  if (!fe || fe->is_top) return 0;
  if (g_live_frames) {
    for (i = 0u; i < CAPY_LIVE_IFRAMES_MAX; ++i) {
      const struct browser_live_frame *lf = &g_live_frames[i];
      if (lf->used && lf->frame_id == fe->frame_id) {
        if (out_text) *out_text = lf->text;
        if (out_len) *out_len = lf->text_len;
        if (out_bg) *out_bg = lf->bg_argb;
        if (out_fg) *out_fg = lf->fg_argb;
        if (out_origin) *out_origin = fe->effective_origin;
        if (out_loaded) *out_loaded = (int)lf->loaded;
        return 1;
      }
    }
  }
  if (out_text) *out_text = fe->src[0] ? fe->src : "sandbox-iframe";
  if (out_len) {
    const char *s = fe->src[0] ? fe->src : "sandbox-iframe";
    size_t l = 0u;
    while (s[l]) l++;
    *out_len = l;
  }
  if (out_bg) *out_bg = 0xFFECFDF5u;
  if (out_fg) *out_fg = 0xFF065F46u;
  if (out_origin) *out_origin = fe->effective_origin;
  if (out_loaded) *out_loaded = 0;
  return 1;
}

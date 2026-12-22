/*
 * userland/bin/capygfx/browser_app_runtime.c — Live persistent CapyJS 2.0
 * (ES6+ GC heap, Promises, fetch, RegExp, localStorage, DOM/innerHTML,
 * Canvas 2D) + external script + meta-refresh/JS redirect driver for
 * Navegador Capy.
 *
 * Ring-3 uses a 16 MiB capy_mmap coalescing free-list arena (zero libc heap).
 * Host unit tests (__STDC_HOSTED__ == 1) use stdlib malloc/free.
 */
#include "browser_app_runtime.h"

#include "capy_js2.h"
#include "capy_js2_mod_run.h"
#include "css_style.h"
#include "drivers/input/keyboard_layout.h"
#include "net/http_csp.h"
#include "net/http_privacy.h"

#if defined(__STDC_HOSTED__) && (__STDC_HOSTED__ == 1)
#include <stdlib.h>
#define RT_HOST_BUILD 1
#else
#include <capylibc/capylibc.h>
#define RT_HOST_BUILD 0
#endif

#define RT_MAX_EXT_SCRIPT_BYTES (2u * 1024u * 1024u)
#define RT_ARENA_BYTES (32u * 1024u * 1024u)
#define RT_START_BUDGET_MS 1800u
#define RT_SCRIPT_MAX_STEPS 250000u

static uint64_t rt_now_ms(void) {
#if !RT_HOST_BUILD
  uint64_t us = capy_clock_monotonic_us();
  if (us > 0u) return us / 1000u;
  return (uint64_t)(capy_time() > 0 ? capy_time() : 1L) * 10u;
#else
  return 0u;
#endif
}
extern void browser_rt_storage_load_disk(void);
extern int browser_rt_storage_get(const char *origin, int is_session,
                                  const char *key, char *out_val,
                                  size_t out_cap);
extern void browser_rt_storage_set(const char *origin, int is_session,
                                   int privacy_strict, const char *key,
                                   const char *val);
extern void browser_rt_storage_del(const char *origin, int is_session,
                                   int privacy_strict, const char *key);
extern void browser_rt_storage_clr(const char *origin, int is_session,
                                   int privacy_strict);
extern void browser_rt_cookies_save_disk(const struct http_cookie_jar *jar,
                                         int privacy_strict, long now);
extern int browser_app_run_modules(struct j2_vm *vm, const char *base_url,
                                   j2_mod_fetch_fn fetch_fn,
                                   j2_mod_allow_inline_fn allow_inline_fn,
                                   void *cb_ctx);

struct rt_ctx {
  struct browser_fetch_ctx *fetch;
  struct http_response *scratch_resp;
  int page_secure;
  long now_ticks;
  char origin[HTTP_MAX_HOST + 16u];
  char cookie_host[HTTP_MAX_HOST];
  char page_url[BROWSER_NAVIGATION_URL_MAX];
};

/* Lives in .bss (never on the 64 KiB ring-3 stack). */
static struct j2_vm g_j2_vm;
static struct rt_ctx g_rt_ctx;
static const struct capy_dl_px *g_rt_dl_px;
static const struct capy_style_sheet *g_rt_style_sheet;
static struct capy_style_tree *g_rt_style_tree;
static int g_rt_style_valid;
static int g_rt_active;

#if !RT_HOST_BUILD
static uint8_t *g_arena_base;
static struct rt_blk *g_arena_head;
#endif

struct rt_blk {
  size_t size; /* payload bytes, 16-byte aligned */
  uint32_t free;
  uint32_t magic;
  struct rt_blk *next;
  uint64_t pad;
};

#define RT_BLK_MAGIC 0x434A3242u

static char rt_lower(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static void rt_copy(char *dst, size_t cap, const char *src) {
  size_t i = 0u;
  if (!dst || cap == 0u) return;
  if (!src) { dst[0] = '\0'; return; }
  while (src[i] && i + 1u < cap) { dst[i] = src[i]; i++; }
  dst[i] = '\0';
}

static int rt_prefix_ci(const char *s, const char *pfx) {
  size_t i = 0u;
  if (!s || !pfx) return 0;
  while (pfx[i]) {
    if (!s[i] || rt_lower(s[i]) != rt_lower(pfx[i])) return 0;
    i++;
  }
  return 1;
}

static void rt_extract_host(const char *url, char *host, size_t cap) {
  size_t i = 0u, pos = 0u;
  if (!host || cap == 0u) return;
  host[0] = '\0';
  if (!url) return;
  while (url[i] && !(url[i] == ':' && url[i + 1u] == '/' && url[i + 2u] == '/'))
    i++;
  if (!url[i]) return;
  i += 3u;
  while (url[i] && url[i] != '/' && url[i] != '?' && url[i] != '#' &&
         url[i] != ':' && pos + 1u < cap) {
    host[pos++] = rt_lower(url[i++]);
  }
  host[pos] = '\0';
}

/* ---- Allocator (16 MiB capy_mmap coalescing free-list on ring-3) -------- */

static void rt_arena_reset(void) {
#if !RT_HOST_BUILD
  if (!g_arena_base) {
    void *p = capy_mmap(NULL, RT_ARENA_BYTES, CAPY_PROT_READ | CAPY_PROT_WRITE,
                        0u);
    if (!p || p == (void *)-1) return;
    g_arena_base = (uint8_t *)p;
  }
  g_arena_head = (struct rt_blk *)g_arena_base;
  g_arena_head->size = RT_ARENA_BYTES - sizeof(struct rt_blk);
  g_arena_head->free = 1u;
  g_arena_head->magic = RT_BLK_MAGIC;
  g_arena_head->next = NULL;
  g_arena_head->pad = 0u;
#endif
}

static void *rt_alloc_cb(void *ctx, size_t size) {
  (void)ctx;
  if (size == 0u) return NULL;
#if RT_HOST_BUILD
  return malloc(size);
#else
  {
    size_t want = (size + 15u) & ~(size_t)15u;
    struct rt_blk *b = g_arena_head;
    if (!b) return NULL;
    while (b) {
      if (b->magic != RT_BLK_MAGIC) return NULL;
      if (b->free && b->size >= want) {
        if (b->size >= want + sizeof(struct rt_blk) + 32u) {
          struct rt_blk *n =
              (struct rt_blk *)((uint8_t *)(b + 1) + want);
          n->size = b->size - want - sizeof(struct rt_blk);
          n->free = 1u;
          n->magic = RT_BLK_MAGIC;
          n->next = b->next;
          n->pad = 0u;
          b->size = want;
          b->next = n;
        }
        b->free = 0u;
        return (void *)(b + 1);
      }
      b = b->next;
    }
    return NULL;
  }
#endif
}

static void rt_free_cb(void *ctx, void *ptr, size_t size) {
  (void)ctx;
  (void)size;
  if (!ptr) return;
#if RT_HOST_BUILD
  free(ptr);
#else
  {
    struct rt_blk *b = ((struct rt_blk *)ptr) - 1;
    struct rt_blk *cur;
    if ((uint8_t *)b < g_arena_base ||
        (uint8_t *)b >= g_arena_base + RT_ARENA_BYTES)
      return;
    if (b->magic != RT_BLK_MAGIC) return;
    b->free = 1u;
    /* Coalesce adjacent free blocks forward. */
    cur = g_arena_head;
    while (cur && cur->next) {
      if (cur->free && cur->next->free &&
          (uint8_t *)(cur + 1) + cur->size == (uint8_t *)cur->next) {
        cur->size += sizeof(struct rt_blk) + cur->next->size;
        cur->next = cur->next->next;
      } else {
        cur = cur->next;
      }
    }
  }
#endif
}

static void rt_yield_cb(void *ctx) {
  (void)ctx;
#if !RT_HOST_BUILD
  capy_yield();
#endif
}

/* ---- Origin-scoped storage callbacks (backed by browser_app_rt_storage.c) */

static int rt_is_strict(void) {
  return g_rt_ctx.fetch && g_rt_ctx.fetch->privacy_mode == HTTP_PRIVACY_STRICT;
}

static int rt_storage_get_cb(void *ctx, int is_session, const char *key,
                             char *out_val, size_t out_cap) {
  struct rt_ctx *rc = (struct rt_ctx *)ctx;
  return browser_rt_storage_get(rc ? rc->origin : NULL, is_session, key,
                                out_val, out_cap);
}

static void rt_storage_set_cb(void *ctx, int is_session, const char *key,
                              const char *val) {
  struct rt_ctx *rc = (struct rt_ctx *)ctx;
  browser_rt_storage_set(rc ? rc->origin : NULL, is_session, rt_is_strict(),
                         key, val);
}

static void rt_storage_del_cb(void *ctx, int is_session, const char *key) {
  struct rt_ctx *rc = (struct rt_ctx *)ctx;
  browser_rt_storage_del(rc ? rc->origin : NULL, is_session, rt_is_strict(),
                         key);
}

static void rt_storage_clr_cb(void *ctx, int is_session) {
  struct rt_ctx *rc = (struct rt_ctx *)ctx;
  browser_rt_storage_clr(rc ? rc->origin : NULL, is_session, rt_is_strict());
}

static void rt_extract_path(const char *url, char *path, size_t cap) {
  size_t i = 0u, pos = 0u;
  if (!path || cap < 2u) return;
  path[0] = '/';
  path[1] = '\0';
  if (!url) return;
  while (url[i] && !(url[i] == ':' && url[i + 1u] == '/' && url[i + 2u] == '/'))
    i++;
  if (!url[i]) return;
  i += 3u;
  while (url[i] && url[i] != '/' && url[i] != '?' && url[i] != '#') i++;
  if (url[i] != '/') return;
  while (url[i] && url[i] != '?' && url[i] != '#' && pos + 1u < cap)
    path[pos++] = url[i++];
  path[pos] = '\0';
}

static int rt_cookie_get_cb(void *ctx, char *out, size_t cap) {
  struct rt_ctx *rc = (struct rt_ctx *)ctx;
  char path[HTTP_COOKIE_PATH_MAX];
  if (!rc || !rc->fetch || !rc->cookie_host[0] || !out || cap == 0u) return 0;
  rt_extract_path(rc->page_url, path, sizeof(path));
  return (int)http_cookie_jar_header_ex(&rc->fetch->session.jar, rc->cookie_host,
                                        path, rc->page_secure, 1, 0, 1,
                                        rc->now_ticks, out, cap);
}

static void rt_cookie_set_cb(void *ctx, const char *hdr_line) {
  struct rt_ctx *rc = (struct rt_ctx *)ctx;
  char path[HTTP_COOKIE_PATH_MAX];
  if (!rc || !rc->fetch || !rc->cookie_host[0] || !hdr_line) return;
  rt_extract_path(rc->page_url, path, sizeof(path));
  if (http_cookie_jar_set_from_script(&rc->fetch->session.jar, rc->cookie_host, path,
                                      rc->page_secure, hdr_line,
                                      rc->now_ticks)) {
    browser_rt_cookies_save_disk(&rc->fetch->session.jar, rt_is_strict(),
                                 rc->now_ticks);
  }
}

static int rt_get_rect_cb(void *ctx, size_t dom_node, int32_t *x, int32_t *y,
                          int32_t *w, int32_t *h) {
  size_t i;
  (void)ctx;
  if (!g_rt_dl_px || dom_node == CAPY_DOM_NONE) return 0;
  for (i = 0u; i < g_rt_dl_px->node_count; ++i) {
    const struct capy_dl_px_node *nd = &g_rt_dl_px->nodes[i];
    if (nd->dom_node == dom_node && nd->w > 0 && nd->h > 0) {
      if (x) *x = nd->x;
      if (y) *y = nd->y;
      if (w) *w = nd->w;
      if (h) *h = nd->h;
      return 1;
    }
  }
  return 0;
}

/* ---- CSP/SSRF/anti-tracking gated fetch() hook -------------------------- */

static int rt_fetch_follow(struct browser_fetch_ctx *fetch,
                           int page_secure, long now_ticks,
                           enum http_csp_directive directive,
                           const char *url, const char *post_type,
                           const char *body, size_t body_len,
                           struct http_response *scratch_resp) {
  char cur[BROWSER_NAVIGATION_URL_MAX];
  char next[BROWSER_NAVIGATION_URL_MAX];
  int hop;
  int is_js = directive != HTTP_CSP_SCRIPT_SRC;
  if (!fetch || !scratch_resp || !url || !url[0]) return -1;
  for (size_t i = 0; url[i]; i++) if (i + 1u >= sizeof(cur)) return -1;
  rt_copy(cur, sizeof(cur), url);
  for (hop = 0; hop <= 5; ++hop) {
    int res, st;
    if (!browser_fetch_subresource_allowed_ex(fetch, page_secure, directive,
                                              cur))
      return -1;
    if (post_type) {
      res = browser_fetch_post_ex(fetch, cur, post_type, (const uint8_t *)body,
                                  body_len, NULL, 0, NULL, scratch_resp, now_ticks);
    } else if (is_js) {
      res = browser_fetch_get_ex(fetch, cur, NULL, 0, NULL, scratch_resp, now_ticks);
    } else {
      res = browser_fetch_get(fetch, cur, scratch_resp, now_ticks);
    }
    if (res < 0 || (is_js && !browser_fetch_cors_allowed(fetch, cur, scratch_resp)))
      return -1;
    st = scratch_resp->status_code;
    if (st == 301 || st == 302 || st == 303 || st == 307 || st == 308) {
      const char *loc = scratch_resp->location;
      if ((!loc || !loc[0]) && hop < 5) {
        uint32_t hi;
        for (hi = 0u; hi < scratch_resp->header_count && hi < HTTP_MAX_HEADERS;
             ++hi) {
          if (rt_prefix_ci(scratch_resp->headers[hi].name, "location") &&
              scratch_resp->headers[hi].name[8] == '\0') {
            loc = scratch_resp->headers[hi].value;
            break;
          }
        }
      }
      if (!loc || !loc[0]) return res;
      if (hop == 5) return -1;
      if (browser_navigation_resolve_redirect(cur, loc, next, sizeof(next)) < 0)
        return -1;
      if (rt_prefix_ci(cur, "https://") && !rt_prefix_ci(next, "https://"))
        return -1;
      if (st == 301 || st == 302 || st == 303) post_type = NULL;
      /* Never replay a POST body to another origin. A chain that crosses
       * origins a second time needs opaque-origin handling we lack today. */
      if (is_js && !browser_fetch_same_origin(cur, next) &&
          (post_type || !browser_fetch_same_origin(fetch->page_url, cur)))
        return -1;
      rt_copy(cur, sizeof(cur), next);
      continue;
    }
    return res;
  }
  return -1;
}

static int rt_fetch_cb(void *ctx, const char *method, const char *url,
                       const char *content_type, const char *req_body,
                       size_t req_body_len, char **out_body, size_t *out_len,
                       int *out_status) {
  struct rt_ctx *rc = (struct rt_ctx *)ctx;
  char resolved[BROWSER_NAVIGATION_URL_MAX];
  const char *target = url;
  int res;
  if (!rc || !rc->origin[0] || !rc->fetch || !rc->scratch_resp || !url ||
      !out_body || !out_len || !out_status)
    return -1;
  *out_body = NULL;
  *out_len = 0u;
  *out_status = 0;
  if (rc->page_url[0] &&
      browser_navigation_resolve_redirect(rc->page_url, url, resolved,
                                          sizeof(resolved)) >= 0 &&
      resolved[0]) {
    target = resolved;
  }
  if (method && rt_prefix_ci(method, "POST") && !method[4]) {
    if (!content_type || !content_type[0]) content_type = "text/plain;charset=UTF-8";
  } else {
    if (method && (!rt_prefix_ci(method, "GET") || method[3])) return -1;
    content_type = NULL;
  }
  res = rt_fetch_follow(rc->fetch, rc->page_secure, rc->now_ticks,
                        HTTP_CSP_DEFAULT_SRC, target, content_type, req_body,
                        req_body_len, rc->scratch_resp);
  if (res < 0 || rc->scratch_resp->status_code <= 0 || rc->scratch_resp->truncated)
    return -1;
  *out_body = (char *)rc->scratch_resp->body;
  *out_len = rc->scratch_resp->body_len;
  *out_status = rc->scratch_resp->status_code;
  return 0;
}

static size_t rt_query_cb(void *ctx, const struct capy_dom_doc *doc,
                          size_t scope_root, const char *sel, size_t sel_len,
                          size_t *out_nodes, size_t max_out) {
  (void)ctx;
  return capy_style_query_all(doc, scope_root, sel, sel_len, out_nodes, max_out);
}

/* ---- Re-layout & redirect checks ---------------------------------------- */

static int rt_relayout_if_dirty(struct capy_page *page, const char *page_url,
                                uint32_t page_width) {
  long viewport = (long)(page_width / 8u);
  if (!page || !g_j2_vm.dom_dirty || viewport < 1) return 0;
  g_j2_vm.dom_dirty = 0;
  if (capy_css_cascade(&page->dom, &page->stylesheet, &page->cascade) !=
      CAPY_CSS_CASCADE_OK)
    return 0;
  if (capy_layout(&page->dom, &page->stylesheet, &page->cascade, viewport,
                  &page->layout) != CAPY_LAYOUT_OK)
    return 0;
  if (capy_displaylist(&page->dom, &page->stylesheet, &page->cascade,
                       &page->layout, page_url, &page->display_list) !=
      CAPY_DL_OK)
    return 0;
  return 1;
}

static int rt_validate_and_resolve_redirect(const char *base_url,
                                            const char *raw_target,
                                            char *out_url, size_t out_cap) {
  char resolved[BROWSER_NAVIGATION_URL_MAX];
  char base_host[128], target_host[128];
  if (!raw_target || !raw_target[0] || !out_url || out_cap == 0u) return 0;
  out_url[0] = '\0';
  if (rt_prefix_ci(raw_target, "capy://")) {
    if (!base_url ||
        (!rt_prefix_ci(base_url, "capy://") &&
         !rt_prefix_ci(base_url, "http://start.capyos/") &&
         !rt_prefix_ci(base_url, "https://start.capyos/")))
      return 0;
    rt_copy(out_url, out_cap, raw_target);
    return 1;
  }
  if (browser_navigation_resolve_redirect(base_url, raw_target, resolved,
                                          sizeof(resolved)) < 0) {
    if (browser_navigation_normalize_input(raw_target, resolved,
                                           sizeof(resolved)) < 0)
      return 0;
  }
  if (base_url && rt_prefix_ci(base_url, "https://") &&
      !rt_prefix_ci(resolved, "https://"))
    return 0;
  rt_extract_host(base_url, base_host, sizeof(base_host));
  rt_extract_host(resolved, target_host, sizeof(target_host));
  if (base_host[0] != '\0' && target_host[0] != '\0' &&
      !http_privacy_ssrf_allowed(base_host, target_host))
    return 0;
  rt_copy(out_url, out_cap, resolved);
  return out_url[0] != '\0';
}

static int rt_check_js_redirect(const char *page_url, char *out_redirect,
                                size_t out_redirect_cap) {
  char raw[BROWSER_NAVIGATION_URL_MAX];
  if (!g_rt_active || !out_redirect || out_redirect_cap == 0u) return 0;
  if (!j2_take_redirect(&g_j2_vm, raw, sizeof(raw))) return 0;
  return rt_validate_and_resolve_redirect(page_url, raw, out_redirect,
                                          out_redirect_cap);
}

static int rt_mod_allow_inline_cb(void *ctx) {
  struct rt_ctx *rc = (struct rt_ctx *)ctx;
  if (!rc || !rc->fetch) return 1;
  if (http_csp_allow_inline_script(&rc->fetch->csp)) return 1;
  rc->fetch->privacy.csp_blocked++;
  return 0;
}

static int rt_mod_fetch_cb(void *ctx, const char *url,
                           const char **out_src, size_t *out_len) {
  struct rt_ctx *rc = (struct rt_ctx *)ctx;
  int res;
  if (!rc || !rc->fetch || !rc->scratch_resp || !url || !out_src || !out_len)
    return -1;
  *out_src = NULL;
  *out_len = 0u;
  rt_yield_cb(NULL);
  res = rt_fetch_follow(rc->fetch, rc->page_secure, rc->now_ticks,
                        HTTP_CSP_SCRIPT_SRC, url, NULL, NULL, 0u,
                        rc->scratch_resp);
  if (res < 0 || rc->scratch_resp->status_code < 200 ||
      rc->scratch_resp->status_code >= 300 || !rc->scratch_resp->body ||
      rc->scratch_resp->body_len == 0u ||
      rc->scratch_resp->body_len > RT_MAX_EXT_SCRIPT_BYTES)
    return -1;
  /* Per HTML spec, module scripts always require CORS clearance. */
  if (!browser_fetch_cors_allowed(rc->fetch, url, rc->scratch_resp))
    return -1;
  *out_src = (const char *)rc->scratch_resp->body;
  *out_len = rc->scratch_resp->body_len;
  return 0;
}

/* ---- Public runtime entry points ---------------------------------------- */

static void rt_drain_dynamic_scripts(void) {
  char surl[BROWSER_NAVIGATION_URL_MAX];
  char resolved[BROWSER_NAVIGATION_URL_MAX];
  size_t node = CAPY_DOM_NONE;
  uint64_t start_ms = rt_now_ms();
  int guard = 0;
  if (!g_rt_active || !g_rt_ctx.fetch || !g_rt_ctx.scratch_resp) return;
  while (guard++ < 8 &&
         j2_take_pending_script(&g_j2_vm, surl, sizeof(surl), &node)) {
    const char *target = surl;
    struct j2_val rv;
    uint64_t cur_ms = rt_now_ms();
    int rc;
    if (start_ms > 0u && cur_ms >= start_ms && (cur_ms - start_ms) >= 1000u)
      break;
    rt_yield_cb(NULL);
    if (g_rt_ctx.page_url[0] &&
        browser_navigation_resolve_redirect(g_rt_ctx.page_url, surl, resolved,
                                            sizeof(resolved)) >= 0 &&
        resolved[0]) {
      target = resolved;
    }
    rc = rt_fetch_follow(g_rt_ctx.fetch, g_rt_ctx.page_secure,
                         g_rt_ctx.now_ticks, HTTP_CSP_SCRIPT_SRC, target,
                         NULL, NULL, 0u, g_rt_ctx.scratch_resp);
    if (rc >= 0 && g_rt_ctx.scratch_resp->status_code >= 200 &&
        g_rt_ctx.scratch_resp->status_code < 300 &&
        g_rt_ctx.scratch_resp->body && g_rt_ctx.scratch_resp->body_len > 0u &&
        g_rt_ctx.scratch_resp->body_len <= RT_MAX_EXT_SCRIPT_BYTES) {
      (void)j2_eval(&g_j2_vm, (const char *)g_rt_ctx.scratch_resp->body,
                    g_rt_ctx.scratch_resp->body_len, &rv);
      j2_drain_microtasks(&g_j2_vm);
      (void)j2_dispatch_simple(&g_j2_vm, "load", node);
    } else {
      (void)j2_dispatch_simple(&g_j2_vm, "error", node);
    }
  }
}

void browser_rt_set_dl_px(const struct capy_dl_px *dl_px) {
  g_rt_dl_px = dl_px;
}

void browser_rt_set_style_ctx(const struct capy_style_sheet *sheet,
                              struct capy_style_tree *tree) {
  g_rt_style_sheet = sheet;
  g_rt_style_tree = tree;
  g_rt_style_valid = 0;
}

static int rt_computed_style_cb(void *ctx, size_t dom_node,
                                j2_style_emit_fn emit, void *emit_ctx) {
  (void)ctx;
  if (!g_rt_style_sheet || !g_rt_style_tree || !g_j2_vm.doc ||
      dom_node >= g_j2_vm.doc->node_count)
    return 0;
  if (!g_rt_style_valid || g_j2_vm.dom_dirty) {
    if (capy_style_compute(g_j2_vm.doc, g_rt_style_sheet, g_rt_style_tree) != 0)
      return 0;
    g_rt_style_valid = 1;
  }
  if (dom_node >= g_rt_style_tree->node_count) return 0;
  capy_style_emit_computed(&g_rt_style_tree->styles[dom_node], emit, emit_ctx);
  return 1;
}

int browser_rt_take_media_dirty(void) {
  return g_rt_active ? j2_take_media_dirty(&g_j2_vm) : 0;
}

int browser_rt_get_mse_buffer(const char *blob_url, const uint8_t **out_bytes,
                              size_t *out_len, char *mime_out,
                              size_t mime_cap) {
  const struct j2_mse_slot *ms;
  if (!g_rt_active || !blob_url || !out_bytes || !out_len) return 0;
  ms = j2_get_mse_slot(&g_j2_vm, blob_url);
  if (!ms || !ms->bytes || ms->len == 0u) return 0;
  *out_bytes = ms->bytes;
  *out_len = ms->len;
  if (mime_out && mime_cap > 0u) rt_copy(mime_out, mime_cap, ms->mime);
  return 1;
}

void browser_rt_reset(void) {
  if (g_rt_active) {
    j2_destroy(&g_j2_vm);
    g_rt_active = 0;
  }
  g_rt_dl_px = NULL;
  g_rt_style_valid = 0;
  rt_arena_reset();
}

int browser_rt_is_active(void) { return g_rt_active; }

int browser_rt_start_page(struct capy_page *page,
                          const struct browser_resources *res,
                          struct browser_fetch_ctx *fetch,
                          struct http_response *scratch_resp,
                          const char *page_url, int page_secure,
                          int compatibility_mode, long now_ticks,
                          uint32_t page_width, uint32_t page_height,
                          char *out_redirect, size_t out_redirect_cap) {
  struct j2_hooks hooks;
  struct j2_val rv;
  char meta_url[BROWSER_NAVIGATION_URL_MAX];
  unsigned int meta_delay = 0u;

  browser_rt_reset();
  if (out_redirect && out_redirect_cap > 0u) out_redirect[0] = '\0';
  if (!page) return 0;

  /* 1. Check <meta http-equiv="refresh" content="delay;url=..."> first. */
  if (capy_dom_find_meta_refresh(&page->dom, &meta_delay, meta_url,
                                 sizeof(meta_url)) &&
      meta_delay <= 5u &&
      rt_validate_and_resolve_redirect(page_url, meta_url, out_redirect,
                                       out_redirect_cap)) {
    return 1;
  }

  /* 2. Prepare CapyJS 2.0 hooks & context. */
  browser_rt_storage_load_disk();
  g_rt_ctx.fetch = fetch;
  g_rt_ctx.scratch_resp = scratch_resp;
  g_rt_ctx.page_secure = page_secure;
  g_rt_ctx.now_ticks = now_ticks;
  rt_copy(g_rt_ctx.page_url, sizeof(g_rt_ctx.page_url), page_url);
  (void)browser_fetch_origin(page_url, g_rt_ctx.origin, sizeof(g_rt_ctx.origin));
  rt_extract_host(g_rt_ctx.origin, g_rt_ctx.cookie_host, sizeof(g_rt_ctx.cookie_host));

  hooks.alloc = rt_alloc_cb;
  hooks.free = rt_free_cb;
  hooks.yield = rt_yield_cb;
  hooks.fetch = rt_fetch_cb;
  hooks.storage_get = rt_storage_get_cb;
  hooks.storage_set = rt_storage_set_cb;
  hooks.storage_del = rt_storage_del_cb;
  hooks.storage_clr = rt_storage_clr_cb;
  hooks.query_all = rt_query_cb;
  hooks.get_rect = rt_get_rect_cb;
  hooks.cookie_get = rt_cookie_get_cb;
  hooks.cookie_set = rt_cookie_set_cb;
  hooks.get_computed_style = rt_computed_style_cb;
  hooks.user_ctx = &g_rt_ctx;

  if (j2_init(&g_j2_vm, &page->dom, page_url, &hooks) != 0) return 0;
  g_j2_vm.max_steps = RT_SCRIPT_MAX_STEPS;
  g_j2_vm.vp_w = page_width;
  g_j2_vm.vp_h = page_height;
  g_j2_vm.now_ms = (uint64_t)(now_ticks > 0 ? now_ticks : 1L) * 10u;
  g_j2_vm.prng = (uint32_t)(g_j2_vm.now_ms ^ 0x5A3C91E7u);
  if (g_j2_vm.prng == 0u) g_j2_vm.prng = 0x13579BDFu;
  g_rt_active = 1;

  {
    uint64_t start_ms = rt_now_ms();
    /* 3. Execute inline <script> blocks when CSP permits them.
     * Defer DOMContentLoaded/load until after external scripts finish. */
    if (!fetch || http_csp_allow_inline_script(&fetch->csp)) {
      (void)j2_run_inline_scripts(&g_j2_vm);
    } else {
      fetch->privacy.csp_blocked++;
    }

    /* 4. Fetch & run allowed external <script src="..."> within wall-clock budget. */
    if (res && fetch && scratch_resp && !compatibility_mode) {
      size_t i;
      for (i = 0u; i < res->script_count && i < BROWSER_RESOURCES_MAX_SCRIPTS;
           ++i) {
        const char *surl = res->script_urls[i];
        int rc;
        uint64_t cur_ms = rt_now_ms();
        if (start_ms > 0u && cur_ms >= start_ms &&
            (cur_ms - start_ms) >= RT_START_BUDGET_MS)
          break;
        rt_yield_cb(NULL);
        rc = rt_fetch_follow(fetch, page_secure, now_ticks,
                             HTTP_CSP_SCRIPT_SRC, surl, NULL, NULL, 0u,
                             scratch_resp);
        if (rc >= 0 && scratch_resp->status_code >= 200 &&
            scratch_resp->status_code < 300 && scratch_resp->body &&
            scratch_resp->body_len > 0u &&
            scratch_resp->body_len <= RT_MAX_EXT_SCRIPT_BYTES) {
          (void)j2_eval(&g_j2_vm, (const char *)scratch_resp->body,
                        scratch_resp->body_len, &rv);
          j2_drain_microtasks(&g_j2_vm);
        }
        rt_yield_cb(NULL);
      }
    }
  }

  /* 5. Deferred <script type="module"> graphs run after classic scripts and
   * before DOMContentLoaded / load (HTML spec order). */
  if (!compatibility_mode) {
    (void)browser_app_run_modules(&g_j2_vm, page_url, rt_mod_fetch_cb,
                                  rt_mod_allow_inline_cb, &g_rt_ctx);
  }

  (void)j2_dispatch_simple(&g_j2_vm, "DOMContentLoaded", CAPY_DOM_NONE);
  (void)j2_dispatch_simple(&g_j2_vm, "load", CAPY_DOM_NONE);
  rt_drain_dynamic_scripts();
  j2_drain_microtasks(&g_j2_vm);
  (void)rt_relayout_if_dirty(page, page_url, page_width);
  if (rt_check_js_redirect(page_url, out_redirect, out_redirect_cap)) return 1;
  return 0;
}

int browser_rt_tick(struct capy_page *page, const char *page_url,
                    uint32_t page_width, uint64_t now_ms,
                    char *out_redirect, size_t out_redirect_cap) {
  int redraw = 0;
  if (!g_rt_active || !page) return 0;
  (void)j2_tick(&g_j2_vm, now_ms);
  rt_drain_dynamic_scripts();
  j2_drain_microtasks(&g_j2_vm);
  if (rt_relayout_if_dirty(page, page_url, page_width)) redraw = 1;
  if (g_j2_vm.canvas_dirty) {
    g_j2_vm.canvas_dirty = 0;
    redraw = 1;
  }
  if (rt_check_js_redirect(page_url, out_redirect, out_redirect_cap)) return 2;
  return redraw;
}

static void rt_map_keycode(uint32_t keycode, char *key_name, size_t cap,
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
  rt_copy(key_name, cap, name);
  *js_code = kc;
}

int browser_rt_dispatch_key(struct capy_page *page, const char *page_url,
                            uint32_t page_width, const char *event_type,
                            uint32_t keycode, char *out_redirect,
                            size_t out_redirect_cap) {
  char key_name[16];
  int js_code = 0, redraw = 0;
  if (!g_rt_active || !page || !event_type) return 0;
  rt_map_keycode(keycode, key_name, sizeof(key_name), &js_code);
  if (key_name[0] == '\0') return 0;
  (void)j2_dispatch_key(&g_j2_vm, event_type, key_name, js_code);
  rt_drain_dynamic_scripts();
  j2_drain_microtasks(&g_j2_vm);
  if (rt_relayout_if_dirty(page, page_url, page_width)) redraw = 1;
  if (g_j2_vm.canvas_dirty) { g_j2_vm.canvas_dirty = 0; redraw = 1; }
  if (rt_check_js_redirect(page_url, out_redirect, out_redirect_cap)) return 2;
  return redraw;
}

int browser_rt_dispatch_mouse_px(struct capy_page *page, const char *page_url,
                                 uint32_t page_width, const char *event_type,
                                 int32_t mouse_x, int32_t mouse_y,
                                 uint32_t page_y, int32_t scroll_y,
                                 uint32_t cell_w, uint32_t cell_h, int button,
                                 const struct capy_dl_px *dl_px,
                                 char *out_redirect, size_t out_redirect_cap) {
  size_t i, target = CAPY_DOM_NONE;
  int rel_x = (int)mouse_x;
  int rel_y = (int)(mouse_y - (int32_t)page_y + scroll_y);
  int redraw = 0;
  if (!g_rt_active || !page || !event_type || mouse_y < (int32_t)page_y)
    return 0;
  if (dl_px && dl_px->node_count > 0u) {
    int32_t py = mouse_y - (int32_t)page_y;
    for (i = dl_px->node_count; i > 0u; --i) {
      const struct capy_dl_px_node *nd = &dl_px->nodes[i - 1u];
      int32_t ny = nd->is_fixed ? nd->y : (nd->y - scroll_y);
      if (nd->dom_node == CAPY_DOM_NONE) continue;
      if (nd->has_clip) {
        int32_t cl_y = nd->is_fixed ? nd->clip_y : (nd->clip_y - scroll_y);
        if (mouse_x < nd->clip_x || mouse_x >= nd->clip_x + nd->clip_w ||
            py < cl_y || py >= cl_y + nd->clip_h)
          continue;
      }
      if (mouse_x >= nd->x && mouse_x < nd->x + nd->w &&
          py >= ny && py < ny + nd->h) {
        if (nd->kind == CAPY_DL_PX_LINK) continue;
        target = nd->dom_node;
        rel_x = (int)(mouse_x - nd->x);
        rel_y = (int)(py - ny);
        break;
      }
    }
  } else {
    for (i = page->display_list.node_count; i > 0u; --i) {
      const struct capy_dl_node *nd = &page->display_list.nodes[i - 1u];
      int64_t x0 = (int64_t)nd->x * (int64_t)cell_w;
      int64_t y0 = (int64_t)page_y + (int64_t)nd->y * (int64_t)cell_h - (int64_t)scroll_y;
      int64_t w = (int64_t)(nd->width > 0 ? nd->width : 1) * (int64_t)cell_w;
      int64_t h = (int64_t)(nd->height > 0 ? nd->height : 1) * (int64_t)cell_h;
      if (nd->dom_node == CAPY_DOM_NONE) continue;
      if ((int64_t)mouse_x >= x0 && (int64_t)mouse_x < x0 + w &&
          (int64_t)mouse_y >= y0 && (int64_t)mouse_y < y0 + h) {
        target = nd->dom_node;
        if (nd->kind == CAPY_DL_CANVAS) {
          rel_x = (int)((int64_t)mouse_x - x0);
          rel_y = (int)((int64_t)mouse_y - y0);
          break;
        }
      }
    }
  }
  (void)j2_dispatch_mouse(&g_j2_vm, event_type, rel_x, rel_y, button, target);
  rt_drain_dynamic_scripts();
  j2_drain_microtasks(&g_j2_vm);
  if (rt_relayout_if_dirty(page, page_url, page_width)) redraw = 1;
  if (g_j2_vm.canvas_dirty) { g_j2_vm.canvas_dirty = 0; redraw = 1; }
  if (rt_check_js_redirect(page_url, out_redirect, out_redirect_cap)) return 2;
  return redraw;
}

int browser_rt_dispatch_mouse(struct capy_page *page, const char *page_url,
                              uint32_t page_width, const char *event_type,
                              int32_t mouse_x, int32_t mouse_y,
                              uint32_t page_y, int32_t scroll_y,
                              uint32_t cell_w, uint32_t cell_h, int button,
                              char *out_redirect, size_t out_redirect_cap) {
  return browser_rt_dispatch_mouse_px(page, page_url, page_width, event_type,
                                      mouse_x, mouse_y, page_y, scroll_y,
                                      cell_w, cell_h, button, NULL,
                                      out_redirect, out_redirect_cap);
}

int browser_rt_resolve_canvas(void *ctx, size_t dom_node,
                              const uint32_t **pixels, uint32_t *width,
                              uint32_t *height) {
  const struct capy_js_canvas *c;
  (void)ctx;
  if (!g_rt_active || !pixels || !width || !height) return 0;
  c = j2_get_canvas(&g_j2_vm, dom_node);
  if (!c || !c->in_use || c->width == 0u || c->height == 0u) return 0;
  *pixels = c->pixels;
  *width = c->width;
  *height = c->height;
  return 1;
}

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

#define RT_MAX_EXT_SCRIPT_BYTES (512u * 1024u)
#define RT_ARENA_BYTES (16u * 1024u * 1024u)
#define RT_STORAGE_ORIGINS 4u
#define RT_STORAGE_KEYS 32u
#define RT_STORAGE_KEY_MAX 48u
#define RT_STORAGE_VAL_MAX 256u
#define RT_STORAGE_FILE "/home/admin/.config/capybrowser/storage.dat"

struct rt_blk {
  size_t size; /* payload bytes, 16-byte aligned */
  uint32_t free;
  uint32_t magic;
  struct rt_blk *next;
  uint64_t pad;
};

#define RT_BLK_MAGIC 0x434A3242u

struct rt_kv {
  uint8_t used;
  char key[RT_STORAGE_KEY_MAX];
  char val[RT_STORAGE_VAL_MAX];
};

struct rt_origin_store {
  uint8_t used;
  char origin[96];
  struct rt_kv local[RT_STORAGE_KEYS];
  struct rt_kv session[RT_STORAGE_KEYS];
};

struct rt_ctx {
  struct browser_fetch_ctx *fetch;
  struct http_response *scratch_resp;
  int page_secure;
  long now_ticks;
  char origin[96];
  char page_url[BROWSER_NAVIGATION_URL_MAX];
};

/* Lives in .bss (never on the 64 KiB ring-3 stack). */
static struct j2_vm g_j2_vm;
static struct rt_ctx g_rt_ctx;
static struct rt_origin_store g_stores[RT_STORAGE_ORIGINS];
static int g_rt_active;
static int g_stores_loaded;

#if !RT_HOST_BUILD
static uint8_t *g_arena_base;
static struct rt_blk *g_arena_head;
#endif

static char rt_lower(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

#if !RT_HOST_BUILD
static size_t rt_strlen(const char *s) {
  size_t n = 0u;
  if (!s) return 0u;
  while (s[n]) n++;
  return n;
}
#endif

static void rt_copy(char *dst, size_t cap, const char *src) {
  size_t i = 0u;
  if (!dst || cap == 0u) return;
  if (!src) { dst[0] = '\0'; return; }
  while (src[i] && i + 1u < cap) { dst[i] = src[i]; i++; }
  dst[i] = '\0';
}

static int rt_eq(const char *a, const char *b) {
  size_t i = 0u;
  if (!a || !b) return 0;
  while (a[i] && b[i]) {
    if (a[i] != b[i]) return 0;
    i++;
  }
  return a[i] == b[i];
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

/* ---- Origin-scoped localStorage / sessionStorage ------------------------ */

static void rt_storage_load_disk(void) {
  if (g_stores_loaded) return;
  g_stores_loaded = 1;
#if !RT_HOST_BUILD
  {
    char buf[4096];
    int fd = capy_open(RT_STORAGE_FILE, CAPY_O_RDONLY);
    size_t len = 0u, pos = 0u;
    if (fd < 0) return;
    while (len + 1u < sizeof(buf)) {
      long r = capy_read(fd, buf + len, sizeof(buf) - 1u - len);
      if (r <= 0) break;
      len += (size_t)r;
    }
    (void)capy_close(fd);
    buf[len] = '\0';
    while (pos < len) {
      char origin[96], key[RT_STORAGE_KEY_MAX], val[RT_STORAGE_VAL_MAX];
      size_t oi = 0u, ki = 0u, vi = 0u, s, k;
      while (pos < len && buf[pos] != '\t' && buf[pos] != '\n') {
        if (oi + 1u < sizeof(origin)) origin[oi++] = buf[pos];
        pos++;
      }
      origin[oi] = '\0';
      if (pos >= len || buf[pos] != '\t') { while (pos < len && buf[pos] != '\n') pos++; pos++; continue; }
      pos++;
      while (pos < len && buf[pos] != '\t' && buf[pos] != '\n') {
        if (ki + 1u < sizeof(key)) key[ki++] = buf[pos];
        pos++;
      }
      key[ki] = '\0';
      if (pos >= len || buf[pos] != '\t') { while (pos < len && buf[pos] != '\n') pos++; pos++; continue; }
      pos++;
      while (pos < len && buf[pos] != '\n') {
        if (vi + 1u < sizeof(val)) val[vi++] = buf[pos];
        pos++;
      }
      val[vi] = '\0';
      if (pos < len && buf[pos] == '\n') pos++;
      if (!origin[0] || !key[0]) continue;
      for (s = 0u; s < RT_STORAGE_ORIGINS; ++s) {
        if (g_stores[s].used && rt_eq(g_stores[s].origin, origin)) break;
        if (!g_stores[s].used) {
          g_stores[s].used = 1u;
          rt_copy(g_stores[s].origin, sizeof(g_stores[s].origin), origin);
          break;
        }
      }
      if (s < RT_STORAGE_ORIGINS) {
        for (k = 0u; k < RT_STORAGE_KEYS; ++k) {
          if (!g_stores[s].local[k].used) {
            g_stores[s].local[k].used = 1u;
            rt_copy(g_stores[s].local[k].key, RT_STORAGE_KEY_MAX, key);
            rt_copy(g_stores[s].local[k].val, RT_STORAGE_VAL_MAX, val);
            break;
          }
        }
      }
    }
  }
#endif
}

static void rt_storage_save_disk(void) {
#if !RT_HOST_BUILD
  char buf[4096];
  size_t pos = 0u, s, k;
  int fd;
  if (g_rt_ctx.fetch && g_rt_ctx.fetch->privacy_mode == HTTP_PRIVACY_STRICT)
    return;
  for (s = 0u; s < RT_STORAGE_ORIGINS; ++s) {
    if (!g_stores[s].used) continue;
    for (k = 0u; k < RT_STORAGE_KEYS; ++k) {
      size_t ol, kl, vl;
      if (!g_stores[s].local[k].used) continue;
      ol = rt_strlen(g_stores[s].origin);
      kl = rt_strlen(g_stores[s].local[k].key);
      vl = rt_strlen(g_stores[s].local[k].val);
      if (pos + ol + kl + vl + 4u >= sizeof(buf)) break;
      {
        size_t i;
        for (i = 0u; i < ol; ++i) buf[pos++] = g_stores[s].origin[i];
        buf[pos++] = '\t';
        for (i = 0u; i < kl; ++i) buf[pos++] = g_stores[s].local[k].key[i];
        buf[pos++] = '\t';
        for (i = 0u; i < vl; ++i) {
          char c = g_stores[s].local[k].val[i];
          buf[pos++] = (c == '\n' || c == '\t') ? ' ' : c;
        }
        buf[pos++] = '\n';
      }
    }
  }
  fd = capy_open(RT_STORAGE_FILE, CAPY_O_WRONLY | CAPY_O_CREAT | CAPY_O_TRUNC);
  if (fd >= 0) {
    if (pos > 0u) (void)capy_write(fd, buf, pos);
    (void)capy_close(fd);
  }
#endif
}

static struct rt_origin_store *rt_get_store(const char *origin, int create) {
  size_t i;
  if (!origin || !origin[0]) return NULL;
  for (i = 0u; i < RT_STORAGE_ORIGINS; ++i) {
    if (g_stores[i].used && rt_eq(g_stores[i].origin, origin))
      return &g_stores[i];
  }
  if (!create) return NULL;
  for (i = 0u; i < RT_STORAGE_ORIGINS; ++i) {
    if (!g_stores[i].used) {
      g_stores[i].used = 1u;
      rt_copy(g_stores[i].origin, sizeof(g_stores[i].origin), origin);
      return &g_stores[i];
    }
  }
  return &g_stores[0];
}

static int rt_storage_get_cb(void *ctx, int is_session, const char *key,
                             char *out_val, size_t out_cap) {
  struct rt_ctx *rc = (struct rt_ctx *)ctx;
  struct rt_origin_store *st = rt_get_store(rc ? rc->origin : NULL, 0);
  struct rt_kv *tbl;
  size_t i;
  if (!st || !key || !out_val || out_cap == 0u) return 0;
  tbl = is_session ? st->session : st->local;
  for (i = 0u; i < RT_STORAGE_KEYS; ++i) {
    if (tbl[i].used && rt_eq(tbl[i].key, key)) {
      rt_copy(out_val, out_cap, tbl[i].val);
      return 1;
    }
  }
  return 0;
}

static void rt_storage_set_cb(void *ctx, int is_session, const char *key,
                              const char *val) {
  struct rt_ctx *rc = (struct rt_ctx *)ctx;
  struct rt_origin_store *st = rt_get_store(rc ? rc->origin : NULL, 1);
  struct rt_kv *tbl;
  size_t i, empty = RT_STORAGE_KEYS;
  if (!st || !key || !val) return;
  tbl = is_session ? st->session : st->local;
  for (i = 0u; i < RT_STORAGE_KEYS; ++i) {
    if (tbl[i].used && rt_eq(tbl[i].key, key)) {
      rt_copy(tbl[i].val, RT_STORAGE_VAL_MAX, val);
      if (!is_session) rt_storage_save_disk();
      return;
    }
    if (!tbl[i].used && empty == RT_STORAGE_KEYS) empty = i;
  }
  if (empty < RT_STORAGE_KEYS) {
    tbl[empty].used = 1u;
    rt_copy(tbl[empty].key, RT_STORAGE_KEY_MAX, key);
    rt_copy(tbl[empty].val, RT_STORAGE_VAL_MAX, val);
    if (!is_session) rt_storage_save_disk();
  }
}

static void rt_storage_del_cb(void *ctx, int is_session, const char *key) {
  struct rt_ctx *rc = (struct rt_ctx *)ctx;
  struct rt_origin_store *st = rt_get_store(rc ? rc->origin : NULL, 0);
  struct rt_kv *tbl;
  size_t i;
  if (!st || !key) return;
  tbl = is_session ? st->session : st->local;
  for (i = 0u; i < RT_STORAGE_KEYS; ++i) {
    if (tbl[i].used && rt_eq(tbl[i].key, key)) {
      tbl[i].used = 0u;
      if (!is_session) rt_storage_save_disk();
      return;
    }
  }
}

static void rt_storage_clr_cb(void *ctx, int is_session) {
  struct rt_ctx *rc = (struct rt_ctx *)ctx;
  struct rt_origin_store *st = rt_get_store(rc ? rc->origin : NULL, 0);
  struct rt_kv *tbl;
  size_t i;
  if (!st) return;
  tbl = is_session ? st->session : st->local;
  for (i = 0u; i < RT_STORAGE_KEYS; ++i) tbl[i].used = 0u;
  if (!is_session) rt_storage_save_disk();
}

/* ---- CSP/SSRF/anti-tracking gated fetch() hook -------------------------- */

static int rt_fetch_cb(void *ctx, const char *method, const char *url,
                       const char *content_type, const char *req_body,
                       size_t req_body_len, char **out_body, size_t *out_len,
                       int *out_status) {
  struct rt_ctx *rc = (struct rt_ctx *)ctx;
  char resolved[BROWSER_NAVIGATION_URL_MAX];
  const char *target = url;
  int res;
  if (!rc || !rc->fetch || !rc->scratch_resp || !url || !out_body || !out_len ||
      !out_status)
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
  if (!browser_fetch_subresource_allowed_ex(rc->fetch, rc->page_secure,
                                            HTTP_CSP_DEFAULT_SRC, target))
    return -1;
  if (method && (rt_prefix_ci(method, "POST") || rt_prefix_ci(method, "PUT"))) {
    res = browser_fetch_post_ex(
        rc->fetch, target,
        (content_type && content_type[0]) ? content_type : "application/json",
        (const uint8_t *)req_body, req_body_len, NULL, 0, NULL,
        rc->scratch_resp, rc->now_ticks);
  } else {
    res = browser_fetch_get(rc->fetch, target, rc->scratch_resp, rc->now_ticks);
  }
  if (res < 0 || rc->scratch_resp->status_code <= 0) return -1;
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

/* ---- Public runtime entry points ---------------------------------------- */

void browser_rt_reset(void) {
  if (g_rt_active) {
    j2_destroy(&g_j2_vm);
    g_rt_active = 0;
  }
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
  rt_storage_load_disk();
  g_rt_ctx.fetch = fetch;
  g_rt_ctx.scratch_resp = scratch_resp;
  g_rt_ctx.page_secure = page_secure;
  g_rt_ctx.now_ticks = now_ticks;
  rt_copy(g_rt_ctx.page_url, sizeof(g_rt_ctx.page_url), page_url);
  rt_extract_host(page_url, g_rt_ctx.origin, sizeof(g_rt_ctx.origin));

  hooks.alloc = rt_alloc_cb;
  hooks.free = rt_free_cb;
  hooks.yield = rt_yield_cb;
  hooks.fetch = rt_fetch_cb;
  hooks.storage_get = rt_storage_get_cb;
  hooks.storage_set = rt_storage_set_cb;
  hooks.storage_del = rt_storage_del_cb;
  hooks.storage_clr = rt_storage_clr_cb;
  hooks.query_all = rt_query_cb;
  hooks.user_ctx = &g_rt_ctx;

  if (j2_init(&g_j2_vm, &page->dom, page_url, &hooks) != 0) return 0;
  g_j2_vm.vp_w = page_width;
  g_j2_vm.vp_h = page_height;
  g_j2_vm.now_ms = (uint64_t)(now_ticks > 0 ? now_ticks : 1L) * 10u;
  g_j2_vm.prng = (uint32_t)(g_j2_vm.now_ms ^ 0x5A3C91E7u);
  if (g_j2_vm.prng == 0u) g_j2_vm.prng = 0x13579BDFu;
  g_rt_active = 1;

  /* 3. Execute inline <script> blocks when CSP permits them. */
  if (!fetch || http_csp_allow_inline_script(&fetch->csp)) {
    (void)j2_run_page_scripts(&g_j2_vm);
    j2_drain_microtasks(&g_j2_vm);
  } else {
    fetch->privacy.csp_blocked++;
  }

  /* 4. Fetch & run allowed external <script src="..."> in document order. */
  if (res && fetch && scratch_resp && !compatibility_mode) {
    size_t i;
    for (i = 0u; i < res->script_count && i < BROWSER_RESOURCES_MAX_SCRIPTS;
         ++i) {
      const char *surl = res->script_urls[i];
      int rc;
      if (!browser_fetch_subresource_allowed_ex(fetch, page_secure,
                                                HTTP_CSP_SCRIPT_SRC, surl))
        continue;
      rc = browser_fetch_get(fetch, surl, scratch_resp, now_ticks);
      if (rc >= 0 && scratch_resp->status_code >= 200 &&
          scratch_resp->status_code < 300 && scratch_resp->body &&
          scratch_resp->body_len > 0u &&
          scratch_resp->body_len <= RT_MAX_EXT_SCRIPT_BYTES) {
        (void)j2_eval(&g_j2_vm, (const char *)scratch_resp->body,
                      scratch_resp->body_len, &rv);
        j2_drain_microtasks(&g_j2_vm);
      }
    }
  }

  (void)j2_dispatch_simple(&g_j2_vm, "DOMContentLoaded", CAPY_DOM_NONE);
  (void)j2_dispatch_simple(&g_j2_vm, "load", CAPY_DOM_NONE);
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
  size_t i, target = CAPY_DOM_NONE;
  int rel_x = (int)mouse_x;
  int rel_y = (int)(mouse_y - (int32_t)page_y + scroll_y);
  int redraw = 0;
  if (!g_rt_active || !page || !event_type || mouse_y < (int32_t)page_y)
    return 0;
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
  (void)j2_dispatch_mouse(&g_j2_vm, event_type, rel_x, rel_y, button, target);
  j2_drain_microtasks(&g_j2_vm);
  if (rt_relayout_if_dirty(page, page_url, page_width)) redraw = 1;
  if (g_j2_vm.canvas_dirty) { g_j2_vm.canvas_dirty = 0; redraw = 1; }
  if (rt_check_js_redirect(page_url, out_redirect, out_redirect_cap)) return 2;
  return redraw;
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

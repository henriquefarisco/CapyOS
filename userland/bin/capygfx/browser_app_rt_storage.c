/*
 * userland/bin/capygfx/browser_app_rt_storage.c — Origin-scoped persistent
 * localStorage / sessionStorage backend for CapyJS 2.0 (lazy capy_mmap/calloc).
 */
#include "browser_app_runtime.h"

#include "net/http_cookies.h"
#include "net/http_privacy.h"

#if defined(__STDC_HOSTED__) && (__STDC_HOSTED__ == 1)
#include <stdlib.h>
#define RTS_HOST_BUILD 1
#else
#include <capylibc/capylibc.h>
#define RTS_HOST_BUILD 0
#endif

#define RT_STORAGE_ORIGINS 64u
#define RT_STORAGE_ORIGIN_MAX 272u
#define RT_STORAGE_KEYS 256u
#define RT_STORAGE_KEY_MAX 48u
#define RT_STORAGE_VAL_MAX 2048u
#define RT_STORAGE_FILE "/home/admin/.config/capybrowser/storage.dat"
#define RT_STORAGE_TMP  "/home/admin/.config/capybrowser/storage.dat.tmp"
#define RT_COOKIES_FILE "/home/admin/.config/capybrowser/cookies.dat"
#define RT_COOKIES_TMP  "/home/admin/.config/capybrowser/cookies.dat.tmp"
#define RT_STORAGE_MAGIC "CPYS1\n"

#define RTS_OK          0
#define RTS_ERR_QUOTA   (-1)
#define RTS_ERR_PRIVATE (-2)
#define RTS_ERR_INVAL   (-3)

struct rt_kv {
  uint8_t used;
  uint32_t context_id; /* 0 = localStorage (shared per origin) */
  char key[RT_STORAGE_KEY_MAX];
  char val[RT_STORAGE_VAL_MAX];
};

struct rt_origin_store {
  uint8_t used;
  char origin[RT_STORAGE_ORIGIN_MAX];
  struct rt_kv *local;
  struct rt_kv *session;
};

static struct rt_origin_store *g_stores;
static int g_stores_loaded;
#if !RTS_HOST_BUILD
static char g_storage_io_buf[65536];
static char g_storage_parse_origin[RT_STORAGE_ORIGIN_MAX];
static char g_storage_parse_key[RT_STORAGE_KEY_MAX];
static char g_storage_parse_val[RT_STORAGE_VAL_MAX];
#endif

static void rts_copy(char *dst, size_t cap, const char *src) {
  size_t i = 0u;
  if (!dst || cap == 0u) return;
  if (!src) { dst[0] = '\0'; return; }
  while (src[i] && i + 1u < cap) { dst[i] = src[i]; i++; }
  dst[i] = '\0';
}

static int rts_eq(const char *a, const char *b) {
  size_t i = 0u;
  if (!a || !b) return 0;
  while (a[i] && b[i]) {
    if (a[i] != b[i]) return 0;
    i++;
  }
  return a[i] == b[i];
}

static size_t rts_strlen(const char *s) {
  size_t n = 0u;
  if (!s) return 0u;
  while (s[n]) n++;
  return n;
}

static struct rt_kv *rts_ensure_tbl(struct rt_origin_store *st, int is_session) {
  struct rt_kv **slot;
  if (!st) return NULL;
  slot = is_session ? &st->session : &st->local;
  if (*slot) return *slot;
#if RTS_HOST_BUILD
  *slot = (struct rt_kv *)calloc(RT_STORAGE_KEYS, sizeof(struct rt_kv));
#else
  {
    void *p = capy_mmap(NULL, RT_STORAGE_KEYS * sizeof(struct rt_kv),
                        CAPY_PROT_READ | CAPY_PROT_WRITE, 0u);
    if (p && p != (void *)-1) *slot = (struct rt_kv *)p;
  }
#endif
  return *slot;
}

static struct rt_origin_store *rts_ensure_stores(void) {
  if (g_stores) return g_stores;
#if RTS_HOST_BUILD
  g_stores = (struct rt_origin_store *)calloc(RT_STORAGE_ORIGINS,
                                              sizeof(*g_stores));
#else
  {
    void *p = capy_mmap(NULL, RT_STORAGE_ORIGINS * sizeof(*g_stores),
                        CAPY_PROT_READ | CAPY_PROT_WRITE, 0u);
    if (p && p != (void *)-1) g_stores = (struct rt_origin_store *)p;
  }
#endif
  return g_stores;
}

void browser_rt_storage_load_disk(void) {
  if (g_stores_loaded) return;
  g_stores_loaded = 1;
  if (!rts_ensure_stores()) return;
#if !RTS_HOST_BUILD
  {
    char *buf = g_storage_io_buf;
    int fd = capy_open(RT_STORAGE_FILE, CAPY_O_RDONLY);
    size_t len = 0u, pos = 0u;
    if (fd < 0) return;
    while (len + 1u < sizeof(g_storage_io_buf)) {
      long r = capy_read(fd, buf + len, sizeof(g_storage_io_buf) - 1u - len);
      if (r <= 0) break;
      len += (size_t)r;
    }
    (void)capy_close(fd);
    buf[len] = '\0';
    if (len >= 6u && buf[0] == 'C' && buf[1] == 'P' && buf[2] == 'Y' &&
        buf[3] == 'S' && buf[4] == '1' && buf[5] == '\n') {
      pos = 6u; /* P16 versioned format header */
    }
    while (pos < len) {
      char *origin = g_storage_parse_origin;
      char *key = g_storage_parse_key;
      char *val = g_storage_parse_val;
      size_t oi = 0u, ki = 0u, vi = 0u, s, k;
      int overflow = 0;
      while (pos < len && buf[pos] != '\t' && buf[pos] != '\n') {
        if (oi + 1u < RT_STORAGE_ORIGIN_MAX) origin[oi++] = buf[pos];
        else overflow = 1;
        pos++;
      }
      origin[oi] = '\0';
      if (overflow || pos >= len || buf[pos] != '\t') {
        while (pos < len && buf[pos] != '\n') pos++;
        if (pos < len) pos++;
        continue;
      }
      pos++;
      while (pos < len && buf[pos] != '\t' && buf[pos] != '\n') {
        if (ki + 1u < RT_STORAGE_KEY_MAX) key[ki++] = buf[pos];
        else overflow = 1;
        pos++;
      }
      key[ki] = '\0';
      if (overflow || pos >= len || buf[pos] != '\t') {
        while (pos < len && buf[pos] != '\n') pos++;
        if (pos < len) pos++;
        continue;
      }
      pos++;
      while (pos < len && buf[pos] != '\n') {
        if (vi + 1u < RT_STORAGE_VAL_MAX) val[vi++] = buf[pos];
        pos++;
      }
      val[vi] = '\0';
      if (pos < len && buf[pos] == '\n') pos++;
      if (!origin[0] || !key[0]) continue;
      for (s = 0u; s < RT_STORAGE_ORIGINS; ++s) {
        if (g_stores[s].used && rts_eq(g_stores[s].origin, origin)) break;
        if (!g_stores[s].used) {
          g_stores[s].used = 1u;
          rts_copy(g_stores[s].origin, sizeof(g_stores[s].origin), origin);
          break;
        }
      }
      if (s < RT_STORAGE_ORIGINS) {
        struct rt_kv *tbl = rts_ensure_tbl(&g_stores[s], 0);
        if (tbl) {
          for (k = 0u; k < RT_STORAGE_KEYS; ++k) {
            if (!tbl[k].used) {
              tbl[k].used = 1u;
              rts_copy(tbl[k].key, RT_STORAGE_KEY_MAX, key);
              rts_copy(tbl[k].val, RT_STORAGE_VAL_MAX, val);
              break;
            }
          }
        }
      }
    }
  }
#endif
}

static void rts_save_disk(int privacy_strict) {
#if !RTS_HOST_BUILD
  char *buf = g_storage_io_buf;
  size_t pos = 0u, s, k;
  int fd;
  if (!g_stores || privacy_strict) return;
  {
    static const char magic[] = RT_STORAGE_MAGIC;
    for (size_t m = 0u; m + 1u < sizeof(magic); ++m) buf[pos++] = magic[m];
  }
  for (s = 0u; s < RT_STORAGE_ORIGINS; ++s) {
    if (!g_stores[s].used || !g_stores[s].local) continue;
    for (k = 0u; k < RT_STORAGE_KEYS; ++k) {
      size_t ol, kl, vl, i;
      if (!g_stores[s].local[k].used) continue;
      ol = rts_strlen(g_stores[s].origin);
      kl = rts_strlen(g_stores[s].local[k].key);
      vl = rts_strlen(g_stores[s].local[k].val);
      if (pos + ol + kl + vl + 4u >= sizeof(g_storage_io_buf)) break;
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
  fd = capy_open(RT_STORAGE_TMP, CAPY_O_WRONLY | CAPY_O_CREAT | CAPY_O_TRUNC);
  if (fd >= 0) {
    long ok = 1;
    if (pos > 0u) ok = (capy_write(fd, buf, pos) == (long)pos);
    (void)capy_close(fd);
    if (ok) (void)capy_rename(RT_STORAGE_TMP, RT_STORAGE_FILE);
    else (void)capy_unlink(RT_STORAGE_TMP);
  }
#else
  (void)privacy_strict;
#endif
}

static struct rt_origin_store *rts_get_store(const char *origin, int create) {
  size_t i, olen = rts_strlen(origin);
  if (olen == 0u || olen >= RT_STORAGE_ORIGIN_MAX || !rts_ensure_stores())
    return NULL;
  for (i = 0u; i < RT_STORAGE_ORIGINS; ++i)
    if (g_stores[i].used && rts_eq(g_stores[i].origin, origin)) return &g_stores[i];
  if (!create) return NULL;
  for (i = 0u; i < RT_STORAGE_ORIGINS; ++i) {
    if (!g_stores[i].used) {
      g_stores[i].used = 1u;
      rts_copy(g_stores[i].origin, sizeof(g_stores[i].origin), origin);
      return &g_stores[i];
    }
  }
  return NULL;
}

int browser_rt_storage_get_ctx(const char *origin, uint32_t context_id,
                               int is_session, const char *key,
                               char *out_val, size_t out_cap) {
  struct rt_origin_store *st = rts_get_store(origin, 0);
  struct rt_kv *tbl;
  size_t i;
  uint32_t cid = is_session ? context_id : 0u;
  if (!st || !key || !out_val || out_cap == 0u) return 0;
  tbl = is_session ? st->session : st->local;
  if (!tbl) return 0;
  for (i = 0u; i < RT_STORAGE_KEYS; ++i) {
    if (tbl[i].used && tbl[i].context_id == cid && rts_eq(tbl[i].key, key)) {
      rts_copy(out_val, out_cap, tbl[i].val);
      return 1;
    }
  }
  return 0;
}

int browser_rt_storage_get(const char *origin, int is_session, const char *key,
                           char *out_val, size_t out_cap) {
  return browser_rt_storage_get_ctx(origin, 0u, is_session, key, out_val, out_cap);
}

int browser_rt_storage_set_ex(const char *origin, uint32_t context_id,
                              int is_session, int privacy_strict,
                              const char *key, const char *val) {
  struct rt_origin_store *st;
  struct rt_kv *tbl;
  size_t i, empty = RT_STORAGE_KEYS;
  uint32_t cid = is_session ? context_id : 0u;
  if (!origin || !origin[0] || !key || !key[0] || !val) return RTS_ERR_INVAL;
  if (rts_strlen(key) >= RT_STORAGE_KEY_MAX ||
      rts_strlen(val) >= RT_STORAGE_VAL_MAX) return RTS_ERR_QUOTA;
  st = rts_get_store(origin, 1);
  if (!st) return RTS_ERR_QUOTA; /* never evict/overwrite slot 0 */
  tbl = rts_ensure_tbl(st, is_session);
  if (!tbl) return RTS_ERR_QUOTA;
  for (i = 0u; i < RT_STORAGE_KEYS; ++i) {
    if (tbl[i].used && tbl[i].context_id == cid && rts_eq(tbl[i].key, key)) {
      rts_copy(tbl[i].val, RT_STORAGE_VAL_MAX, val);
      if (!is_session && !privacy_strict) rts_save_disk(privacy_strict);
      return RTS_OK;
    }
    if (!tbl[i].used && empty == RT_STORAGE_KEYS) empty = i;
  }
  if (empty < RT_STORAGE_KEYS) {
    tbl[empty].used = 1u;
    tbl[empty].context_id = cid;
    rts_copy(tbl[empty].key, RT_STORAGE_KEY_MAX, key);
    rts_copy(tbl[empty].val, RT_STORAGE_VAL_MAX, val);
    if (!is_session && !privacy_strict) rts_save_disk(privacy_strict);
    return RTS_OK;
  }
  return RTS_ERR_QUOTA;
}

void browser_rt_storage_set(const char *origin, int is_session,
                            int privacy_strict, const char *key,
                            const char *val) {
  (void)browser_rt_storage_set_ex(origin, 0u, is_session, privacy_strict,
                                  key, val);
}

void browser_rt_storage_del(const char *origin, int is_session,
                            int privacy_strict, const char *key) {
  struct rt_origin_store *st = rts_get_store(origin, 0);
  struct rt_kv *tbl;
  size_t i;
  if (!st || !key) return;
  tbl = is_session ? st->session : st->local;
  if (!tbl) return;
  for (i = 0u; i < RT_STORAGE_KEYS; ++i) {
    if (tbl[i].used && rts_eq(tbl[i].key, key)) {
      tbl[i].used = 0u;
      if (!is_session) rts_save_disk(privacy_strict);
      return;
    }
  }
}

void browser_rt_storage_clr(const char *origin, int is_session,
                            int privacy_strict) {
  struct rt_origin_store *st = rts_get_store(origin, 0);
  struct rt_kv *tbl;
  size_t i;
  if (!st) return;
  tbl = is_session ? st->session : st->local;
  if (!tbl) return;
  for (i = 0u; i < RT_STORAGE_KEYS; ++i) tbl[i].used = 0u;
  if (!is_session) rts_save_disk(privacy_strict);
}

void browser_rt_cookies_load_disk(struct http_cookie_jar *jar, long now) {
#if !RTS_HOST_BUILD
  char *buf = g_storage_io_buf;
  int fd;
  size_t len = 0u;
  if (!jar) return;
  fd = capy_open(RT_COOKIES_FILE, CAPY_O_RDONLY);
  if (fd < 0) return;
  while (len + 1u < sizeof(g_storage_io_buf)) {
    long r = capy_read(fd, buf + len, sizeof(g_storage_io_buf) - 1u - len);
    if (r <= 0) break;
    len += (size_t)r;
  }
  (void)capy_close(fd);
  buf[len] = '\0';
  (void)http_cookie_jar_deserialize(jar, buf, len, now);
#else
  (void)jar;
  (void)now;
#endif
}

void browser_rt_cookies_save_disk(const struct http_cookie_jar *jar,
                                  int privacy_strict, long now) {
#if !RTS_HOST_BUILD
  char *buf = g_storage_io_buf;
  size_t len;
  int fd;
  if (!jar || privacy_strict) return;
  len = http_cookie_jar_serialize(jar, now, buf, sizeof(g_storage_io_buf));
  fd = capy_open(RT_COOKIES_TMP, CAPY_O_WRONLY | CAPY_O_CREAT | CAPY_O_TRUNC);
  if (fd >= 0) {
    long ok = 1;
    if (len > 0u) ok = (capy_write(fd, buf, len) == (long)len);
    (void)capy_close(fd);
    if (ok) (void)capy_rename(RT_COOKIES_TMP, RT_COOKIES_FILE);
    else (void)capy_unlink(RT_COOKIES_TMP);
  }
#else
  (void)jar;
  (void)privacy_strict;
  (void)now;
#endif
}

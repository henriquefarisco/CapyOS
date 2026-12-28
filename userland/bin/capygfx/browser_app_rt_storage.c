/*
 * userland/bin/capygfx/browser_app_rt_storage.c — Origin-scoped persistent
 * localStorage / sessionStorage backend for CapyJS 2.0 (lazy capy_mmap/calloc).
 */
#include "browser_app_runtime.h"
#include "browser_app_sandbox_idb.h"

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
static struct rt_origin_store *g_private_stores;
static int g_private_mode_active;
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

static struct rt_origin_store *rts_ensure_pool(int is_private) {
  struct rt_origin_store **pool = is_private ? &g_private_stores : &g_stores;
  if (*pool) return *pool;
#if RTS_HOST_BUILD
  *pool = (struct rt_origin_store *)calloc(RT_STORAGE_ORIGINS,
                                           sizeof(**pool));
#else
  {
    void *p = capy_mmap(NULL, RT_STORAGE_ORIGINS * sizeof(**pool),
                        CAPY_PROT_READ | CAPY_PROT_WRITE, 0u);
    if (p && p != (void *)-1) *pool = (struct rt_origin_store *)p;
  }
#endif
  return *pool;
}

void browser_rt_storage_set_private_mode(int enabled) {
  g_private_mode_active = enabled ? 1 : 0;
}

void browser_rt_storage_clear_private(void) {
  size_t s, k;
  if (!g_private_stores) return;
  for (s = 0u; s < RT_STORAGE_ORIGINS; ++s) {
    if (g_private_stores[s].local) {
      for (k = 0u; k < RT_STORAGE_KEYS; ++k)
        g_private_stores[s].local[k].used = 0u;
    }
    if (g_private_stores[s].session) {
      for (k = 0u; k < RT_STORAGE_KEYS; ++k)
        g_private_stores[s].session[k].used = 0u;
    }
    g_private_stores[s].used = 0u;
    g_private_stores[s].origin[0] = '\0';
  }
}

void browser_rt_storage_load_disk(void) {
  if (g_private_mode_active || g_stores_loaded) return;
  g_stores_loaded = 1;
  if (!rts_ensure_pool(0)) return;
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

static struct rt_origin_store *rts_get_store_in(int is_private,
                                                const char *origin, int create) {
  struct rt_origin_store *pool;
  size_t i, olen = rts_strlen(origin);
  if (olen == 0u || olen >= RT_STORAGE_ORIGIN_MAX) return NULL;
  pool = rts_ensure_pool(is_private);
  if (!pool) return NULL;
  for (i = 0u; i < RT_STORAGE_ORIGINS; ++i)
    if (pool[i].used && rts_eq(pool[i].origin, origin)) return &pool[i];
  if (!create) return NULL;
  for (i = 0u; i < RT_STORAGE_ORIGINS; ++i) {
    if (!pool[i].used) {
      pool[i].used = 1u;
      rts_copy(pool[i].origin, sizeof(pool[i].origin), origin);
      return &pool[i];
    }
  }
  return NULL;
}

static struct rt_origin_store *rts_get_store(const char *origin, int create) {
  return rts_get_store_in(g_private_mode_active, origin, create);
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
  st = rts_get_store_in(privacy_strict || g_private_mode_active, origin, 1);
  if (!st) return RTS_ERR_QUOTA; /* never evict/overwrite slot 0 */
  tbl = rts_ensure_tbl(st, is_session);
  if (!tbl) return RTS_ERR_QUOTA;
  for (i = 0u; i < RT_STORAGE_KEYS; ++i) {
    if (tbl[i].used && tbl[i].context_id == cid && rts_eq(tbl[i].key, key)) {
      rts_copy(tbl[i].val, RT_STORAGE_VAL_MAX, val);
      if (!is_session && !privacy_strict && !g_private_mode_active)
        rts_save_disk(privacy_strict);
      return RTS_OK;
    }
    if (!tbl[i].used && empty == RT_STORAGE_KEYS) empty = i;
  }
  if (empty < RT_STORAGE_KEYS) {
    tbl[empty].used = 1u;
    tbl[empty].context_id = cid;
    rts_copy(tbl[empty].key, RT_STORAGE_KEY_MAX, key);
    rts_copy(tbl[empty].val, RT_STORAGE_VAL_MAX, val);
    if (!is_session && !privacy_strict && !g_private_mode_active)
      rts_save_disk(privacy_strict);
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
  struct rt_origin_store *st =
      rts_get_store_in(privacy_strict || g_private_mode_active, origin, 0);
  struct rt_kv *tbl;
  size_t i;
  if (!st || !key) return;
  tbl = is_session ? st->session : st->local;
  if (!tbl) return;
  for (i = 0u; i < RT_STORAGE_KEYS; ++i) {
    if (tbl[i].used && rts_eq(tbl[i].key, key)) {
      tbl[i].used = 0u;
      if (!is_session && !privacy_strict && !g_private_mode_active)
        rts_save_disk(privacy_strict);
      return;
    }
  }
}

void browser_rt_storage_clr(const char *origin, int is_session,
                            int privacy_strict) {
  struct rt_origin_store *st =
      rts_get_store_in(privacy_strict || g_private_mode_active, origin, 0);
  struct rt_kv *tbl;
  size_t i;
  if (!st) return;
  tbl = is_session ? st->session : st->local;
  if (!tbl) return;
  for (i = 0u; i < RT_STORAGE_KEYS; ++i) tbl[i].used = 0u;
  if (!is_session && !privacy_strict && !g_private_mode_active)
    rts_save_disk(privacy_strict);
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

/* ---- Origin-Scoped Transactional IndexedDB (moved from sandbox_idb.c) --- */

#define IDB_DISK_FILE "/home/admin/.config/capybrowser/idb.dat"
#define IDB_DISK_TMP  "/home/admin/.config/capybrowser/idb.dat.tmp"

static struct idb_engine *g_idb_normal;
static struct idb_engine *g_idb_private;
static int g_idb_loaded;
static uint32_t g_idb_disk_writes;
#if !RTS_HOST_BUILD
static char g_idb_io_buf[32768];
static struct idb_tx g_idb_load_tx;
#endif

static int idb_rt_eq_c(const char *a, const char *b) {
  size_t i = 0u;
  if (!a || !b) return 0;
  while (a[i] && b[i]) { if (a[i] != b[i]) return 0; i++; }
  return a[i] == b[i];
}

static struct idb_engine *idb_ensure_engine(int private_mode) {
  struct idb_engine **slot = private_mode ? &g_idb_private : &g_idb_normal;
  if (*slot) return *slot;
#if RTS_HOST_BUILD
  *slot = (struct idb_engine *)calloc(1u, sizeof(**slot));
#else
  {
    void *p = capy_mmap(NULL, sizeof(**slot), CAPY_PROT_READ | CAPY_PROT_WRITE, 0u);
    if (p && p != (void *)-1) {
      uint8_t *b = (uint8_t *)p;
      *slot = (struct idb_engine *)p;
      for (size_t z = 0u; z < sizeof(**slot); ++z) b[z] = 0u;
    }
  }
#endif
  if (*slot) idb_engine_init(*slot);
  return *slot;
}

static void idb_load_disk_once(void) {
  if (g_idb_loaded) return;
  g_idb_loaded = 1;
#if !RTS_HOST_BUILD
  {
    struct idb_engine *eng = idb_ensure_engine(0);
    int fd;
    size_t len = 0u, pos = 0u;
    if (!eng) return;
    fd = capy_open(IDB_DISK_FILE, CAPY_O_RDONLY);
    if (fd < 0) return;
    while (len + 1u < sizeof(g_idb_io_buf)) {
      long r = capy_read(fd, g_idb_io_buf + len, sizeof(g_idb_io_buf) - 1u - len);
      if (r <= 0) break;
      len += (size_t)r;
    }
    (void)capy_close(fd);
    g_idb_io_buf[len] = '\0';
    if (len >= 6u && g_idb_io_buf[0] == 'C' && g_idb_io_buf[1] == 'I' &&
        g_idb_io_buf[2] == 'D' && g_idb_io_buf[3] == 'B' &&
        g_idb_io_buf[4] == '1' && g_idb_io_buf[5] == '\n') pos = 6u;
    else return;
    while (pos < len) {
      char orig[IDB_ORIGIN_MAX], name[IDB_NAME_MAX], store[IDB_NAME_MAX];
      char key[IDB_KEY_MAX], val[IDB_VAL_MAX], ver_s[16];
      uint32_t ver = 0u; struct idb_db *db = NULL; size_t k = 0u;
      char *fields[6] = {orig, name, ver_s, store, key, val};
      size_t caps[6] = {sizeof(orig), sizeof(name), sizeof(ver_s),
                        sizeof(store), sizeof(key), sizeof(val)};
      for (int fidx = 0; fidx < 6; ++fidx) {
        size_t p = 0u; char delim = (fidx == 5) ? '\n' : '\t';
        while (pos < len && g_idb_io_buf[pos] != delim && g_idb_io_buf[pos] != '\n') {
          if (p + 1u < caps[fidx]) fields[fidx][p++] = g_idb_io_buf[pos];
          pos++;
        }
        fields[fidx][p] = '\0';
        if (pos < len && g_idb_io_buf[pos] == delim) pos++;
      }
      for (k = 0u; ver_s[k] >= '0' && ver_s[k] <= '9'; ++k)
        ver = ver * 10u + (uint32_t)(ver_s[k] - '0');
      if (ver == 0u) continue;
      if (idb_open(eng, orig, name, ver, &db) == IDB_OK &&
          idb_create_store(db, store) == IDB_OK &&
          idb_tx_begin(db, IDB_TX_READWRITE, &g_idb_load_tx) == IDB_OK) {
        (void)idb_tx_put(&g_idb_load_tx, store, key, val);
        (void)idb_tx_commit(&g_idb_load_tx);
      }
    }
  }
#endif
}

static void idb_flush_disk(int private_mode) {
  if (private_mode || !g_idb_normal) return;
  g_idb_disk_writes++;
#if !RTS_HOST_BUILD
  {
    size_t pos = 0u, d, s, r; int fd;
    static const char magic[] = "CIDB1\n";
    for (size_t m = 0u; m + 1u < sizeof(magic); ++m) g_idb_io_buf[pos++] = magic[m];
    for (d = 0u; d < IDB_MAX_DBS; ++d) {
      const struct idb_db *db = &g_idb_normal->dbs[d];
      if (!db->used) continue;
      for (s = 0u; s < IDB_MAX_STORES; ++s) {
        const struct idb_store *st = &db->stores[s];
        if (!st->used) continue;
        for (r = 0u; r < IDB_MAX_RECORDS; ++r) {
          const struct idb_record *rc = &st->records[r];
          char vbuf[16]; int vn = 0, pi; uint32_t v = db->version; size_t need = 8u;
          const char *parts[6];
          if (!rc->used) continue;
          if (v == 0u) vbuf[vn++] = '0';
          else while (v > 0u && vn < 15) { vbuf[vn++] = (char)('0' + (v % 10u)); v /= 10u; }
          for (int a = 0; a < vn / 2; ++a) { char t = vbuf[a]; vbuf[a] = vbuf[vn - 1 - a]; vbuf[vn - 1 - a] = t; }
          vbuf[vn] = '\0';
          parts[0] = db->origin; parts[1] = db->name; parts[2] = vbuf;
          parts[3] = st->name; parts[4] = rc->key; parts[5] = rc->val;
          for (pi = 0; pi < 6; ++pi) { size_t l = 0u; while (parts[pi][l]) l++; need += l + 1u; }
          if (pos + need >= sizeof(g_idb_io_buf)) break;
          for (pi = 0; pi < 6; ++pi) {
            size_t l = 0u;
            while (parts[pi][l]) { char c = parts[pi][l++]; g_idb_io_buf[pos++] = (c == '\n' || c == '\t') ? ' ' : c; }
            g_idb_io_buf[pos++] = (pi == 5) ? '\n' : '\t';
          }
        }
      }
    }
    fd = capy_open(IDB_DISK_TMP, CAPY_O_WRONLY | CAPY_O_CREAT | CAPY_O_TRUNC);
    if (fd >= 0) {
      long ok = (capy_write(fd, g_idb_io_buf, pos) == (long)pos);
      (void)capy_close(fd);
      if (ok) (void)capy_rename(IDB_DISK_TMP, IDB_DISK_FILE);
      else (void)capy_unlink(IDB_DISK_TMP);
    }
  }
#endif
}

int browser_rt_idb_open(const char *origin, int private_mode, const char *name,
                        uint32_t version, struct idb_db **out_db) {
  struct idb_engine *eng;
  if (!origin || !origin[0] || idb_rt_eq_c(origin, "null")) return IDB_ERR_INVAL;
  if (!private_mode) idb_load_disk_once();
  eng = idb_ensure_engine(private_mode);
  return eng ? idb_open(eng, origin, name, version, out_db) : IDB_ERR_QUOTA;
}
int browser_rt_idb_create_store(struct idb_db *db, const char *s) { return idb_create_store(db, s); }
int browser_rt_idb_tx_begin(struct idb_db *db, enum idb_tx_mode m, struct idb_tx *tx) { return idb_tx_begin(db, m, tx); }
int browser_rt_idb_tx_put(struct idb_tx *tx, const char *s, const char *k, const char *v, int pm) { (void)pm; return idb_tx_put(tx, s, k, v); }
int browser_rt_idb_tx_get(const struct idb_tx *tx, const char *s, const char *k, char *out, size_t cap) { return idb_tx_get(tx, s, k, out, cap); }
int browser_rt_idb_tx_delete(struct idb_tx *tx, const char *s, const char *k, int pm) { (void)pm; return idb_tx_delete(tx, s, k); }
int browser_rt_idb_tx_commit(struct idb_tx *tx, int pm) {
  int rc = idb_tx_commit(tx);
  if (rc == IDB_OK && !pm && tx && tx->mode == IDB_TX_READWRITE) idb_flush_disk(0);
  return rc;
}
int browser_rt_idb_tx_abort(struct idb_tx *tx) { return idb_tx_abort(tx); }
void browser_rt_idb_clear_private(void) { if (g_idb_private) idb_engine_init(g_idb_private); }
void browser_rt_idb_reset_all(void) {
  if (g_idb_normal) idb_engine_init(g_idb_normal);
  if (g_idb_private) idb_engine_init(g_idb_private);
  g_idb_loaded = 0; g_idb_disk_writes = 0u;
}
uint32_t browser_rt_idb_disk_writes(void) { return g_idb_disk_writes; }

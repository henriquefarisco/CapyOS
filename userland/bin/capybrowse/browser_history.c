/*
 * userland/bin/capybrowse/browser_history.c — Persistent per-user browsing
 * history & bookmarks on CAPYFS. Pure freestanding C (no libc).
 */
#include "browser_history.h"

#ifndef UNIT_TEST
#include <capylibc/capylibc.h>
#endif

static char bh_lower(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static size_t bh_len(const char *s) {
  size_t n = 0u;
  if (!s) return 0u;
  while (s[n]) n++;
  return n;
}

static int bh_eq(const char *a, const char *b) {
  size_t i = 0u;
  if (!a || !b) return 0;
  while (a[i] && b[i] && a[i] == b[i]) i++;
  return a[i] == '\0' && b[i] == '\0';
}

static int bh_contains_ci(const char *hay, const char *needle) {
  size_t hlen = bh_len(hay);
  size_t nlen = bh_len(needle);
  size_t i, j;
  if (nlen == 0u) return 1;
  if (nlen > hlen) return 0;
  for (i = 0u; i + nlen <= hlen; ++i) {
    int ok = 1;
    for (j = 0u; j < nlen; ++j) {
      if (bh_lower(hay[i + j]) != bh_lower(needle[j])) {
        ok = 0;
        break;
      }
    }
    if (ok) return 1;
  }
  return 0;
}

static void bh_copy_sanitized(char *dst, size_t cap, const char *src) {
  size_t i = 0u, o = 0u;
  if (!dst || cap == 0u) return;
  if (!src) {
    dst[0] = '\0';
    return;
  }
  while (src[i] && o + 1u < cap) {
    unsigned char c = (unsigned char)src[i++];
    if (c == '\t' || c == '\r' || c == '\n') c = ' ';
    if (c < 0x20u || c == 0x7fu) continue;
    dst[o++] = (char)c;
  }
  dst[o] = '\0';
}

static void bh_copy_str(char *dst, size_t cap, const char *src) {
  size_t i = 0u;
  if (!dst || cap == 0u) return;
  if (!src) {
    dst[0] = '\0';
    return;
  }
  while (src[i] && i + 1u < cap) {
    dst[i] = src[i];
    i++;
  }
  dst[i] = '\0';
}

static int bh_prefix_ci(const char *s, const char *pfx) {
  size_t i = 0u;
  if (!s || !pfx) return 0;
  while (pfx[i]) {
    if (!s[i] || bh_lower(s[i]) != bh_lower(pfx[i])) return 0;
    i++;
  }
  return 1;
}

void browser_history_init(struct browser_history_store *store,
                          const char *storage_dir) {
  if (!store) return;
  store->count = 0u;
  store->bookmark_count = 0u;
  store->private_mode = 0;
  bh_copy_str(store->storage_dir, sizeof(store->storage_dir),
              (storage_dir && storage_dir[0])
                  ? storage_dir
                  : "/home/admin/.config/capybrowser");
}

int browser_history_record(struct browser_history_store *store,
                           int64_t timestamp, const char *title,
                           const char *url) {
  size_t i;
  if (!store || !url || url[0] == '\0') return 0;
  if (store->private_mode) return 0;
  if (!bh_prefix_ci(url, "http://") && !bh_prefix_ci(url, "https://"))
    return 0;
  /* Avoid duplicating identical consecutive visit; update timestamp/title. */
  if (store->count > 0u &&
      bh_eq(store->entries[store->count - 1u].url, url)) {
    store->entries[store->count - 1u].timestamp = timestamp;
    if (title && title[0]) {
      bh_copy_sanitized(store->entries[store->count - 1u].title,
                        sizeof(store->entries[0].title), title);
    }
    return 1;
  }
  if (store->count >= BROWSER_HISTORY_MAX_ENTRIES) {
    for (i = 1u; i < store->count; ++i)
      store->entries[i - 1u] = store->entries[i];
    store->count--;
  }
  {
    struct browser_history_entry *e = &store->entries[store->count++];
    e->timestamp = timestamp;
    bh_copy_sanitized(e->title, sizeof(e->title),
                      (title && title[0]) ? title : url);
    bh_copy_sanitized(e->url, sizeof(e->url), url);
  }
  return 1;
}

int browser_history_delete(struct browser_history_store *store, size_t index) {
  size_t i;
  if (!store || index >= store->count) return 0;
  for (i = index + 1u; i < store->count; ++i)
    store->entries[i - 1u] = store->entries[i];
  store->count--;
  return 1;
}

void browser_history_clear(struct browser_history_store *store) {
  if (!store) return;
  store->count = 0u;
}

size_t browser_history_search(const struct browser_history_store *store,
                              const char *query, size_t *out_indices,
                              size_t max_out) {
  size_t i, found = 0u;
  if (!store || !out_indices || max_out == 0u) return 0u;
  for (i = store->count; i > 0u && found < max_out; --i) {
    const struct browser_history_entry *e = &store->entries[i - 1u];
    if (!query || query[0] == '\0' || bh_contains_ci(e->title, query) ||
        bh_contains_ci(e->url, query)) {
      out_indices[found++] = i - 1u;
    }
  }
  return found;
}

int browser_history_is_bookmarked(const struct browser_history_store *store,
                                  const char *url) {
  size_t i;
  if (!store || !url || !url[0]) return 0;
  for (i = 0u; i < store->bookmark_count; ++i) {
    if (bh_eq(store->bookmarks[i].url, url)) return 1;
  }
  return 0;
}

int browser_history_toggle_bookmark(struct browser_history_store *store,
                                    const char *title, const char *url) {
  size_t i;
  if (!store || !url || !url[0]) return 0;
  for (i = 0u; i < store->bookmark_count; ++i) {
    if (bh_eq(store->bookmarks[i].url, url)) {
      size_t j;
      for (j = i + 1u; j < store->bookmark_count; ++j)
        store->bookmarks[j - 1u] = store->bookmarks[j];
      store->bookmark_count--;
      return 0; /* removed */
    }
  }
  if (store->bookmark_count >= BROWSER_BOOKMARK_MAX_ENTRIES) return 0;
  {
    struct browser_bookmark_entry *b =
        &store->bookmarks[store->bookmark_count++];
    bh_copy_sanitized(b->title, sizeof(b->title),
                      (title && title[0]) ? title : url);
    bh_copy_sanitized(b->url, sizeof(b->url), url);
  }
  return 1; /* added */
}

static size_t bh_append_str(char *buf, size_t cap, size_t pos, const char *s) {
  while (s && *s && pos + 1u < cap) buf[pos++] = *s++;
  if (pos < cap) buf[pos] = '\0';
  return pos;
}

static size_t bh_append_i64(char *buf, size_t cap, size_t pos, int64_t v) {
  char tmp[24];
  int n = 0;
  uint64_t uv;
  if (v < 0) {
    if (pos + 1u < cap) buf[pos++] = '-';
    uv = (uint64_t)(-(v + 1)) + 1u;
  } else {
    uv = (uint64_t)v;
  }
  if (uv == 0u) tmp[n++] = '0';
  else {
    while (uv > 0u && n < (int)sizeof(tmp)) {
      tmp[n++] = (char)('0' + (uv % 10u));
      uv /= 10u;
    }
  }
  while (n > 0 && pos + 1u < cap) buf[pos++] = tmp[--n];
  if (pos < cap) buf[pos] = '\0';
  return pos;
}

size_t browser_history_serialize(const struct browser_history_store *store,
                                 char *buf, size_t cap) {
  size_t i, pos = 0u;
  if (!store || !buf || cap == 0u) return 0u;
  buf[0] = '\0';
  for (i = 0u; i < store->count; ++i) {
    const struct browser_history_entry *e = &store->entries[i];
    size_t start = pos;
    pos = bh_append_i64(buf, cap, pos, e->timestamp);
    pos = bh_append_str(buf, cap, pos, "\t");
    pos = bh_append_str(buf, cap, pos, e->title);
    pos = bh_append_str(buf, cap, pos, "\t");
    pos = bh_append_str(buf, cap, pos, e->url);
    pos = bh_append_str(buf, cap, pos, "\n");
    if (pos + 1u >= cap) {
      buf[start] = '\0';
      return start;
    }
  }
  return pos;
}

size_t browser_history_deserialize(struct browser_history_store *store,
                                   const char *buf, size_t len) {
  size_t p = 0u;
  if (!store || !buf) return 0u;
  store->count = 0u;
  while (p < len && store->count < BROWSER_HISTORY_MAX_ENTRIES) {
    size_t ls = p;
    size_t le, t1, t2;
    int64_t ts = 0;
    int neg = 0;
    size_t k;
    while (p < len && buf[p] != '\n') p++;
    le = p;
    if (p < len && buf[p] == '\n') p++;
    if (le > ls && buf[le - 1u] == '\r') le--;
    t1 = ls;
    while (t1 < le && buf[t1] != '\t') t1++;
    if (t1 >= le) continue;
    t2 = t1 + 1u;
    while (t2 < le && buf[t2] != '\t') t2++;
    if (t2 >= le) continue;
    k = ls;
    if (k < t1 && buf[k] == '-') { neg = 1; k++; }
    while (k < t1 && buf[k] >= '0' && buf[k] <= '9') {
      ts = ts * 10 + (int64_t)(buf[k++] - '0');
    }
    if (neg) ts = -ts;
    {
      struct browser_history_entry *e = &store->entries[store->count];
      size_t title_len = t2 - (t1 + 1u);
      size_t url_len = le - (t2 + 1u);
      size_t j;
      if (url_len == 0u) continue;
      e->timestamp = ts;
      if (title_len >= sizeof(e->title)) title_len = sizeof(e->title) - 1u;
      for (j = 0u; j < title_len; ++j) e->title[j] = buf[t1 + 1u + j];
      e->title[title_len] = '\0';
      if (url_len >= sizeof(e->url)) url_len = sizeof(e->url) - 1u;
      for (j = 0u; j < url_len; ++j) e->url[j] = buf[t2 + 1u + j];
      e->url[url_len] = '\0';
      store->count++;
    }
  }
  return store->count;
}

size_t browser_bookmarks_serialize(const struct browser_history_store *store,
                                   char *buf, size_t cap) {
  size_t i, pos = 0u;
  if (!store || !buf || cap == 0u) return 0u;
  buf[0] = '\0';
  for (i = 0u; i < store->bookmark_count; ++i) {
    size_t start = pos;
    pos = bh_append_str(buf, cap, pos, store->bookmarks[i].title);
    pos = bh_append_str(buf, cap, pos, "\t");
    pos = bh_append_str(buf, cap, pos, store->bookmarks[i].url);
    pos = bh_append_str(buf, cap, pos, "\n");
    if (pos + 1u >= cap) {
      buf[start] = '\0';
      return start;
    }
  }
  return pos;
}

size_t browser_bookmarks_deserialize(struct browser_history_store *store,
                                     const char *buf, size_t len) {
  size_t p = 0u;
  if (!store || !buf) return 0u;
  store->bookmark_count = 0u;
  while (p < len && store->bookmark_count < BROWSER_BOOKMARK_MAX_ENTRIES) {
    size_t ls = p, le, t1;
    while (p < len && buf[p] != '\n') p++;
    le = p;
    if (p < len && buf[p] == '\n') p++;
    if (le > ls && buf[le - 1u] == '\r') le--;
    t1 = ls;
    while (t1 < le && buf[t1] != '\t') t1++;
    if (t1 >= le) continue;
    {
      struct browser_bookmark_entry *b =
          &store->bookmarks[store->bookmark_count];
      size_t tl = t1 - ls;
      size_t ul = le - (t1 + 1u);
      size_t j;
      if (ul == 0u) continue;
      if (tl >= sizeof(b->title)) tl = sizeof(b->title) - 1u;
      for (j = 0u; j < tl; ++j) b->title[j] = buf[ls + j];
      b->title[tl] = '\0';
      if (ul >= sizeof(b->url)) ul = sizeof(b->url) - 1u;
      for (j = 0u; j < ul; ++j) b->url[j] = buf[t1 + 1u + j];
      b->url[ul] = '\0';
      store->bookmark_count++;
    }
  }
  return store->bookmark_count;
}

#ifndef UNIT_TEST
static char g_hist_io_buf[65536];

static void bh_ensure_dirs(const char *dir) {
  char path[160];
  size_t i = 0u;
  if (!dir || dir[0] != '/') return;
  while (dir[i] && i + 1u < sizeof(path)) {
    path[i] = dir[i];
    if (i > 0u && dir[i] == '/') {
      path[i] = '\0';
      (void)capy_mkdir(path);
      path[i] = '/';
    }
    i++;
  }
  path[i] = '\0';
  (void)capy_mkdir(path);
}

static void bh_join_path(char *out, size_t cap, const char *dir,
                         const char *file) {
  size_t pos = 0u;
  pos = bh_append_str(out, cap, pos, dir);
  if (pos > 0u && out[pos - 1u] != '/')
    pos = bh_append_str(out, cap, pos, "/");
  (void)bh_append_str(out, cap, pos, file);
}

static int bh_read_file(const char *path, char *buf, size_t cap,
                        size_t *out_len) {
  int fd;
  size_t total = 0u;
  *out_len = 0u;
  fd = capy_open(path, CAPY_O_RDONLY);
  if (fd < 0) return -1;
  while (total + 1u < cap) {
    long n = capy_read(fd, buf + total, cap - 1u - total);
    if (n <= 0) break;
    total += (size_t)n;
  }
  (void)capy_close(fd);
  buf[total] = '\0';
  *out_len = total;
  return 0;
}

static int bh_write_file(const char *path, const char *buf, size_t len) {
  int fd = capy_open(path, CAPY_O_WRONLY | CAPY_O_CREAT | CAPY_O_TRUNC);
  size_t off = 0u;
  if (fd < 0) return -1;
  while (off < len) {
    long n = capy_write(fd, buf + off, len - off);
    if (n <= 0) {
      (void)capy_close(fd);
      return -1;
    }
    off += (size_t)n;
  }
  (void)capy_close(fd);
  return 0;
}

int browser_history_load_disk(struct browser_history_store *store) {
  char path[192];
  size_t len = 0u;
  if (!store) return -1;
  bh_join_path(path, sizeof(path), store->storage_dir, "history.tsv");
  if (bh_read_file(path, g_hist_io_buf, sizeof(g_hist_io_buf), &len) == 0)
    (void)browser_history_deserialize(store, g_hist_io_buf, len);
  bh_join_path(path, sizeof(path), store->storage_dir, "bookmarks.tsv");
  if (bh_read_file(path, g_hist_io_buf, sizeof(g_hist_io_buf), &len) == 0)
    (void)browser_bookmarks_deserialize(store, g_hist_io_buf, len);
  return 0;
}

int browser_history_save_disk(const struct browser_history_store *store) {
  char path[192];
  size_t len;
  if (!store) return -1;
  bh_ensure_dirs(store->storage_dir);
  if (!store->private_mode) {
    bh_join_path(path, sizeof(path), store->storage_dir, "history.tsv");
    len = browser_history_serialize(store, g_hist_io_buf, sizeof(g_hist_io_buf));
    (void)bh_write_file(path, g_hist_io_buf, len);
  }
  bh_join_path(path, sizeof(path), store->storage_dir, "bookmarks.tsv");
  len = browser_bookmarks_serialize(store, g_hist_io_buf, sizeof(g_hist_io_buf));
  (void)bh_write_file(path, g_hist_io_buf, len);
  return 0;
}
#else
int browser_history_load_disk(struct browser_history_store *store) {
  (void)store;
  return 0;
}
int browser_history_save_disk(const struct browser_history_store *store) {
  (void)store;
  return 0;
}
#endif

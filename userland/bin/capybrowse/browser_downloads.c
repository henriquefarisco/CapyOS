/*
 * userland/bin/capybrowse/browser_downloads.c — Safe streaming download
 * manager for CapyBrowser on CAPYFS. Pure freestanding C (no libc).
 */
#include "browser_downloads.h"

#include "net/http_privacy.h"

#ifndef UNIT_TEST
#include <capylibc/capylibc.h>
#include <capylibc-net/capy_net.h>
#endif

static char bd_lower(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static size_t bd_len(const char *s) {
  size_t n = 0u;
  if (!s) return 0u;
  while (s[n]) n++;
  return n;
}

static int bd_prefix_ci(const char *s, const char *pfx) {
  size_t i = 0u;
  if (!s || !pfx) return 0;
  while (pfx[i]) {
    if (!s[i] || bd_lower(s[i]) != bd_lower(pfx[i])) return 0;
    i++;
  }
  return 1;
}

static int bd_contains_ci(const char *hay, const char *needle) {
  size_t hlen = bd_len(hay);
  size_t nlen = bd_len(needle);
  size_t i, j;
  if (nlen == 0u || nlen > hlen) return 0;
  for (i = 0u; i + nlen <= hlen; ++i) {
    int ok = 1;
    for (j = 0u; j < nlen; ++j) {
      if (bd_lower(hay[i + j]) != bd_lower(needle[j])) {
        ok = 0;
        break;
      }
    }
    if (ok) return 1;
  }
  return 0;
}

static void bd_copy(char *dst, size_t cap, const char *src) {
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

void browser_downloads_init(struct browser_download_manager *mgr,
                            const char *download_dir) {
  if (!mgr) return;
  mgr->count = 0u;
  bd_copy(mgr->download_dir, sizeof(mgr->download_dir),
          (download_dir && download_dir[0]) ? download_dir
                                            : "/home/admin/Downloads");
}

int browser_downloads_should_download(const char *content_type,
                                      const char *content_disposition) {
  if (content_disposition && bd_contains_ci(content_disposition, "attachment"))
    return 1;
  if (!content_type || content_type[0] == '\0') return 0;
  if (bd_prefix_ci(content_type, "text/html") ||
      bd_prefix_ci(content_type, "application/xhtml+xml") ||
      bd_prefix_ci(content_type, "text/plain") ||
      bd_prefix_ci(content_type, "application/json") ||
      bd_prefix_ci(content_type, "text/css"))
    return 0;
  if (bd_prefix_ci(content_type, "application/octet-stream") ||
      bd_prefix_ci(content_type, "application/pdf") ||
      bd_prefix_ci(content_type, "application/zip") ||
      bd_prefix_ci(content_type, "application/gzip") ||
      bd_prefix_ci(content_type, "application/x-tar") ||
      bd_prefix_ci(content_type, "application/x-gzip") ||
      bd_prefix_ci(content_type, "application/x-7z-compressed") ||
      bd_prefix_ci(content_type, "video/") ||
      bd_prefix_ci(content_type, "audio/") ||
      bd_prefix_ci(content_type, "image/"))
    return 1;
  return 0;
}

static int bd_is_safe_name_char(unsigned char c) {
  if (c < 0x20u || c >= 0x7fu) return 0;
  if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' ||
      c == '"' || c == '<' || c == '>' || c == '|')
    return 0;
  return 1;
}

static int bd_clean_basename(const char *raw, size_t raw_len, char *out,
                             size_t out_cap) {
  size_t last_sep = 0u;
  int found_sep = 0;
  size_t i, o = 0u;
  if (!raw || raw_len == 0u || !out || out_cap < 4u) return 0;
  for (i = 0u; i < raw_len; ++i) {
    if (raw[i] == '/' || raw[i] == '\\') {
      last_sep = i + 1u;
      found_sep = 1;
    }
  }
  if (found_sep) {
    raw += last_sep;
    raw_len -= last_sep;
  }
  while (raw_len > 0u && (raw[0] == ' ' || raw[0] == '\t' || raw[0] == '.')) {
    raw++;
    raw_len--;
  }
  while (raw_len > 0u &&
         (raw[raw_len - 1u] == ' ' || raw[raw_len - 1u] == '\t'))
    raw_len--;
  for (i = 0u; i < raw_len && o + 1u < out_cap; ++i) {
    unsigned char c = (unsigned char)raw[i];
    if (bd_is_safe_name_char(c)) out[o++] = (char)c;
    else if (c >= 0x20u) out[o++] = '_';
  }
  out[o] = '\0';
  if (o == 0u || (o == 1u && out[0] == '.') ||
      (o == 2u && out[0] == '.' && out[1] == '.'))
    return 0;
  return 1;
}

static int bd_extract_cd_filename(const char *cd, char *out, size_t out_cap) {
  size_t i = 0u;
  if (!cd) return 0;
  while (cd[i]) {
    if (bd_prefix_ci(cd + i, "filename=")) {
      const char *p = cd + i + 9u;
      size_t len = 0u;
      while (*p == ' ' || *p == '\t') p++;
      if (*p == '"') {
        p++;
        while (p[len] && p[len] != '"') len++;
      } else {
        while (p[len] && p[len] != ';' && p[len] != '\r' && p[len] != '\n')
          len++;
      }
      return bd_clean_basename(p, len, out, out_cap);
    }
    i++;
  }
  return 0;
}

int browser_downloads_sanitize_filename(const char *url,
                                        const char *content_disposition,
                                        char *out_name, size_t out_cap) {
  if (!out_name || out_cap < 16u) return -1;
  out_name[0] = '\0';
  if (content_disposition &&
      bd_extract_cd_filename(content_disposition, out_name, out_cap))
    return 0;
  if (url && url[0]) {
    size_t start = 0u, end = 0u;
    if (bd_prefix_ci(url, "https://")) start = 8u;
    else if (bd_prefix_ci(url, "http://")) start = 7u;
    while (url[start] && url[start] != '/' && url[start] != '?') start++;
    end = start;
    while (url[end] && url[end] != '?' && url[end] != '#') end++;
    if (end > start &&
        bd_clean_basename(url + start, end - start, out_name, out_cap))
      return 0;
  }
  bd_copy(out_name, out_cap, "download.bin");
  return 0;
}

int browser_downloads_build_path(const struct browser_download_manager *mgr,
                                 const char *safe_name, char *out_path,
                                 size_t out_cap) {
  size_t dlen, nlen, i, pos = 0u;
  if (!mgr || !safe_name || !safe_name[0] || !out_path || out_cap < 8u)
    return -1;
  /* Defense in depth: reject any separator or traversal token. */
  for (i = 0u; safe_name[i]; ++i) {
    if (safe_name[i] == '/' || safe_name[i] == '\\') return -1;
    if (safe_name[i] == '.' && safe_name[i + 1u] == '.') return -1;
  }
  dlen = bd_len(mgr->download_dir);
  nlen = bd_len(safe_name);
  if (dlen == 0u || dlen + 1u + nlen + 1u > out_cap) return -1;
  for (i = 0u; i < dlen; ++i) out_path[pos++] = mgr->download_dir[i];
  if (out_path[pos - 1u] != '/') out_path[pos++] = '/';
  for (i = 0u; i < nlen; ++i) out_path[pos++] = safe_name[i];
  out_path[pos] = '\0';
  return 0;
}

#ifndef UNIT_TEST
static struct browser_download_item *bd_alloc_slot(
    struct browser_download_manager *mgr, size_t *out_idx) {
  size_t i;
  if (mgr->count >= BROWSER_DOWNLOAD_MAX_ITEMS) {
    for (i = 1u; i < mgr->count; ++i) mgr->items[i - 1u] = mgr->items[i];
    mgr->count--;
  }
  if (out_idx) *out_idx = mgr->count;
  return &mgr->items[mgr->count++];
}

static void bd_ensure_dir(const char *dir) {
  char p[160];
  size_t i = 0u;
  if (!dir || dir[0] != '/') return;
  while (dir[i] && i + 1u < sizeof(p)) {
    p[i] = dir[i];
    if (i > 0u && dir[i] == '/') {
      p[i] = '\0';
      (void)capy_mkdir(p);
      p[i] = '/';
    }
    i++;
  }
  p[i] = '\0';
  (void)capy_mkdir(p);
}

struct bd_stream_ctx {
  int fd;
  struct browser_download_item *item;
  browser_download_progress_fn on_progress;
  void *progress_ctx;
  size_t last_reported;
  int io_error;
};

static int bd_on_chunk(const uint8_t *chunk, size_t len, size_t total_received,
                       size_t content_length, void *vctx) {
  struct bd_stream_ctx *s = (struct bd_stream_ctx *)vctx;
  size_t off = 0u;
  if (!s || s->fd < 0) return -1;
  if (total_received > BROWSER_DOWNLOAD_MAX_BYTES) {
    s->io_error = 1;
    return -1;
  }
  while (off < len) {
    long w = capy_write(s->fd, chunk + off, len - off);
    if (w <= 0) {
      s->io_error = 1;
      return -1;
    }
    off += (size_t)w;
  }
  s->item->bytes_received = total_received;
  if (content_length > 0u) s->item->total_bytes = content_length;
  if (s->on_progress &&
      (total_received - s->last_reported >= 16384u ||
       (content_length > 0u && total_received >= content_length))) {
    s->last_reported = total_received;
    s->on_progress(s->item, s->progress_ctx);
  }
  return 0;
}

int browser_downloads_start(struct browser_download_manager *mgr,
                            const char *url, const char *origin_host,
                            browser_download_progress_fn on_progress,
                            void *progress_ctx, size_t *out_item_index) {
  char cur_url[BROWSER_NAVIGATION_URL_MAX];
  struct browser_download_item *item;
  struct capy_http_request_opts opts;
  struct capy_http_response resp;
  struct capy_url_parts parts;
  unsigned int hop;

  if (!mgr || !url || !url[0]) return -1;
  bd_copy(cur_url, sizeof(cur_url), url);
  item = bd_alloc_slot(mgr, out_item_index);
  item->status = BROWSER_DL_IN_PROGRESS;
  bd_copy(item->url, sizeof(item->url), url);
  item->filename[0] = '\0';
  item->save_path[0] = '\0';
  item->bytes_received = 0u;
  item->total_bytes = 0u;
  item->http_status = 0;

  opts.method = "GET";
  opts.headers = NULL;
  opts.header_count = 0;
  opts.body = NULL;
  opts.body_len = 0u;
  opts.content_type = NULL;
  opts.user_agent = "Mozilla/5.0 (X11; CapyOS) CapyBrowser/1.0";
  opts.accept_gzip = 0;
  opts.privacy_headers = 1;
  opts.cookie_header = NULL;

  for (hop = 0u; hop < 6u; ++hop) {
    struct bd_stream_ctx sctx;
    int rc;
    if (capy_url_parse(cur_url, &parts) != 0) {
      item->status = BROWSER_DL_BLOCKED;
      return -1;
    }
    if (!http_privacy_ssrf_allowed(origin_host, parts.host)) {
      item->status = BROWSER_DL_BLOCKED;
      return -1;
    }
    /* Probe/prepare filename from URL first; open destination file. */
    (void)browser_downloads_sanitize_filename(cur_url, NULL, item->filename,
                                              sizeof(item->filename));
    if (browser_downloads_build_path(mgr, item->filename, item->save_path,
                                     sizeof(item->save_path)) != 0) {
      item->status = BROWSER_DL_BLOCKED;
      return -1;
    }
    bd_ensure_dir(mgr->download_dir);
    sctx.fd = capy_open(item->save_path,
                        CAPY_O_WRONLY | CAPY_O_CREAT | CAPY_O_TRUNC);
    if (sctx.fd < 0) {
      item->status = BROWSER_DL_FAILED;
      return -1;
    }
    sctx.item = item;
    sctx.on_progress = on_progress;
    sctx.progress_ctx = progress_ctx;
    sctx.last_reported = 0u;
    sctx.io_error = 0;

    rc = capy_http_download_stream(cur_url, &opts, bd_on_chunk, &sctx, &resp);
    (void)capy_close(sctx.fd);
    item->http_status = resp.status_code;

    if (rc == 0 && (resp.status_code == 301 || resp.status_code == 302 ||
                    resp.status_code == 303 || resp.status_code == 307 ||
                    resp.status_code == 308)) {
      char resolved[BROWSER_NAVIGATION_URL_MAX];
      (void)capy_unlink(item->save_path);
      if (!resp.location[0] ||
          browser_navigation_resolve_redirect(cur_url, resp.location, resolved,
                                              sizeof(resolved)) < 0) {
        item->status = BROWSER_DL_FAILED;
        return -1;
      }
      if (bd_prefix_ci(cur_url, "https://") &&
          !bd_prefix_ci(resolved, "https://")) {
        item->status = BROWSER_DL_BLOCKED;
        return -1;
      }
      bd_copy(cur_url, sizeof(cur_url), resolved);
      continue;
    }
    if (rc != 0 || resp.status_code < 200 || resp.status_code >= 300 ||
        sctx.io_error) {
      (void)capy_unlink(item->save_path);
      item->status = BROWSER_DL_FAILED;
      return -1;
    }
    item->bytes_received = resp.body_len;
    if (resp.content_length > 0u) item->total_bytes = resp.content_length;
    else item->total_bytes = resp.body_len;
    item->status = BROWSER_DL_COMPLETED;
    if (on_progress) on_progress(item, progress_ctx);
    return 0;
  }
  item->status = BROWSER_DL_FAILED;
  return -1;
}

int browser_downloads_save_buffer(struct browser_download_manager *mgr,
                                  const char *url,
                                  const char *content_disposition,
                                  const uint8_t *data, size_t len,
                                  size_t *out_item_index) {
  struct browser_download_item *item;
  int fd;
  size_t off = 0u;
  if (!mgr || !url || (!data && len > 0u) || len > BROWSER_DOWNLOAD_MAX_BYTES)
    return -1;
  item = bd_alloc_slot(mgr, out_item_index);
  item->status = BROWSER_DL_IN_PROGRESS;
  bd_copy(item->url, sizeof(item->url), url);
  item->http_status = 200;
  item->bytes_received = 0u;
  item->total_bytes = len;
  (void)browser_downloads_sanitize_filename(url, content_disposition,
                                            item->filename,
                                            sizeof(item->filename));
  if (browser_downloads_build_path(mgr, item->filename, item->save_path,
                                   sizeof(item->save_path)) != 0) {
    item->status = BROWSER_DL_BLOCKED;
    return -1;
  }
  bd_ensure_dir(mgr->download_dir);
  fd = capy_open(item->save_path, CAPY_O_WRONLY | CAPY_O_CREAT | CAPY_O_TRUNC);
  if (fd < 0) {
    item->status = BROWSER_DL_FAILED;
    return -1;
  }
  while (off < len) {
    long w = capy_write(fd, data + off, len - off);
    if (w <= 0) {
      (void)capy_close(fd);
      (void)capy_unlink(item->save_path);
      item->status = BROWSER_DL_FAILED;
      return -1;
    }
    off += (size_t)w;
  }
  (void)capy_close(fd);
  item->bytes_received = len;
  item->status = BROWSER_DL_COMPLETED;
  return 0;
}
#else
int browser_downloads_start(struct browser_download_manager *mgr,
                            const char *url, const char *origin_host,
                            browser_download_progress_fn on_progress,
                            void *progress_ctx, size_t *out_item_index) {
  (void)mgr; (void)url; (void)origin_host;
  (void)on_progress; (void)progress_ctx; (void)out_item_index;
  return -1;
}
int browser_downloads_save_buffer(struct browser_download_manager *mgr,
                                  const char *url,
                                  const char *content_disposition,
                                  const uint8_t *data, size_t len,
                                  size_t *out_item_index) {
  (void)mgr; (void)url; (void)content_disposition;
  (void)data; (void)len; (void)out_item_index;
  return -1;
}
#endif

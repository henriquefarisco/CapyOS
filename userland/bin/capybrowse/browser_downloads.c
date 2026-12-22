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

static int bd_eq(const char *a, const char *b) {
  size_t i = 0u;
  if (!a || !b) return 0;
  while (a[i] && b[i]) {
    if (a[i] != b[i]) return 0;
    i++;
  }
  return a[i] == b[i];
}

static int bd_etag_is_strong(const char *etag) {
  if (!etag || !etag[0]) return 0;
  if (etag[0] == 'W' && etag[1] == '/') return 0;
  return 1;
}

int browser_downloads_build_part_path(const char *save_path,
                                      char *out_part_path, size_t out_cap) {
  size_t len;
  static const char suffix[] = ".part";
  if (!save_path || !save_path[0] || !out_part_path) return -1;
  len = bd_len(save_path);
  if (len + sizeof(suffix) > out_cap) return -1;
  for (size_t i = 0u; i < len; ++i) out_part_path[i] = save_path[i];
  for (size_t i = 0u; i < sizeof(suffix); ++i) out_part_path[len + i] = suffix[i];
  return 0;
}

static int bd_parse_range_start(const char *cr, size_t *out_start) {
  size_t i = 6u;
  size_t val = 0u;
  int digits = 0;
  if (!cr || !out_start || !bd_prefix_ci(cr, "bytes ")) return -1;
  while (cr[i] == ' ' || cr[i] == '\t') i++;
  if (cr[i] < '0' || cr[i] > '9') return -1;
  while (cr[i] >= '0' && cr[i] <= '9') {
    size_t d = (size_t)(cr[i] - '0');
    if (val > ((size_t)-1 - d) / 10u) return -1;
    val = val * 10u + d;
    digits++;
    i++;
  }
  if (digits == 0 || cr[i] != '-') return -1;
  *out_start = val;
  return 0;
}

enum browser_dl_resume_action browser_downloads_plan_resume(
    size_t existing_bytes, const char *saved_etag,
    int resp_status, const char *resp_etag, const char *content_range) {
  if (resp_status == 416) return BROWSER_DL_RESUME_DISCARD_RETRY;
  if (resp_status == 200) return BROWSER_DL_RESUME_RESTART;
  if (resp_status == 206) {
    size_t range_start = 0u;
    if (existing_bytes == 0u) return BROWSER_DL_RESUME_RESTART;
    if (!bd_etag_is_strong(saved_etag) || !bd_etag_is_strong(resp_etag) ||
        !bd_eq(saved_etag, resp_etag)) {
      return BROWSER_DL_RESUME_RESTART;
    }
    if (bd_parse_range_start(content_range, &range_start) != 0 ||
        range_start != existing_bytes) {
      return BROWSER_DL_RESUME_RESTART;
    }
    return BROWSER_DL_RESUME_APPEND;
  }
  return BROWSER_DL_RESUME_FAIL;
}

int browser_downloads_redirect_policy(int status, const char *orig_method,
                                      int same_origin, int allow_cross_origin_replay,
                                      const char **out_method, int *out_drop_body) {
  const char *m = (orig_method && orig_method[0]) ? orig_method : "GET";
  int is_post = (bd_prefix_ci(m, "POST") && m[4] == '\0');
  if (!out_method || !out_drop_body) return -1;
  *out_drop_body = 0;
  if (status == 303 || ((status == 301 || status == 302) && is_post)) {
    *out_method = "GET";
    *out_drop_body = 1;
    return 0;
  }
  if (status == 307 || status == 308) {
    if (!same_origin && !allow_cross_origin_replay &&
        !(bd_prefix_ci(m, "GET") && m[3] == '\0') &&
        !(bd_prefix_ci(m, "HEAD") && m[4] == '\0')) {
      return -1;
    }
    *out_method = m;
    return 0;
  }
  *out_method = m;
  return 0;
}

int browser_downloads_format_range(size_t offset, char *out_range,
                                   size_t out_cap) {
  char tmp[24];
  size_t n = 0u, pos = 0u, i;
  static const char pfx[] = "bytes=";
  if (!out_range || out_cap < 9u) return -1;
  for (i = 0u; pfx[i]; ++i) out_range[pos++] = pfx[i];
  if (offset == 0u) {
    tmp[n++] = '0';
  } else {
    while (offset > 0u && n < sizeof(tmp)) {
      tmp[n++] = (char)('0' + (offset % 10u));
      offset /= 10u;
    }
  }
  if (pos + n + 2u > out_cap) return -1;
  while (n > 0u) out_range[pos++] = tmp[--n];
  out_range[pos++] = '-';
  out_range[pos] = '\0';
  return 0;
}

struct bd_resume_state {
  struct browser_download_item *item;
  const char *part_path;
  size_t existing_bytes;
  const char *saved_etag;
  const struct browser_dl_resume_io *io;
  void *io_ctx;
  browser_dl_cancel_cb should_cancel;
  void *cancel_ctx;
  int fd;
  int decided;
  int discard_retry;
  int cancelled;
  int io_error;
  size_t written_total;
};

static int bd_resume_decide(int status, const char *etag, const char *crange,
                            size_t clen, void *dctx) {
  struct bd_resume_state *st = (struct bd_resume_state *)dctx;
  enum browser_dl_resume_action act;
  int append = 0;
  st->item->http_status = status;
  if (st->existing_bytes > 0u) {
    act = browser_downloads_plan_resume(st->existing_bytes, st->saved_etag,
                                        status, etag, crange);
  } else {
    act = (status >= 200 && status < 300) ? BROWSER_DL_RESUME_RESTART
                                          : BROWSER_DL_RESUME_FAIL;
  }
  if (act == BROWSER_DL_RESUME_DISCARD_RETRY) {
    (void)st->io->unlink_file(st->io_ctx, st->part_path);
    st->discard_retry = 1;
    return -1;
  }
  if (act == BROWSER_DL_RESUME_FAIL) {
    st->io_error = 1;
    return -1;
  }
  append = (act == BROWSER_DL_RESUME_APPEND) ? 1 : 0;
  st->fd = st->io->open_part(st->io_ctx, st->part_path, append);
  if (st->fd < 0) {
    st->io_error = 1;
    return -1;
  }
  st->written_total = append ? st->existing_bytes : 0u;
  st->item->bytes_received = st->written_total;
  if (clen > 0u) st->item->total_bytes = append ? (st->existing_bytes + clen) : clen;
  if (etag && etag[0]) bd_copy(st->item->etag, sizeof(st->item->etag), etag);
  else st->item->etag[0] = '\0';
  st->decided = 1;
  return 0;
}

static int bd_resume_on_data(const uint8_t *chunk, size_t len, void *sctx) {
  struct bd_resume_state *st = (struct bd_resume_state *)sctx;
  size_t off = 0u;
  if (!st->decided || st->fd < 0) return -1;
  if (st->written_total + len > BROWSER_DOWNLOAD_MAX_BYTES) {
    st->io_error = 1;
    return -1;
  }
  while (off < len) {
    long w = st->io->write_part(st->io_ctx, st->fd, chunk + off, len - off);
    if (w <= 0) {
      st->io_error = 1;
      return -1;
    }
    off += (size_t)w;
    st->written_total += (size_t)w;
    st->item->bytes_received = st->written_total;
    if (st->should_cancel &&
        st->should_cancel(st->written_total, st->cancel_ctx)) {
      st->cancelled = 1;
      return -1;
    }
  }
  return 0;
}

int browser_downloads_resume_exec(struct browser_download_item *item,
                                  const char *part_path,
                                  size_t existing_bytes,
                                  const char *saved_etag,
                                  const struct browser_dl_resume_io *io,
                                  void *io_ctx,
                                  browser_dl_cancel_cb should_cancel,
                                  void *cancel_ctx) {
  struct bd_resume_state st;
  char range_hdr[40];
  const char *rptr = NULL;
  const char *ifr = NULL;
  int rc;
  if (!item || !part_path || !io || !io->open_part || !io->write_part ||
      !io->close_part || !io->rename_file || !io->unlink_file ||
      !io->fetch_stream)
    return -1;
  if (existing_bytes > 0u) {
    if (browser_downloads_format_range(existing_bytes, range_hdr,
                                       sizeof(range_hdr)) != 0)
      return -1;
    rptr = range_hdr;
    if (saved_etag && saved_etag[0] &&
        !(saved_etag[0] == 'W' && saved_etag[1] == '/')) {
      ifr = saved_etag;
    }
  }
  st.item = item;
  st.part_path = part_path;
  st.existing_bytes = existing_bytes;
  st.saved_etag = saved_etag;
  st.io = io;
  st.io_ctx = io_ctx;
  st.should_cancel = should_cancel;
  st.cancel_ctx = cancel_ctx;
  st.fd = -1;
  st.decided = 0;
  st.discard_retry = 0;
  st.cancelled = 0;
  st.io_error = 0;
  st.written_total = 0u;
  item->cancelled = 0;
  item->status = BROWSER_DL_IN_PROGRESS;

  rc = io->fetch_stream(io_ctx, item->url, rptr, ifr, bd_resume_decide, &st,
                        bd_resume_on_data, &st);
  if (st.fd >= 0) io->close_part(io_ctx, st.fd);
  if (st.discard_retry) {
    item->bytes_received = 0u;
    item->status = BROWSER_DL_FAILED;
    return -2;
  }
  if (st.cancelled) {
    /* Retain .part and ETag so the next resume continues cleanly. */
    item->cancelled = 1;
    item->status = BROWSER_DL_FAILED;
    return -1;
  }
  if (rc != 0 || !st.decided || st.io_error) {
    (void)io->unlink_file(io_ctx, part_path);
    item->status = BROWSER_DL_FAILED;
    return -1;
  }
  if (io->rename_file(io_ctx, part_path, item->save_path) != 0) {
    (void)io->unlink_file(io_ctx, part_path);
    item->status = BROWSER_DL_FAILED;
    return -1;
  }
  item->status = BROWSER_DL_COMPLETED;
  return 0;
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

static struct capy_http_response g_bd_resp;

int browser_downloads_start(struct browser_download_manager *mgr,
                            const char *url, const char *origin_host,
                            browser_download_progress_fn on_progress,
                            void *progress_ctx, size_t *out_item_index) {
  char cur_url[BROWSER_NAVIGATION_URL_MAX];
  char part_path[BROWSER_DOWNLOAD_PATH_MAX + 8u];
  struct browser_download_item *item;
  struct capy_http_request_opts opts;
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
                                     sizeof(item->save_path)) != 0 ||
        browser_downloads_build_part_path(item->save_path, part_path,
                                          sizeof(part_path)) != 0) {
      item->status = BROWSER_DL_BLOCKED;
      return -1;
    }
    bd_ensure_dir(mgr->download_dir);
    sctx.fd = capy_open(part_path,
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

    rc = capy_http_download_stream(cur_url, &opts, bd_on_chunk, &sctx,
                                   &g_bd_resp);
    (void)capy_close(sctx.fd);
    item->http_status = g_bd_resp.status_code;

    if (rc == 0 && (g_bd_resp.status_code == 301 || g_bd_resp.status_code == 302 ||
                    g_bd_resp.status_code == 303 || g_bd_resp.status_code == 307 ||
                    g_bd_resp.status_code == 308)) {
      char resolved[BROWSER_NAVIGATION_URL_MAX];
      (void)capy_unlink(part_path);
      if (!g_bd_resp.location[0] ||
          browser_navigation_resolve_redirect(cur_url, g_bd_resp.location,
                                              resolved, sizeof(resolved)) < 0) {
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
    if (rc != 0 || g_bd_resp.status_code < 200 || g_bd_resp.status_code >= 300 ||
        sctx.io_error) {
      (void)capy_unlink(part_path);
      item->status = BROWSER_DL_FAILED;
      return -1;
    }
    if (capy_rename(part_path, item->save_path) != 0) {
      (void)capy_unlink(part_path);
      item->status = BROWSER_DL_FAILED;
      return -1;
    }
    item->bytes_received = g_bd_resp.body_len;
    if (g_bd_resp.content_length > 0u) item->total_bytes = g_bd_resp.content_length;
    else item->total_bytes = g_bd_resp.body_len;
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
  char part_path[BROWSER_DOWNLOAD_PATH_MAX + 8u];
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
                                   sizeof(item->save_path)) != 0 ||
      browser_downloads_build_part_path(item->save_path, part_path,
                                        sizeof(part_path)) != 0) {
    item->status = BROWSER_DL_BLOCKED;
    return -1;
  }
  bd_ensure_dir(mgr->download_dir);
  fd = capy_open(part_path, CAPY_O_WRONLY | CAPY_O_CREAT | CAPY_O_TRUNC);
  if (fd < 0) {
    item->status = BROWSER_DL_FAILED;
    return -1;
  }
  while (off < len) {
    long w = capy_write(fd, data + off, len - off);
    if (w <= 0) {
      (void)capy_close(fd);
      (void)capy_unlink(part_path);
      item->status = BROWSER_DL_FAILED;
      return -1;
    }
    off += (size_t)w;
  }
  (void)capy_close(fd);
  if (capy_rename(part_path, item->save_path) != 0) {
    (void)capy_unlink(part_path);
    item->status = BROWSER_DL_FAILED;
    return -1;
  }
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

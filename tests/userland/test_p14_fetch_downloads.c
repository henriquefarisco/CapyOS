/* T14 (P14, Etapa 16B) — Atomic .part download path, Range resume/206/416/200
 * validator policy, and RFC 9110 301/302/303/307/308 redirect semantics
 * (incl. blocking unauthorized cross-origin POST replay). */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "browser_downloads.h"

/* In-memory fake filesystem + Range HTTP server for cancel-at-50% & resume. */
struct mock_dl {
  uint8_t part[2048];
  size_t part_len;
  int part_exists;
  uint8_t final_buf[2048];
  size_t final_len;
  int final_exists;
  const uint8_t *srv_data;
  size_t srv_len;
  const char *srv_etag;
  int force_416;
  char last_range[64];
  char last_if_range[128];
  int unlink_calls;
  int rename_calls;
};

static int m_open(void *vctx, const char *path, int append) {
  struct mock_dl *m = (struct mock_dl *)vctx;
  (void)path;
  m->part_exists = 1;
  if (!append) m->part_len = 0u;
  return 3;
}
static long m_write(void *vctx, int fd, const uint8_t *d, size_t len) {
  struct mock_dl *m = (struct mock_dl *)vctx;
  (void)fd;
  if (m->part_len + len > sizeof(m->part)) return -1;
  memcpy(m->part + m->part_len, d, len);
  m->part_len += len;
  return (long)len;
}
static void m_close(void *vctx, int fd) { (void)vctx; (void)fd; }
static int m_rename(void *vctx, const char *from, const char *to) {
  struct mock_dl *m = (struct mock_dl *)vctx;
  (void)from; (void)to;
  if (!m->part_exists) return -1;
  memcpy(m->final_buf, m->part, m->part_len);
  m->final_len = m->part_len;
  m->final_exists = 1;
  m->part_exists = 0;
  m->rename_calls++;
  return 0;
}
static int m_unlink(void *vctx, const char *path) {
  struct mock_dl *m = (struct mock_dl *)vctx;
  (void)path;
  m->part_exists = 0;
  m->part_len = 0u;
  m->unlink_calls++;
  return 0;
}
static int m_fetch(void *vctx, const char *url, const char *range_hdr,
                   const char *if_range_hdr,
                   int (*decide)(int, const char *, const char *, size_t, void *),
                   void *dctx, browser_dl_data_cb on_data, void *sctx) {
  struct mock_dl *m = (struct mock_dl *)vctx;
  size_t start = 0u;
  int status = 200;
  char crange[96] = "";
  (void)url;
  m->last_range[0] = '\0';
  m->last_if_range[0] = '\0';
  if (range_hdr) {
    strncpy(m->last_range, range_hdr, sizeof(m->last_range) - 1u);
    m->last_range[sizeof(m->last_range) - 1u] = '\0';
  }
  if (if_range_hdr) {
    strncpy(m->last_if_range, if_range_hdr, sizeof(m->last_if_range) - 1u);
    m->last_if_range[sizeof(m->last_if_range) - 1u] = '\0';
  }
  if (m->force_416) {
    (void)decide(416, m->srv_etag, "bytes */1024", 0u, dctx);
    return -1;
  }
  if (range_hdr && if_range_hdr && strcmp(if_range_hdr, m->srv_etag) == 0 &&
      strncmp(range_hdr, "bytes=", 6u) == 0) {
    start = 512u;
    status = 206;
    snprintf(crange, sizeof(crange), "bytes %zu-%zu/%zu", start,
             m->srv_len - 1u, m->srv_len);
  }
  if (decide(status, m->srv_etag, crange, m->srv_len - start, dctx) != 0)
    return -1;
  for (size_t off = start; off < m->srv_len; off += 128u) {
    size_t step = (m->srv_len - off < 128u) ? (m->srv_len - off) : 128u;
    if (on_data(m->srv_data + off, step, sctx) != 0) return -1;
  }
  return 0;
}
static int cancel_at_512(size_t bytes_so_far, void *ctx) {
  (void)ctx;
  return bytes_so_far >= 512u;
}

int main(void) {
  int f = 0;
  char part[BROWSER_DOWNLOAD_PATH_MAX + 8u];
  const char *method = NULL;
  int drop_body = 0;

  /* 1. Same-volume .part staging path & bounds check. */
  if (browser_downloads_build_part_path("/home/admin/Downloads/app.tar", part,
                                        sizeof(part)) != 0 ||
      strcmp(part, "/home/admin/Downloads/app.tar.part") != 0) f++;
  if (browser_downloads_build_part_path("/home/admin/Downloads/app.tar", part,
                                        16u) == 0) f++;

  /* 2. Range resume decisions (RFC 9110). */
  if (browser_downloads_plan_resume(512u, "\"v1\"", 206, "\"v1\"",
                                    "bytes 512-1023/1024") != BROWSER_DL_RESUME_APPEND) f++;
  /* Weak ETag must NOT be used for byte-range append. */
  if (browser_downloads_plan_resume(512u, "W/\"v1\"", 206, "W/\"v1\"",
                                    "bytes 512-1023/1024") != BROWSER_DL_RESUME_RESTART) f++;
  /* Changed strong ETag discards partial and restarts. */
  if (browser_downloads_plan_resume(512u, "\"v1\"", 206, "\"v2\"",
                                    "bytes 512-1023/1024") != BROWSER_DL_RESUME_RESTART) f++;
  /* Mismatched Content-Range start restarts. */
  if (browser_downloads_plan_resume(512u, "\"v1\"", 206, "\"v1\"",
                                    "bytes 256-1023/1024") != BROWSER_DL_RESUME_RESTART) f++;
  /* Server ignoring Range with 200 OK restarts cleanly. */
  if (browser_downloads_plan_resume(512u, "\"v1\"", 200, "\"v1\"", NULL) !=
      BROWSER_DL_RESUME_RESTART) f++;
  /* 416 Range Not Satisfiable discards stale partial. */
  if (browser_downloads_plan_resume(512u, "\"v1\"", 416, "\"v1\"",
                                    "bytes */1024") != BROWSER_DL_RESUME_DISCARD_RETRY) f++;
  /* 500 error fails without publishing. */
  if (browser_downloads_plan_resume(512u, "\"v1\"", 500, NULL, NULL) !=
      BROWSER_DL_RESUME_FAIL) f++;

  /* 3. Redirect method/body semantics (301/302/303 vs 307/308). */
  if (browser_downloads_redirect_policy(302, "POST", 1, 0, &method, &drop_body) != 0 ||
      strcmp(method, "GET") != 0 || drop_body != 1) f++;
  if (browser_downloads_redirect_policy(303, "POST", 0, 0, &method, &drop_body) != 0 ||
      strcmp(method, "GET") != 0 || drop_body != 1) f++;
  if (browser_downloads_redirect_policy(307, "POST", 1, 0, &method, &drop_body) != 0 ||
      strcmp(method, "POST") != 0 || drop_body != 0) f++;
  if (browser_downloads_redirect_policy(308, "POST", 1, 0, &method, &drop_body) != 0 ||
      strcmp(method, "POST") != 0 || drop_body != 0) f++;
  /* Cross-origin 307/308 POST without explicit authorization MUST fail closed. */
  if (browser_downloads_redirect_policy(307, "POST", 0, 0, &method, &drop_body) == 0) f++;
  if (browser_downloads_redirect_policy(308, "POST", 0, 0, &method, &drop_body) == 0) f++;
  if (browser_downloads_redirect_policy(307, "POST", 0, 1, &method, &drop_body) != 0) f++;

  /* 4. P14b-2: live cancel at 50% (512/1024) + Range/ETag resume + ETag change + 416. */
  {
    static const struct browser_dl_resume_io k_io = {
        m_open, m_write, m_close, m_rename, m_unlink, m_fetch
    };
    uint8_t v1[1024], v2[1024];
    struct mock_dl m;
    struct browser_download_item item;
    for (size_t i = 0u; i < sizeof(v1); ++i) {
      v1[i] = (uint8_t)((i * 3u + 11u) & 0xFFu);
      v2[i] = (uint8_t)((i * 5u + 97u) & 0xFFu);
    }
    memset(&m, 0, sizeof(m));
    memset(&item, 0, sizeof(item));
    m.srv_data = v1; m.srv_len = sizeof(v1); m.srv_etag = "\"v1\"";
    strcpy(item.url, "https://dl.test/pkg.bin");
    strcpy(item.save_path, "/home/admin/Downloads/pkg.bin");

    /* Cancel at 50%: .part preserved at 512 B, final file absent, ETag saved. */
    if (browser_downloads_resume_exec(&item, "/home/admin/Downloads/pkg.bin.part",
                                      0u, NULL, &k_io, &m, cancel_at_512, NULL) != -1 ||
        !item.cancelled || !m.part_exists || m.part_len != 512u ||
        m.final_exists || strcmp(item.etag, "\"v1\"") != 0) f++;

    /* Resume with matching strong ETag -> 206 append -> atomic rename exact match. */
    if (browser_downloads_resume_exec(&item, "/home/admin/Downloads/pkg.bin.part",
                                      m.part_len, item.etag, &k_io, &m, NULL, NULL) != 0 ||
        strcmp(m.last_range, "bytes=512-") != 0 ||
        strcmp(m.last_if_range, "\"v1\"") != 0 ||
        !m.final_exists || m.final_len != sizeof(v1) ||
        memcmp(m.final_buf, v1, sizeof(v1)) != 0 || m.rename_calls != 1) f++;

    /* Changed ETag restarts cleanly from byte 0 (no mixed v1+v2 corruption). */
    m.final_exists = 0; m.part_exists = 1; m.part_len = 512u;
    memcpy(m.part, v1, 512u);
    m.srv_data = v2; m.srv_etag = "\"v2\"";
    if (browser_downloads_resume_exec(&item, "/home/admin/Downloads/pkg.bin.part",
                                      512u, "\"v1\"", &k_io, &m, NULL, NULL) != 0 ||
        !m.final_exists || m.final_len != sizeof(v2) ||
        memcmp(m.final_buf, v2, sizeof(v2)) != 0) f++;

    /* 416 discards stale .part and asks caller to restart. */
    m.force_416 = 1; m.part_exists = 1; m.part_len = 512u;
    if (browser_downloads_resume_exec(&item, "/home/admin/Downloads/pkg.bin.part",
                                      512u, "\"v2\"", &k_io, &m, NULL, NULL) != -2 ||
        m.part_exists || m.unlink_calls == 0) f++;
  }

  printf("[test_p14_fetch_downloads] failures=%d\n", f);
  return f ? 1 : 0;
}

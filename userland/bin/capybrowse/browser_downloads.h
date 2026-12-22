/*
 * userland/bin/capybrowse/browser_downloads.h — Streaming file download
 * manager saving safely to /home/<user>/Downloads on CAPYFS.
 *
 * Enforces:
 *   - Strict filename extraction from Content-Disposition or URL basename
 *   - Path-traversal & control-byte sanitization (rejects "..", "/", "\\", NUL)
 *   - Safe size ceiling (default 64 MiB) & MIME classification
 *   - Streaming chunk writes to CAPYFS via capy_open/capy_write/capy_close
 *   - Live progress tracking and download history list for the UI
 */
#ifndef CAPYOS_BROWSER_DOWNLOADS_H
#define CAPYOS_BROWSER_DOWNLOADS_H

#include <stddef.h>
#include <stdint.h>

#include "browser_navigation.h"

#define BROWSER_DOWNLOAD_MAX_ITEMS    16u
#define BROWSER_DOWNLOAD_NAME_MAX     128u
#define BROWSER_DOWNLOAD_PATH_MAX     256u
#define BROWSER_DOWNLOAD_MAX_BYTES    (64u * 1024u * 1024u)

enum browser_download_status {
  BROWSER_DL_IDLE = 0,
  BROWSER_DL_IN_PROGRESS = 1,
  BROWSER_DL_COMPLETED = 2,
  BROWSER_DL_FAILED = 3,
  BROWSER_DL_BLOCKED = 4
};

enum browser_dl_resume_action {
  BROWSER_DL_RESUME_RESTART = 0,
  BROWSER_DL_RESUME_APPEND = 1,
  BROWSER_DL_RESUME_DISCARD_RETRY = 2,
  BROWSER_DL_RESUME_FAIL = 3
};

struct browser_download_item {
  enum browser_download_status status;
  char url[BROWSER_NAVIGATION_URL_MAX];
  char filename[BROWSER_DOWNLOAD_NAME_MAX];
  char save_path[BROWSER_DOWNLOAD_PATH_MAX];
  size_t bytes_received;
  size_t total_bytes;
  int http_status;
  int cancelled;
  char etag[128];
};

struct browser_download_manager {
  struct browser_download_item items[BROWSER_DOWNLOAD_MAX_ITEMS];
  size_t count;
  char download_dir[128];
};

typedef void (*browser_download_progress_fn)(
    const struct browser_download_item *item, void *ctx);

void browser_downloads_init(struct browser_download_manager *mgr,
                            const char *download_dir);

/* Pure helper: returns 1 if the response headers (Content-Disposition or
 * Content-Type) indicate a file download rather than a renderable document. */
int browser_downloads_should_download(const char *content_type,
                                      const char *content_disposition);

/* Pure helper: derive and strictly sanitize a safe basename from
 * `content_disposition` (preferred) or `url`. Rejects traversal ("..", "/",
 * "\\", leading dot) and control chars; falls back to "download.bin". */
int browser_downloads_sanitize_filename(const char *url,
                                        const char *content_disposition,
                                        char *out_name, size_t out_cap);

/* Build full destination path `<download_dir>/<safe_name>` with bounds check. */
int browser_downloads_build_path(const struct browser_download_manager *mgr,
                                 const char *safe_name, char *out_path,
                                 size_t out_cap);

/* Build `<save_path>.part` same-volume temporary path for atomic publish. */
int browser_downloads_build_part_path(const char *save_path,
                                      char *out_part_path, size_t out_cap);

/* Decide how to handle a download/resume HTTP response per RFC 9110.
 * Accepts 206 append ONLY when strong ETag matches and Content-Range starts
 * exactly at `existing_bytes`; 200 restarts; 416 discards stale partial. */
enum browser_dl_resume_action browser_downloads_plan_resume(
    size_t existing_bytes, const char *saved_etag,
    int resp_status, const char *resp_etag, const char *content_range);

/* Redirect method/body policy for 301/302/303/307/308 (RFC 9110).
 * Sets `*out_drop_body` to 1 when converting POST -> GET.
 * Returns 0 if allowed, -1 if cross-origin 307/308 replay is unauthorized. */
int browser_downloads_redirect_policy(int status, const char *orig_method,
                                      int same_origin, int allow_cross_origin_replay,
                                      const char **out_method, int *out_drop_body);

/* Format "bytes=<offset>-" Range header value. Returns 0 on success. */
int browser_downloads_format_range(size_t offset, char *out_range,
                                   size_t out_cap);

typedef int (*browser_dl_data_cb)(const uint8_t *chunk, size_t len, void *sctx);
typedef int (*browser_dl_cancel_cb)(size_t bytes_so_far, void *ctx);

/* Host-testable I/O callbacks for atomic cancel/resume (.part + ETag + Range). */
struct browser_dl_resume_io {
  int (*open_part)(void *ctx, const char *part_path, int append);
  long (*write_part)(void *ctx, int fd, const uint8_t *data, size_t len);
  void (*close_part)(void *ctx, int fd);
  int (*rename_file)(void *ctx, const char *from, const char *to);
  int (*unlink_file)(void *ctx, const char *path);
  int (*fetch_stream)(void *ctx, const char *url,
                      const char *range_hdr, const char *if_range_hdr,
                      int (*decide_cb)(int status, const char *etag,
                                       const char *crange, size_t clen,
                                       void *dctx),
                      void *dctx,
                      browser_dl_data_cb on_data, void *sctx);
};

/* Execute a download or Range resume with safe cancel retention and atomic
 * publish. Returns 0 on complete publish, -2 when 416 discarded stale .part,
 * -1 on failure or user cancellation (preserving .part + ETag on cancel). */
int browser_downloads_resume_exec(struct browser_download_item *item,
                                  const char *part_path,
                                  size_t existing_bytes,
                                  const char *saved_etag,
                                  const struct browser_dl_resume_io *io,
                                  void *io_ctx,
                                  browser_dl_cancel_cb should_cancel,
                                  void *cancel_ctx);

/* Execute a streaming HTTP/HTTPS download (following up to 5 safe redirects,
 * blocking HTTPS->HTTP downgrades & SSRF) directly to CAPYFS! */
int browser_downloads_start(struct browser_download_manager *mgr,
                            const char *url, const char *origin_host,
                            browser_download_progress_fn on_progress,
                            void *progress_ctx,
                            size_t *out_item_index);

/* Save an already-fetched in-memory response directly to Downloads (used when
 * navigation discovers Content-Disposition: attachment or binary MIME). */
int browser_downloads_save_buffer(struct browser_download_manager *mgr,
                                  const char *url,
                                  const char *content_disposition,
                                  const uint8_t *data, size_t len,
                                  size_t *out_item_index);

#endif /* CAPYOS_BROWSER_DOWNLOADS_H */

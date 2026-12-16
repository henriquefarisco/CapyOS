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

struct browser_download_item {
  enum browser_download_status status;
  char url[BROWSER_NAVIGATION_URL_MAX];
  char filename[BROWSER_DOWNLOAD_NAME_MAX];
  char save_path[BROWSER_DOWNLOAD_PATH_MAX];
  size_t bytes_received;
  size_t total_bytes;
  int http_status;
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

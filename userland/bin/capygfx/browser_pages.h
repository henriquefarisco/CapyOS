/*
 * userland/bin/capygfx/browser_pages.h — Native internal capy:// pages
 * (Start, History, Downloads, Bookmarks, Security Shield, HTML5/JS Games)
 * and Google Search link/tracker unwrapping for Navegador Capy.
 *
 * Pure freestanding C (no libc, no heap, bounded caller buffers).
 */
#ifndef CAPYOS_CAPYGFX_BROWSER_PAGES_H
#define CAPYOS_CAPYGFX_BROWSER_PAGES_H

#include <stddef.h>
#include <stdint.h>

#include "browser_downloads.h"
#include "browser_history.h"
#include "net/http_privacy.h"

/* Returns 1 if `url` is an internal browser page (`http://start.capyos/` or
 * `capy://...`). */
int browser_pages_is_internal(const char *url);

/* Generate the HTML document for an internal URL into `out_html`.
 * Returns generated length (>0) on success, 0 if not an internal route. */
size_t browser_pages_render(const char *url,
                            const struct browser_history_store *history,
                            const struct browser_download_manager *downloads,
                            const struct http_privacy_stats *privacy,
                            int private_mode,
                            char *out_html, size_t out_cap);

/* Unwrap Google click-tracking redirect URLs (`/url?q=https://...&sa=U&ved=...`
 * or `https://www.google.com/url?q=...`) directly to the real destination URL.
 * Returns 1 if unwrapped into `out_url`, 0 if `url` was not a Google tracker. */
int browser_pages_unwrap_google_redirect(const char *url, char *out_url,
                                         size_t out_cap);

#endif /* CAPYOS_CAPYGFX_BROWSER_PAGES_H */

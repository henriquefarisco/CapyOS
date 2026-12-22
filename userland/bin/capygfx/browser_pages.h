/*
 * userland/bin/capygfx/browser_pages.h — Native internal capy:// pages
 * (Start, History, Downloads, Bookmarks, Security Shield, HTML5/JS Games)
 * for Navegador Capy.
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

#define BROWSER_PAGES_DEFAULT_SEARCH_LABEL "Busca Web"
#define BROWSER_PAGES_DEFAULT_SEARCH_ACTION "https://duckduckgo.com/"

/* Returns 1 if `url` is an internal browser page (`http://start.capyos/` or
 * `capy://...`). */
int browser_pages_is_internal(const char *url);

/* Configure the search engine label and form action URL rendered on
 * `capy://start`. Passing NULL or empty resets to the built-in default. */
void browser_pages_set_search_engine(const char *label, const char *action_url);
const char *browser_pages_get_search_label(void);
const char *browser_pages_get_search_action(void);

/* Generate the HTML document for an internal URL into `out_html`.
 * Returns generated length (>0) on success, 0 if not an internal route. */
size_t browser_pages_render(const char *url,
                            const struct browser_history_store *history,
                            const struct browser_download_manager *downloads,
                            const struct http_privacy_stats *privacy,
                            int private_mode,
                            char *out_html, size_t out_cap);

#endif /* CAPYOS_CAPYGFX_BROWSER_PAGES_H */

/*
 * userland/bin/capygfx/browser_app_sandbox_idb.h
 *
 * P16b-3 (Etapa 16B): Runtime glue connecting CapyOS's verified
 * `browser_iframe_sandbox` (nested sandboxed iframes, opaque origin,
 * postMessage targetOrigin, focus routing) and `browser_indexeddb`
 * (origin-scoped transactional IndexedDB with atomic rollback) into
 * Navegador Capy. Private mode is strictly in-memory with zero disk writes.
 *
 * Pure freestanding C11; bulk IDB engines are lazily allocated (never on the
 * 64 KiB ring-3 stack or .bss bloat).
 */
#ifndef CAPYOS_CAPYGFX_BROWSER_APP_SANDBOX_IDB_H
#define CAPYOS_CAPYGFX_BROWSER_APP_SANDBOX_IDB_H

#include <stddef.h>
#include <stdint.h>

#include "browser_iframe_sandbox.h"
#include "browser_indexeddb.h"
#include "browser_navigation.h"
#include "dom.h"

#define CAPY_FRAMES_MAX           16u
#define CAPY_FRAMES_MAX_DEPTH     8u
#define CAPY_LIVE_IFRAMES_MAX     4u
#define CAPY_LIVE_IFRAME_HTML_MAX 65536u
#define CAPY_LIVE_IFRAME_TEXT_MAX 512u

typedef int (*browser_frame_fetch_fn)(void *ctx, const char *url,
                                      char *out_html, size_t out_cap,
                                      size_t *out_len, int *out_status);

struct browser_frame_entry {
  uint8_t used;
  uint8_t focused;
  uint8_t depth;
  uint8_t is_top;
  uint32_t frame_id;
  uint32_t parent_frame_id;
  size_t dom_node;
  uint32_t sbx_flags;
  char src[BROWSER_NAVIGATION_URL_MAX];
  char doc_origin[CAPY_PM_ORIGIN_MAX];
  char effective_origin[CAPY_PM_ORIGIN_MAX];
};

/* ---- Nested Iframe Sandbox & postMessage Routing ------------------------ */

void browser_frames_reset(const char *top_url, const char *top_origin);
size_t browser_frames_discover(const struct capy_dom_doc *doc,
                               const char *base_url, const char *doc_origin);
const struct browser_frame_entry *browser_frames_find_by_dom(size_t dom_node);
const struct browser_frame_entry *browser_frames_find_by_id(uint32_t frame_id);
size_t browser_frames_count(void);

/* Focus routing across top document (0) and nested sandboxed iframes. */
int browser_frames_focus_node(size_t dom_node);
void browser_frames_blur(void);
uint32_t browser_frames_focused_id(void);
const struct browser_frame_entry *browser_frames_focused_entry(void);

/* Sandbox policy queries for a DOM node (top frame or nested iframe). */
int browser_frames_allows_script(size_t dom_node);
int browser_frames_allows_form(size_t dom_node);
int browser_frames_allows_top_nav(size_t dom_node);
int browser_frames_allows_download(size_t dom_node);

/* postMessage with strict targetOrigin check (rejects explicit match on "null"). */
int browser_frames_post_message(uint32_t src_frame_id, uint32_t dst_frame_id,
                                const char *target_origin, const char *data);
int browser_frames_dequeue_message(struct capy_post_message *out);

struct j2_vm;

/* Live cross-origin iframe fetch, bounded HTML/style summary & render hook. */
void browser_frames_clear_live(void);
void browser_frames_set_fetch_cb(browser_frame_fetch_fn fn, void *ctx);
int browser_frames_post_message_node(size_t iframe_dom_node,
                                     const char *target_origin,
                                     const char *data, size_t data_len);
int browser_frames_pump(struct j2_vm *parent_vm,
                        const struct capy_dom_doc *parent_doc,
                        const char *parent_url, const char *parent_origin,
                        void *(*alloc_fn)(void *, size_t),
                        void (*free_fn)(void *, void *, size_t),
                        void (*yield_fn)(void *));
int browser_frames_ingest_html(uint32_t frame_id, const char *html,
                               size_t html_len, int http_status);
int browser_frames_set_text(uint32_t frame_id, const char *text);
size_t browser_frames_fetch_with_cb(browser_frame_fetch_fn fn, void *ctx);
int browser_frames_resolve_render(void *ctx, size_t dom_node,
                                  const char **out_text, size_t *out_len,
                                  uint32_t *out_bg, uint32_t *out_fg,
                                  const char **out_origin, int *out_loaded);

/* ---- Transactional IndexedDB Runtime Glue ------------------------------- */

int browser_rt_idb_open(const char *origin, int private_mode, const char *name,
                        uint32_t version, struct idb_db **out_db);
int browser_rt_idb_create_store(struct idb_db *db, const char *store_name);
int browser_rt_idb_tx_begin(struct idb_db *db, enum idb_tx_mode mode,
                            struct idb_tx *tx);
int browser_rt_idb_tx_put(struct idb_tx *tx, const char *store_name,
                          const char *key, const char *val, int private_mode);
int browser_rt_idb_tx_get(const struct idb_tx *tx, const char *store_name,
                          const char *key, char *out_val, size_t out_cap);
int browser_rt_idb_tx_delete(struct idb_tx *tx, const char *store_name,
                             const char *key, int private_mode);
int browser_rt_idb_tx_commit(struct idb_tx *tx, int private_mode);
int browser_rt_idb_tx_abort(struct idb_tx *tx);

/* Wipe all in-memory private-mode IndexedDB databases immediately. */
void browser_rt_idb_clear_private(void);
/* Reset host test state (frees/zeroes both engines). */
void browser_rt_idb_reset_all(void);
/* Count of disk writes performed by IDB (must remain 0 in private mode). */
uint32_t browser_rt_idb_disk_writes(void);

#endif /* CAPYOS_CAPYGFX_BROWSER_APP_SANDBOX_IDB_H */

/*
 * userland/bin/capybrowse/browser_history.h — Persistent browsing history and
 * bookmarks persisted on CAPYFS per user (with Private Mode suppression).
 *
 * Pure freestanding C (uses capylibc syscalls for persistence, injectable/pure
 * formatting & search helpers for host unit testing).
 */
#ifndef CAPYOS_BROWSER_HISTORY_H
#define CAPYOS_BROWSER_HISTORY_H

#include <stddef.h>
#include <stdint.h>

#include "browser_navigation.h"

#define BROWSER_HISTORY_MAX_ENTRIES   128u
#define BROWSER_HISTORY_TITLE_MAX     96u
#define BROWSER_BOOKMARK_MAX_ENTRIES  64u

struct browser_history_entry {
  int64_t timestamp;
  char title[BROWSER_HISTORY_TITLE_MAX];
  char url[BROWSER_NAVIGATION_URL_MAX];
};

struct browser_bookmark_entry {
  char title[BROWSER_HISTORY_TITLE_MAX];
  char url[BROWSER_NAVIGATION_URL_MAX];
};

struct browser_history_store {
  struct browser_history_entry entries[BROWSER_HISTORY_MAX_ENTRIES];
  size_t count;
  struct browser_bookmark_entry bookmarks[BROWSER_BOOKMARK_MAX_ENTRIES];
  size_t bookmark_count;
  int private_mode;
  char storage_dir[128];
};

void browser_history_init(struct browser_history_store *store,
                          const char *storage_dir);

/* Record a visited page (no-op when private_mode != 0 or internal URL). */
int browser_history_record(struct browser_history_store *store,
                           int64_t timestamp, const char *title,
                           const char *url);

/* Delete a single entry by index (0 = newest when iterating backwards, or direct
 * index in entries[0..count-1]). */
int browser_history_delete(struct browser_history_store *store, size_t index);

/* Clear all history entries. */
void browser_history_clear(struct browser_history_store *store);

/* Search history entries matching `query` (case-insensitive substring of title
 * or URL). Writes matching indices (newest first) into `out_indices`. */
size_t browser_history_search(const struct browser_history_store *store,
                              const char *query, size_t *out_indices,
                              size_t max_out);

/* Bookmarks management. */
int browser_history_is_bookmarked(const struct browser_history_store *store,
                                  const char *url);
int browser_history_toggle_bookmark(struct browser_history_store *store,
                                    const char *title, const char *url);

/* Pure TSV serialization/deserialization (host-testable without VFS). */
size_t browser_history_serialize(const struct browser_history_store *store,
                                 char *buf, size_t cap);
size_t browser_history_deserialize(struct browser_history_store *store,
                                   const char *buf, size_t len);
size_t browser_bookmarks_serialize(const struct browser_history_store *store,
                                   char *buf, size_t cap);
size_t browser_bookmarks_deserialize(struct browser_history_store *store,
                                     const char *buf, size_t len);

/* CAPYFS persistence (ring-3 syscalls capy_open/read/write/mkdir). */
int browser_history_load_disk(struct browser_history_store *store);
int browser_history_save_disk(const struct browser_history_store *store);

#endif /* CAPYOS_BROWSER_HISTORY_H */

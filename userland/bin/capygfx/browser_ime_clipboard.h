/*
 * userland/bin/capygfx/browser_ime_clipboard.h
 *
 * P17b-1 (Etapa 16B): Dead-key / IME composition state machine (PT-BR, EN, ES)
 * and user-gesture-gated clipboard access policy.
 * Pure freestanding C11; zero dynamic allocation.
 */
#ifndef CAPYOS_BROWSER_IME_CLIPBOARD_H
#define CAPYOS_BROWSER_IME_CLIPBOARD_H

#include <stddef.h>
#include <stdint.h>

#define CAPY_IME_PREEDIT_MAX   16u
#define CAPY_CLIP_MAX_BYTES    4096u
#define CAPY_CLIP_GESTURE_MS   5000u

/* Key modifier bitmask (additive convention for capy_gfx_event.mods). */
#define CAPY_KEY_MOD_SHIFT     (1u << 0)
#define CAPY_KEY_MOD_CTRL      (1u << 1)
#define CAPY_KEY_MOD_ALT       (1u << 2)
#define CAPY_KEY_MOD_DEAD      0x8000u

/* P17b-3: Single-file grant state for <input type="file"> picker. */
#define CAPY_FILE_PICK_PATH_MAX   256u
#define CAPY_FILE_PICK_NAME_MAX   96u
#define CAPY_FILE_PICK_ORIGIN_MAX 128u

enum capy_ime_result {
  CAPY_IME_NONE = 0,       /* key consumed as preedit (waiting for base char) */
  CAPY_IME_COMMIT = 1,     /* `out_utf8` holds committed UTF-8 text */
  CAPY_IME_PASSTHROUGH = 2 /* caller should handle non-text key normally */
};

struct capy_ime_state {
  char pending_dead; /* 0, '\'', '`', '^', '~', '"' */
  char preedit[CAPY_IME_PREEDIT_MAX];
};

void browser_ime_init(struct capy_ime_state *st);

/* Feed a decoded character keystroke (dead_flag=1 for dead accent keys).
 * Handles PT-BR/ES compositions (á é í ó ú â ê ô ã õ à ü ñ ç and uppercase),
 * double dead-key literal emit, and fallback `<dead><ch>` on unknown pairs. */
enum capy_ime_result browser_ime_feed_key(struct capy_ime_state *st,
                                          char ch, int is_dead,
                                          char *out_utf8, size_t out_cap);

/* Cancel any active preedit composition (e.g. Escape / focus change). */
void browser_ime_cancel(struct capy_ime_state *st);
int browser_ime_has_preedit(const struct capy_ime_state *st);
const char *browser_ime_preedit(const struct capy_ime_state *st);

/* Clipboard permission policy (requires recent user gesture for read/write). */
struct capy_clipboard_gate {
  uint64_t last_gesture_ms;
  int has_gesture;
  int permission_granted;
  char text[CAPY_CLIP_MAX_BYTES];
  size_t text_len;
};

void browser_clip_init(struct capy_clipboard_gate *cg);
void browser_clip_note_gesture(struct capy_clipboard_gate *cg, uint64_t now_ms);
void browser_clip_set_permission(struct capy_clipboard_gate *cg, int granted);

/* Returns 0 on success, -1 if denied (no recent gesture / no permission / CTL). */
int browser_clip_write(struct capy_clipboard_gate *cg, uint64_t now_ms,
                       const char *utf8, size_t len);
int browser_clip_read(const struct capy_clipboard_gate *cg, uint64_t now_ms,
                      char *out, size_t out_cap, size_t *out_len);

/* Accept clipboard payload from desktop event only while gesture is fresh. */
int browser_clip_ingest_event_data(struct capy_clipboard_gate *cg,
                                   uint64_t now_ms, const char *utf8,
                                   size_t len);

/* Optional host/desktop picker hook for <input type="file">.
 * Returns: 1 = accepted immediately (*out_path populated), 0 = canceled,
 *         -1 = async (wait for CAPY_GFX_EV_FILE_PICK_RESULT). */
typedef int (*capy_file_pick_hook_fn)(void *ctx, uint32_t generation,
                                      const char *origin, size_t dom_node,
                                      char *out_path, size_t out_cap);

struct capy_file_pick_state {
  int pending;
  int granted;
  int revoked;
  uint32_t generation;
  size_t dom_node;
  char origin[CAPY_FILE_PICK_ORIGIN_MAX];
  char path[CAPY_FILE_PICK_PATH_MAX];
  char filename[CAPY_FILE_PICK_NAME_MAX];
  capy_file_pick_hook_fn hook;
  void *hook_ctx;
};

void browser_file_pick_init(struct capy_file_pick_state *fp);
void browser_file_pick_set_hook(struct capy_file_pick_state *fp,
                                capy_file_pick_hook_fn hook, void *ctx);
/* Begin a picker request; revokes any previous file grant immediately. */
int browser_file_pick_open(struct capy_file_pick_state *fp, size_t dom_node,
                           const char *origin);
/* Complete a pending picker request (accepted=0 cancels & clears grant). */
int browser_file_pick_complete(struct capy_file_pick_state *fp,
                               uint32_t generation, int accepted,
                               const char *chosen_path);
/* Immediately revoke any granted or pending file access. */
void browser_file_pick_revoke(struct capy_file_pick_state *fp);
/* Returns sanitized basename (never full path) iff granted && !revoked &&
 * matching (dom_node, origin). Returns NULL otherwise. */
const char *browser_file_pick_filename(const struct capy_file_pick_state *fp,
                                       size_t dom_node, const char *origin);

#endif /* CAPYOS_BROWSER_IME_CLIPBOARD_H */

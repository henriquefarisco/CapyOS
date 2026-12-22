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

#endif /* CAPYOS_BROWSER_IME_CLIPBOARD_H */

/*
 * tests/userland/test_p17_ime_clipboard.c — P17b-1 host ASan/UBSan test for
 * PT-BR/EN/ES dead-key composition and user-gesture-gated clipboard access.
 */
#include <stdio.h>
#include <string.h>

#include "browser_ime_clipboard.h"

int main(void) {
  int f = 0;
  struct capy_ime_state ime;
  struct capy_clipboard_gate clip;
  char out[16], cbuf[64];
  size_t clen = 0u;

  browser_ime_init(&ime);
  /* PT-BR: ~ + a -> ã, ' + c -> ç, ^ + e -> ê, ` + a -> à */
  if (browser_ime_feed_key(&ime, '~', 1, out, sizeof(out)) != CAPY_IME_NONE) f++;
  if (browser_ime_feed_key(&ime, 'a', 0, out, sizeof(out)) != CAPY_IME_COMMIT ||
      strcmp(out, "\xC3\xA3") != 0) f++;
  if (browser_ime_feed_key(&ime, '\'', 1, out, sizeof(out)) != CAPY_IME_NONE) f++;
  if (browser_ime_feed_key(&ime, 'c', 0, out, sizeof(out)) != CAPY_IME_COMMIT ||
      strcmp(out, "\xC3\xA7") != 0) f++;
  if (browser_ime_feed_key(&ime, '^', 1, out, sizeof(out)) != CAPY_IME_NONE) f++;
  if (browser_ime_feed_key(&ime, 'e', 0, out, sizeof(out)) != CAPY_IME_COMMIT ||
      strcmp(out, "\xC3\xAA") != 0) f++;
  /* ES: ~ + n -> ñ */
  if (browser_ime_feed_key(&ime, '~', 1, out, sizeof(out)) != CAPY_IME_NONE) f++;
  if (browser_ime_feed_key(&ime, 'n', 0, out, sizeof(out)) != CAPY_IME_COMMIT ||
      strcmp(out, "\xC3\xB1") != 0) f++;
  /* Double dead-key emits literal; unknown pair emits both; cancel clears. */
  if (browser_ime_feed_key(&ime, '~', 1, out, sizeof(out)) != CAPY_IME_NONE) f++;
  if (browser_ime_feed_key(&ime, '~', 1, out, sizeof(out)) != CAPY_IME_COMMIT ||
      strcmp(out, "~") != 0) f++;
  if (browser_ime_feed_key(&ime, '^', 1, out, sizeof(out)) != CAPY_IME_NONE) f++;
  if (browser_ime_feed_key(&ime, 'x', 0, out, sizeof(out)) != CAPY_IME_COMMIT ||
      strcmp(out, "^x") != 0) f++;
  if (browser_ime_feed_key(&ime, '\'', 1, out, sizeof(out)) != CAPY_IME_NONE) f++;
  browser_ime_cancel(&ime);
  if (browser_ime_feed_key(&ime, 'a', 0, out, sizeof(out)) != CAPY_IME_COMMIT ||
      strcmp(out, "a") != 0) f++;

  /* Clipboard gate: denied without gesture, write allowed on gesture, read needs perm. */
  browser_clip_init(&clip);
  if (browser_clip_write(&clip, 1000u, "hello", 5u) != -1) f++;
  browser_clip_note_gesture(&clip, 1000u);
  if (browser_clip_write(&clip, 1200u, "capy", 4u) != 0) f++;
  if (browser_clip_read(&clip, 1200u, cbuf, sizeof(cbuf), &clen) != -1) f++;
  browser_clip_set_permission(&clip, 1);
  if (browser_clip_read(&clip, 1300u, cbuf, sizeof(cbuf), &clen) != 0 ||
      clen != 4u || strcmp(cbuf, "capy") != 0) f++;
  /* Expired gesture blocks read/write. */
  if (browser_clip_read(&clip, 7000u, cbuf, sizeof(cbuf), &clen) != -1) f++;
  if (browser_clip_write(&clip, 7000u, "late", 4u) != -1) f++;

  printf("[test_p17_ime_clipboard] failures=%d\n", f);
  return f ? 1 : 0;
}

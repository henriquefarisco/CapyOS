/*
 * userland/bin/capygfx/browser_ime_clipboard.c
 *
 * P17b-1 (Etapa 16B): Dead-key composition (PT-BR/EN/ES) & clipboard gate.
 */
#include "browser_ime_clipboard.h"

static int ime_copy(char *dst, size_t cap, const char *src) {
  size_t i = 0u;
  if (!dst || cap == 0u || !src) return -1;
  while (src[i]) {
    if (i + 1u >= cap) return -1;
    dst[i] = src[i];
    i++;
  }
  dst[i] = '\0';
  return 0;
}

void browser_ime_init(struct capy_ime_state *st) {
  if (!st) return;
  st->pending_dead = 0;
  st->preedit[0] = '\0';
}

void browser_ime_cancel(struct capy_ime_state *st) {
  browser_ime_init(st);
}

static const char *ime_compose_pair(char dead, char ch) {
  switch (dead) {
    case '\'':
      switch (ch) {
        case 'a': return "\xC3\xA1"; case 'A': return "\xC3\x81"; /* á Á */
        case 'e': return "\xC3\xA9"; case 'E': return "\xC3\x89"; /* é É */
        case 'i': return "\xC3\xAD"; case 'I': return "\xC3\x8D"; /* í Í */
        case 'o': return "\xC3\xB3"; case 'O': return "\xC3\x93"; /* ó Ó */
        case 'u': return "\xC3\xBA"; case 'U': return "\xC3\x9A"; /* ú Ú */
        case 'c': return "\xC3\xA7"; case 'C': return "\xC3\x87"; /* ç Ç */
        default: return NULL;
      }
    case '`':
      switch (ch) {
        case 'a': return "\xC3\xA0"; case 'A': return "\xC3\x80"; /* à À */
        case 'e': return "\xC3\xA8"; case 'E': return "\xC3\x88"; /* è È */
        case 'i': return "\xC3\xAC"; case 'I': return "\xC3\x8C"; /* ì Ì */
        case 'o': return "\xC3\xB2"; case 'O': return "\xC3\x92"; /* ò Ò */
        case 'u': return "\xC3\xB9"; case 'U': return "\xC3\x99"; /* ù Ù */
        default: return NULL;
      }
    case '^':
      switch (ch) {
        case 'a': return "\xC3\xA2"; case 'A': return "\xC3\x82"; /* â Â */
        case 'e': return "\xC3\xAA"; case 'E': return "\xC3\x8A"; /* ê Ê */
        case 'i': return "\xC3\xAE"; case 'I': return "\xC3\x8E"; /* î Î */
        case 'o': return "\xC3\xB4"; case 'O': return "\xC3\x94"; /* ô Ô */
        case 'u': return "\xC3\xBB"; case 'U': return "\xC3\x9B"; /* û Û */
        default: return NULL;
      }
    case '~':
      switch (ch) {
        case 'a': return "\xC3\xA3"; case 'A': return "\xC3\x83"; /* ã Ã */
        case 'o': return "\xC3\xB5"; case 'O': return "\xC3\x95"; /* õ Õ */
        case 'n': return "\xC3\xB1"; case 'N': return "\xC3\x91"; /* ñ Ñ */
        default: return NULL;
      }
    case '"':
      switch (ch) {
        case 'a': return "\xC3\xA4"; case 'A': return "\xC3\x84"; /* ä Ä */
        case 'e': return "\xC3\xAB"; case 'E': return "\xC3\x8B"; /* ë Ë */
        case 'i': return "\xC3\xAF"; case 'I': return "\xC3\x8F"; /* ï Ï */
        case 'o': return "\xC3\xB6"; case 'O': return "\xC3\x96"; /* ö Ö */
        case 'u': return "\xC3\xBC"; case 'U': return "\xC3\x9C"; /* ü Ü */
        default: return NULL;
      }
    default:
      return NULL;
  }
}

enum capy_ime_result browser_ime_feed_key(struct capy_ime_state *st,
                                          char ch, int is_dead,
                                          char *out_utf8, size_t out_cap) {
  if (!st || !out_utf8 || out_cap < 4u) return CAPY_IME_PASSTHROUGH;
  out_utf8[0] = '\0';

  if (is_dead) {
    if (st->pending_dead == ch) {
      out_utf8[0] = ch;
      out_utf8[1] = '\0';
      browser_ime_init(st);
      return CAPY_IME_COMMIT;
    }
    st->pending_dead = ch;
    st->preedit[0] = ch;
    st->preedit[1] = '\0';
    return CAPY_IME_NONE;
  }

  if (st->pending_dead != 0) {
    char d = st->pending_dead;
    const char *comp = ime_compose_pair(d, ch);
    browser_ime_init(st);
    if (comp) {
      (void)ime_copy(out_utf8, out_cap, comp);
      return CAPY_IME_COMMIT;
    }
    if (ch == ' ') {
      out_utf8[0] = d;
      out_utf8[1] = '\0';
      return CAPY_IME_COMMIT;
    }
    out_utf8[0] = d;
    out_utf8[1] = ch;
    out_utf8[2] = '\0';
    return CAPY_IME_COMMIT;
  }

  if ((unsigned char)ch >= 0x20u && (unsigned char)ch != 0x7fu) {
    out_utf8[0] = ch;
    out_utf8[1] = '\0';
    return CAPY_IME_COMMIT;
  }
  return CAPY_IME_PASSTHROUGH;
}

void browser_clip_init(struct capy_clipboard_gate *cg) {
  if (!cg) return;
  cg->last_gesture_ms = 0u;
  cg->has_gesture = 0;
  cg->permission_granted = 0;
  cg->text[0] = '\0';
  cg->text_len = 0u;
}

void browser_clip_note_gesture(struct capy_clipboard_gate *cg, uint64_t now_ms) {
  if (!cg) return;
  cg->last_gesture_ms = now_ms;
  cg->has_gesture = 1;
}

void browser_clip_set_permission(struct capy_clipboard_gate *cg, int granted) {
  if (!cg) return;
  cg->permission_granted = granted ? 1 : 0;
}

static int clip_gesture_fresh(const struct capy_clipboard_gate *cg,
                              uint64_t now_ms) {
  if (!cg || !cg->has_gesture || now_ms < cg->last_gesture_ms) return 0;
  return (now_ms - cg->last_gesture_ms) <= CAPY_CLIP_GESTURE_MS;
}

int browser_clip_write(struct capy_clipboard_gate *cg, uint64_t now_ms,
                       const char *utf8, size_t len) {
  size_t i;
  if (!cg || (!utf8 && len > 0u) || len >= CAPY_CLIP_MAX_BYTES) return -1;
  if (!clip_gesture_fresh(cg, now_ms)) return -1;
  for (i = 0u; i < len; ++i) {
    unsigned char c = (unsigned char)utf8[i];
    if (c == 0u) return -1;
    cg->text[i] = (char)c;
  }
  cg->text[len] = '\0';
  cg->text_len = len;
  return 0;
}

int browser_clip_read(const struct capy_clipboard_gate *cg, uint64_t now_ms,
                      char *out, size_t out_cap, size_t *out_len) {
  size_t i;
  if (!cg || !out || out_cap == 0u) return -1;
  if (!cg->permission_granted || !clip_gesture_fresh(cg, now_ms)) return -1;
  if (cg->text_len + 1u > out_cap) return -1;
  for (i = 0u; i <= cg->text_len; ++i) out[i] = cg->text[i];
  if (out_len) *out_len = cg->text_len;
  return 0;
}

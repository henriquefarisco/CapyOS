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

int browser_ime_has_preedit(const struct capy_ime_state *st) {
  return (st && st->pending_dead != 0) ? 1 : 0;
}

const char *browser_ime_preedit(const struct capy_ime_state *st) {
  return (st && st->pending_dead != 0) ? st->preedit : "";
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

int browser_clip_ingest_event_data(struct capy_clipboard_gate *cg,
                                   uint64_t now_ms, const char *utf8,
                                   size_t len) {
  if (!cg || !cg->permission_granted) return -1;
  return browser_clip_write(cg, now_ms, utf8, len);
}

static int fp_eq(const char *a, const char *b) {
  size_t i = 0u;
  if (!a || !b) return 0;
  while (a[i] && b[i]) {
    if (a[i] != b[i]) return 0;
    i++;
  }
  return a[i] == b[i];
}

static int fp_has_traversal(const char *path) {
  size_t i = 0u;
  if (!path || !path[0]) return 1;
  while (path[i]) {
    unsigned char c = (unsigned char)path[i];
    if (c < 0x20u || c == 0x7fu) return 1;
    if (path[i] == '.' && path[i + 1u] == '.' &&
        (i == 0u || path[i - 1u] == '/' || path[i - 1u] == '\\') &&
        (path[i + 2u] == '\0' || path[i + 2u] == '/' || path[i + 2u] == '\\')) {
      return 1;
    }
    i++;
  }
  return 0;
}

static int fp_extract_basename(const char *path, char *out, size_t cap) {
  size_t len = 0u, start = 0u, i;
  if (!path || !out || cap < 2u) return -1;
  while (path[len]) {
    if (path[len] == '/' || path[len] == '\\') start = len + 1u;
    len++;
  }
  if (start >= len || (len - start) >= cap) return -1;
  for (i = 0u; start + i < len; ++i) {
    char ch = path[start + i];
    if (ch == '\t' || ch == '\r' || ch == '\n' || ch == ';') return -1;
    out[i] = ch;
  }
  out[len - start] = '\0';
  return (out[0] != '\0') ? 0 : -1;
}

void browser_file_pick_init(struct capy_file_pick_state *fp) {
  if (!fp) return;
  fp->pending = 0;
  fp->granted = 0;
  fp->revoked = 0;
  fp->generation = 0u;
  fp->dom_node = (size_t)-1;
  fp->origin[0] = '\0';
  fp->path[0] = '\0';
  fp->filename[0] = '\0';
  fp->hook = NULL;
  fp->hook_ctx = NULL;
}

void browser_file_pick_set_hook(struct capy_file_pick_state *fp,
                                capy_file_pick_hook_fn hook, void *ctx) {
  if (!fp) return;
  fp->hook = hook;
  fp->hook_ctx = ctx;
}

void browser_file_pick_revoke(struct capy_file_pick_state *fp) {
  if (!fp) return;
  fp->pending = 0;
  fp->granted = 0;
  fp->revoked = 1;
  fp->generation++;
  if (fp->generation == 0u) fp->generation = 1u;
  fp->dom_node = (size_t)-1;
  fp->origin[0] = '\0';
  fp->path[0] = '\0';
  fp->filename[0] = '\0';
}

int browser_file_pick_open(struct capy_file_pick_state *fp, size_t dom_node,
                           const char *origin) {
  char chosen[CAPY_FILE_PICK_PATH_MAX];
  int hrc;
  if (!fp || !origin || !origin[0] || fp_eq(origin, "null")) return -1;
  browser_file_pick_revoke(fp);
  fp->revoked = 0;
  fp->pending = 1;
  fp->dom_node = dom_node;
  if (ime_copy(fp->origin, sizeof(fp->origin), origin) != 0) {
    browser_file_pick_revoke(fp);
    return -1;
  }
  if (fp->hook) {
    chosen[0] = '\0';
    hrc = fp->hook(fp->hook_ctx, fp->generation, fp->origin, dom_node,
                   chosen, sizeof(chosen));
    if (hrc == 1)
      return browser_file_pick_complete(fp, fp->generation, 1, chosen);
    if (hrc == 0)
      return browser_file_pick_complete(fp, fp->generation, 0, NULL);
  }
  return 0; /* pending async CAPY_GFX_EV_FILE_PICK_RESULT */
}

int browser_file_pick_complete(struct capy_file_pick_state *fp,
                               uint32_t generation, int accepted,
                               const char *chosen_path) {
  char base[CAPY_FILE_PICK_NAME_MAX];
  if (!fp || !fp->pending || generation != fp->generation) return -1;
  fp->pending = 0;
  if (!accepted || !chosen_path || !chosen_path[0] ||
      fp_has_traversal(chosen_path)) {
    fp->granted = 0;
    fp->revoked = 1;
    fp->path[0] = '\0';
    fp->filename[0] = '\0';
    return 0;
  }
  if (ime_copy(fp->path, sizeof(fp->path), chosen_path) != 0 ||
      fp_extract_basename(chosen_path, base, sizeof(base)) != 0 ||
      ime_copy(fp->filename, sizeof(fp->filename), base) != 0) {
    fp->granted = 0;
    fp->revoked = 1;
    fp->path[0] = '\0';
    fp->filename[0] = '\0';
    return -1;
  }
  fp->granted = 1;
  fp->revoked = 0;
  return 1;
}

const char *browser_file_pick_filename(const struct capy_file_pick_state *fp,
                                       size_t dom_node, const char *origin) {
  if (!fp || !fp->granted || fp->revoked || !fp->filename[0]) return NULL;
  if (fp->dom_node != dom_node || !origin || !fp_eq(fp->origin, origin))
    return NULL;
  return fp->filename;
}

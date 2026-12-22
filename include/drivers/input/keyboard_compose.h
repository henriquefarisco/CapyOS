#ifndef KEYBOARD_COMPOSE_H
#define KEYBOARD_COMPOSE_H

static inline int keyboard_compose_is_dead_accent(char ch) {
  return ch == '\'' || ch == '`' || ch == '^' || ch == '~' || ch == '"';
}

static inline char keyboard_compose_dead_key(char accent, char base) {
  if (accent == '\'') {
    if (base == 'a')
      return (char)0xA0;
    if (base == 'e')
      return (char)0x82;
    if (base == 'i')
      return (char)0xA1;
    if (base == 'o')
      return (char)0xA2;
    if (base == 'u')
      return (char)0xA3;
    if (base == 'A')
      return (char)0xB5;
    if (base == 'E')
      return (char)0x90;
    if (base == 'I')
      return (char)0xD6;
    if (base == 'O')
      return (char)0xE0;
    if (base == 'U')
      return (char)0xE9;
  } else if (accent == '^') {
    if (base == 'a')
      return (char)0x83;
    if (base == 'e')
      return (char)0x88;
    if (base == 'i')
      return (char)0x8C;
    if (base == 'o')
      return (char)0x93;
    if (base == 'u')
      return (char)0x96;
    if (base == 'A')
      return (char)0xB6;
    if (base == 'E')
      return (char)0xD2;
    if (base == 'I')
      return (char)0xD7;
    if (base == 'O')
      return (char)0xE2;
    if (base == 'U')
      return (char)0xEA;
  } else if (accent == '~') {
    if (base == 'a')
      return (char)0xC6;
    if (base == 'o')
      return (char)0xE5;
    if (base == 'A')
      return (char)0xC7;
    if (base == 'O')
      return (char)0xE4;
  } else if (accent == '`') {
    if (base == 'a')
      return (char)0x85;
    if (base == 'A')
      return (char)0xB7;
  } else if (accent == '"') {
    if (base == 'u')
      return (char)0x81;
    if (base == 'U')
      return (char)0x9A;
  }
  return 0;
}

/*
 * Consume one printable key through the dead-key state machine.
 *
 * Returns 1 when a character should be emitted immediately in out_char.
 * Returns 0 when the key only armed a dead accent and no output is ready yet.
 *
 * If a non-composable character follows a dead accent, out_char receives the
 * accent and pending_char receives the base character so the caller can emit it
 * on the next poll/step.
 */
static inline int keyboard_compose_step(char *dead_accent, char *pending_char,
                                        char ch, int is_dead, char *out_char) {
  if (!dead_accent || !pending_char || !out_char) {
    return 0;
  }

  if (*dead_accent) {
    char accent = *dead_accent;
    *dead_accent = 0;

    if (ch == ' ') {
      *out_char = accent;
      return 1;
    }

    if (is_dead && keyboard_compose_is_dead_accent(ch)) {
      *out_char = accent;
      if (ch != accent) {
        *dead_accent = ch;
      }
      return 1;
    }

    {
      char composed = keyboard_compose_dead_key(accent, ch);
      if (composed) {
        *out_char = composed;
        return 1;
      }
    }

    *out_char = accent;
    *pending_char = ch;
    return 1;
  }

  if (is_dead && keyboard_compose_is_dead_accent(ch)) {
    *dead_accent = ch;
    return 0;
  }

  *out_char = ch;
  return 1;
}

/* Convert a printable ASCII or CP850 accented byte emitted by the keyboard
 * composer / ABNT2 layout into UTF-8 bytes for proportional UI rendering.
 * Returns the UTF-8 byte count (1 or 2), or 0 for non-printable bytes. */
static inline unsigned keyboard_compose_cp850_to_utf8(unsigned char b,
                                                      char out[4]) {
  unsigned cp = 0u;
  if (!out) return 0u;
  if (b >= 0x20u && b <= 0x7Eu) {
    out[0] = (char)b;
    out[1] = '\0';
    return 1u;
  }
  switch (b) {
    case 0x80u: cp = 0x00C7u; break; /* Ç */
    case 0x81u: cp = 0x00FCu; break; /* ü */
    case 0x82u: cp = 0x00E9u; break; /* é */
    case 0x83u: cp = 0x00E2u; break; /* â */
    case 0x85u: cp = 0x00E0u; break; /* à */
    case 0x87u: cp = 0x00E7u; break; /* ç */
    case 0x88u: cp = 0x00EAu; break; /* ê */
    case 0x8Cu: cp = 0x00EEu; break; /* î */
    case 0x90u: cp = 0x00C9u; break; /* É */
    case 0x93u: cp = 0x00F4u; break; /* ô */
    case 0x96u: cp = 0x00FBu; break; /* û */
    case 0x9Au: cp = 0x00DCu; break; /* Ü */
    case 0xA0u: cp = 0x00E1u; break; /* á */
    case 0xA1u: cp = 0x00EDu; break; /* í */
    case 0xA2u: cp = 0x00F3u; break; /* ó */
    case 0xA3u: cp = 0x00FAu; break; /* ú */
    case 0xA4u: cp = 0x00F1u; break; /* ñ */
    case 0xA5u: cp = 0x00D1u; break; /* Ñ */
    case 0xAAu: cp = 0x00AAu; break; /* ª */
    case 0xB5u: cp = 0x00C1u; break; /* Á */
    case 0xB6u: cp = 0x00C2u; break; /* Â */
    case 0xB7u: cp = 0x00C0u; break; /* À */
    case 0xBAu: cp = 0x00BAu; break; /* º */
    case 0xC6u: cp = 0x00E3u; break; /* ã */
    case 0xC7u: cp = 0x00C3u; break; /* Ã */
    case 0xD2u: cp = 0x00CAu; break; /* Ê */
    case 0xD6u: cp = 0x00CDu; break; /* Í */
    case 0xD7u: cp = 0x00CEu; break; /* Î */
    case 0xE0u: cp = 0x00D3u; break; /* Ó */
    case 0xE2u: cp = 0x00D4u; break; /* Ô */
    case 0xE4u: cp = 0x00D5u; break; /* Õ */
    case 0xE5u: cp = 0x00F5u; break; /* õ */
    case 0xE9u: cp = 0x00DAu; break; /* Ú */
    case 0xEAu: cp = 0x00DBu; break; /* Û */
    default: return 0u;
  }
  out[0] = (char)(0xC0u | (cp >> 6));
  out[1] = (char)(0x80u | (cp & 0x3Fu));
  out[2] = '\0';
  return 2u;
}

#endif /* KEYBOARD_COMPOSE_H */

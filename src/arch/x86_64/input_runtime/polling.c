#include "internal/input_runtime_internal.h"

static int emit_arrow_escape(struct x64_input_runtime *runtime, uint8_t sc,
                             char *out_char) {
  char dir = 0;

  switch (sc) {
  case 0x48:
    dir = 'A';
    break; /* Up */
  case 0x50:
    dir = 'B';
    break; /* Down */
  case 0x4D:
    dir = 'C';
    break; /* Right */
  case 0x4B:
    dir = 'D';
    break; /* Left */
  default:
    return 0;
  }

  runtime->escape_seq[0] = '[';
  runtime->escape_seq[1] = dir;
  runtime->escape_seq_len = 2;
  runtime->escape_seq_pos = 0;
  *out_char = 0x1B; /* ESC — first byte emitted immediately */
  return 1;
}

/* Handle Super make/break tap vs Super/Alt/Ctrl shell shortcuts.
 * Returns 1 when *out_char is set, -1 when consumed silently, 0 otherwise. */
static int handle_shell_hotkey(struct x64_input_runtime *runtime, uint8_t sc,
                               int extended, int key_break, char *out_char) {
  if (!runtime || !out_char) return 0;
  if (extended && (sc == 0x5Bu || sc == 0x5Cu)) {
    if (key_break) {
      int emit = (runtime->super_active && !runtime->super_used) ? 1 : 0;
      runtime->super_active = 0;
      runtime->super_used = 0;
      if (emit) {
        *out_char = (char)KEY_SUPER;
        return 1;
      }
      return -1;
    }
    runtime->super_active = 1;
    runtime->super_used = 0;
    return -1;
  }
  if (key_break) return 0;
  if (!extended && sc == 0x39u &&
      (runtime->alt_active || runtime->ctrl_active || runtime->super_active)) {
    if (runtime->super_active) runtime->super_used = 1;
    *out_char = (char)KEY_SEARCH;
    return 1;
  }
  if (!extended && sc == 0x0Fu &&
      (runtime->super_active || runtime->alt_active)) {
    if (runtime->super_active) runtime->super_used = 1;
    *out_char = (char)KEY_WORKSPACES;
    return 1;
  }
  return 0;
}

static int emit_tty_fallback_key(const struct x64_input_runtime *runtime,
                                 uint8_t sc, int extended, char *out_char) {
  if (!runtime || !out_char || extended || sc != 0x3Bu) return 0;
  if (!runtime->ctrl_active || !runtime->alt_active) return 0;
  *out_char = (char)KEY_TTY_FALLBACK;
  return 1;
}

static int emit_force_quit_key(const struct x64_input_runtime *runtime,
                               uint8_t sc, int extended, char *out_char) {
  if (!runtime || !out_char || extended || sc != 0x01u) return 0;
  if (!runtime->ctrl_active || !runtime->alt_active) return 0;
  *out_char = (char)KEY_FORCE_QUIT;
  return 1;
}

int x64_input_poll_char(struct x64_input_runtime *runtime, char *out_char) {
  char c = 0;
  uint8_t sc = 0;
  int key_break = 0;

  if (!runtime || !out_char) {
    return 0;
  }

  /* Drain any pending arrow-key escape sequence first. */
  if (runtime->escape_seq_pos < runtime->escape_seq_len) {
    *out_char = runtime->escape_seq[runtime->escape_seq_pos++];
    if (runtime->escape_seq_pos >= runtime->escape_seq_len) {
      runtime->escape_seq_len = 0;
      runtime->escape_seq_pos = 0;
    }
    return 1;
  }

  if (runtime->pending_char) {
    *out_char = runtime->pending_char;
    runtime->pending_char = 0;
    return 1;
  }

  for (uint32_t i = 0; i < runtime->order_count; ++i) {
    enum x64_input_backend backend = runtime->order[i];
    switch (backend) {
    case X64_INPUT_BACKEND_EFI: {
      uint16_t efi_uc = 0;
      uint16_t efi_sc = 0;
      if (runtime->has_efi &&
          efi_poll_key(runtime->efi_system_table, &efi_uc, &efi_sc)) {
        if (efi_uc == 0u) {
          uint8_t arrow_sc = 0;
          if (efi_sc == 0x01u) arrow_sc = 0x48u;      /* Up */
          else if (efi_sc == 0x02u) arrow_sc = 0x50u; /* Down */
          else if (efi_sc == 0x03u) arrow_sc = 0x4Du; /* Right */
          else if (efi_sc == 0x04u) arrow_sc = 0x4Bu; /* Left */
          if (arrow_sc && emit_arrow_escape(runtime, arrow_sc, out_char)) {
            x64_input_note_backend(runtime, backend);
            return 1;
          }
          if (efi_sc == 0x17u) {
            *out_char = 0x1B;
            x64_input_note_backend(runtime, backend);
            return 1;
          }
          if (efi_sc == 0x08u) {
            *out_char = '\b';
            x64_input_note_backend(runtime, backend);
            return 1;
          }
          break;
        }
        if (efi_uc == 0x0Du) {
          *out_char = '\n';
          x64_input_note_backend(runtime, backend);
          return 1;
        }
        if (efi_uc == 0x08u) {
          *out_char = '\b';
          x64_input_note_backend(runtime, backend);
          return 1;
        }
        if (efi_uc == 0x09u) {
          *out_char = '\t';
          x64_input_note_backend(runtime, backend);
          return 1;
        }
        if (efi_uc == 0x1Bu) {
          *out_char = 0x1B;
          x64_input_note_backend(runtime, backend);
          return 1;
        }
        if (efi_uc >= 0x20u && efi_uc <= 0x7Eu) {
          c = (char)efi_uc;
          if (translate_efi_char_to_active_layout(runtime, c, out_char)) {
            x64_input_note_backend(runtime, backend);
            return 1;
          }
        }
      }
      break;
    }
    case X64_INPUT_BACKEND_PS2:
      if (runtime->has_ps2 && ps2_poll_scancode(&sc)) {
        int was_extended = 0;
        if (!decode_prefixed_scancode(&runtime->ps2_extended_prefix, sc, &sc,
                                      &key_break)) {
          break;
        }
        was_extended = runtime->ps2_extended_prefix;
        runtime->ps2_extended_prefix = 0;
        if (sc == 0x2A || sc == 0x36) {
          runtime->shift_active = key_break ? 0 : 1;
          break;
        }
        if (sc == 0x1D) {
          runtime->ctrl_active = key_break ? 0 : 1;
          break;
        }
        if (!was_extended && sc == 0x38) {
          runtime->alt_active = key_break ? 0 : 1;
          break;
        }
        {
          int hk = handle_shell_hotkey(runtime, sc, was_extended, key_break,
                                       out_char);
          if (hk > 0) {
            x64_input_note_backend(runtime, backend);
            return 1;
          }
          if (hk < 0) break;
        }
        if (key_break) {
          break;
        }
        if (emit_force_quit_key(runtime, sc, was_extended, out_char)) {
          x64_input_note_backend(runtime, backend);
          return 1;
        }
        if (emit_tty_fallback_key(runtime, sc, was_extended, out_char)) {
          x64_input_note_backend(runtime, backend);
          return 1;
        }
        if (!was_extended && sc == 0x01u) {
          *out_char = 0x1B;
          x64_input_note_backend(runtime, backend);
          return 1;
        }
        if (was_extended && emit_arrow_escape(runtime, sc, out_char)) {
          x64_input_note_backend(runtime, backend);
          return 1;
        }
        if (sc == 0x1C) {
          *out_char = '\n';
          x64_input_note_backend(runtime, backend);
          return 1;
        }
        if (sc == 0x0E) {
          *out_char = '\b';
          x64_input_note_backend(runtime, backend);
          return 1;
        }
        c = scancode_to_ascii(runtime, sc, runtime->shift_active);
        if (c) {
          *out_char = c;
          x64_input_note_backend(runtime, backend);
          return 1;
        }
      }
      break;
    case X64_INPUT_BACKEND_HYPERV:
      if (runtime->has_hyperv) {
        struct vmbus_keyboard *hvkbd = vmbus_get_keyboard();
        if (!hvkbd) {
          defer_hyperv_backend(runtime);
          return 0;
        }
        {
          uint8_t hv_sc = 0;
          int hv_break = 0;
          int hv_extended = 0;
          int hv_ret =
              vmbus_keyboard_poll(hvkbd, &hv_sc, &hv_break, &hv_extended);
          if (hv_ret < 0) {
            defer_hyperv_backend(runtime);
            return 0;
          }
          if (hv_ret > 0) {
            if (hv_extended) {
              hv_sc = normalize_extended_scancode(hv_sc);
            }
            if (hv_sc == 0x2A || hv_sc == 0x36) {
              runtime->shift_active = hv_break ? 0 : 1;
              break;
            }
            if (hv_sc == 0x1D) {
              runtime->ctrl_active = hv_break ? 0 : 1;
              break;
            }
            if (!hv_extended && hv_sc == 0x38) {
              runtime->alt_active = hv_break ? 0 : 1;
              break;
            }
            {
              int hk = handle_shell_hotkey(runtime, hv_sc, hv_extended, hv_break,
                                           out_char);
              if (hk > 0) {
                x64_input_note_backend(runtime, backend);
                return 1;
              }
              if (hk < 0) break;
            }
            if (hv_break) {
              break;
            }
            if (emit_force_quit_key(runtime, hv_sc, hv_extended, out_char)) {
              x64_input_note_backend(runtime, backend);
              return 1;
            }
            if (emit_tty_fallback_key(runtime, hv_sc, hv_extended, out_char)) {
              x64_input_note_backend(runtime, backend);
              return 1;
            }
            if (!hv_extended && hv_sc == 0x01u) {
              *out_char = 0x1B;
              x64_input_note_backend(runtime, backend);
              return 1;
            }
            if (hv_extended && emit_arrow_escape(runtime, hv_sc, out_char)) {
              x64_input_note_backend(runtime, backend);
              return 1;
            }
            if (hv_sc == 0x1C) {
              *out_char = '\n';
              x64_input_note_backend(runtime, backend);
              return 1;
            }
            if (hv_sc == 0x0E) {
              *out_char = '\b';
              x64_input_note_backend(runtime, backend);
              return 1;
            }
            c = scancode_to_ascii(runtime, hv_sc, runtime->shift_active);
            if (c) {
              *out_char = c;
              x64_input_note_backend(runtime, backend);
              return 1;
            }
          }
        }
      }
      break;
    case X64_INPUT_BACKEND_USB:
      /* Etapa 3 — Slice 3D §14.1: the USB HID class driver pre-
       * translates HID usage IDs to ASCII (including '\n' for Enter
       * and '\b' for Backspace) before pushing to the keyboard ring
       * buffer, so the input runtime just forwards the char. The
       * pump in `SYSTEM_WORK_USB_POLL` keeps the ring populated
       * without blocking this poll. */
      if (runtime->has_usb && usb_hid_keyboard_poll(&c) == 1) {
        if (c == '\r') {
          c = '\n';
        }
        *out_char = c;
        x64_input_note_backend(runtime, backend);
        return 1;
      }
      break;
    case X64_INPUT_BACKEND_COM1:
      if (runtime->has_com1 && com1_poll_char(&c)) {
        if (c == '\r') {
          c = '\n';
        }
        *out_char = c;
        x64_input_note_backend(runtime, backend);
        return 1;
      }
      break;
    default:
      break;
    }
  }

  return 0;
}


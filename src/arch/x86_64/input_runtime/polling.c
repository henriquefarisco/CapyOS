#include "internal/input_runtime_internal.h"
#include "drivers/input/keyboard_csi.h"

static int emit_csi_tail(struct x64_input_runtime *runtime, const char *tail,
                         uint8_t len, char *out_char) {
  if (!runtime || !tail || !out_char || len == 0u ||
      len > sizeof(runtime->escape_seq)) {
    return 0;
  }
  for (uint8_t i = 0u; i < len; ++i) runtime->escape_seq[i] = tail[i];
  runtime->escape_seq_len = len;
  runtime->escape_seq_pos = 0u;
  *out_char = 0x1B; /* ESC — first byte emitted immediately */
  return 1;
}

static int emit_extended_escape(struct x64_input_runtime *runtime, uint8_t sc,
                                char *out_char) {
  switch (sc) {
  case 0x48: return emit_csi_tail(runtime, "[A", 2u, out_char);  /* Up */
  case 0x50: return emit_csi_tail(runtime, "[B", 2u, out_char);  /* Down */
  case 0x4D: return emit_csi_tail(runtime, "[C", 2u, out_char);  /* Right */
  case 0x4B: return emit_csi_tail(runtime, "[D", 2u, out_char);  /* Left */
  case 0x47: return emit_csi_tail(runtime, "[H", 2u, out_char);  /* Home */
  case 0x4F: return emit_csi_tail(runtime, "[F", 2u, out_char);  /* End */
  case 0x52: return emit_csi_tail(runtime, "[2~", 3u, out_char); /* Insert */
  case 0x53: return emit_csi_tail(runtime, "[3~", 3u, out_char); /* Delete */
  case 0x49: return emit_csi_tail(runtime, "[5~", 3u, out_char); /* PgUp */
  case 0x51: return emit_csi_tail(runtime, "[6~", 3u, out_char); /* PgDn */
  default: return 0;
  }
}

/* Handle Super make/break tap vs Super/Alt/Ctrl shell shortcuts.
 * All hotkeys emit unambiguous ASCII CSI sequences ("ESC [ 9 <n> ~") so
 * bytes 0x80..0xFF remain 100% dedicated to accented characters. */
static int handle_shell_hotkey(struct x64_input_runtime *runtime, uint8_t sc,
                               int extended, int key_break, char *out_char) {
  if (!runtime || !out_char) return 0;
  if (extended && (sc == 0x5Bu || sc == 0x5Cu)) {
    if (key_break) {
      int emit = (runtime->super_active && !runtime->super_used) ? 1 : 0;
      runtime->super_active = 0;
      runtime->super_used = 0;
      if (emit) return emit_csi_tail(runtime, "[90~", 4u, out_char);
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
    return emit_csi_tail(runtime, "[93~", 4u, out_char); /* KEY_SEARCH */
  }
  if (!extended && sc == 0x0Fu && runtime->super_active) {
    runtime->super_used = 1;
    return emit_csi_tail(runtime, "[94~", 4u, out_char); /* KEY_WORKSPACES */
  }
  if (!extended && sc == 0x0Fu && runtime->alt_active && !runtime->ctrl_active) {
    return emit_csi_tail(runtime, "[95~", 4u, out_char); /* KEY_ALT_TAB */
  }
  if (!extended && sc == 0x3Eu && runtime->alt_active && !runtime->ctrl_active) {
    return emit_csi_tail(runtime, "[96~", 4u, out_char); /* KEY_CLOSE_WIN */
  }
  return 0;
}

static int emit_tty_fallback_key(struct x64_input_runtime *runtime,
                                 uint8_t sc, int extended, char *out_char) {
  if (!runtime || !out_char || extended || sc != 0x3Bu) return 0;
  if (!runtime->ctrl_active || !runtime->alt_active) return 0;
  return emit_csi_tail(runtime, "[91~", 4u, out_char); /* KEY_TTY_FALLBACK */
}

static int emit_force_quit_key(struct x64_input_runtime *runtime,
                               uint8_t sc, int extended, char *out_char) {
  if (!runtime || !out_char || extended || sc != 0x01u) return 0;
  if (!runtime->ctrl_active || !runtime->alt_active) return 0;
  return emit_csi_tail(runtime, "[92~", 4u, out_char); /* KEY_FORCE_QUIT */
}

static char translate_ctrl_combo(uint8_t sc) {
  const struct keyboard_layout *layout = &g_keyboard_layout_us;
  const char *name = keyboard_current_layout();
  if (name && name[0] == 'b' && name[1] == 'r') {
    layout = &g_keyboard_layout_br_abnt2;
  }
  if (sc >= 128u) return 0;
  char base_ch = layout->base[sc];
  if (base_ch >= 'a' && base_ch <= 'z') return (char)(base_ch - 'a' + 1);
  return 0;
}

static int handle_raw_scancode(struct x64_input_runtime *runtime, uint8_t sc,
                               int was_extended, int key_break,
                               char *out_char) {
  if (!was_extended && (sc == 0x2A || sc == 0x36)) {
    runtime->shift_active = key_break ? 0 : 1;
    return -1;
  }
  if (sc == 0x1D) {
    runtime->ctrl_active = key_break ? 0 : 1;
    return -1;
  }
  if (was_extended && sc == 0x38) {
    runtime->altgr_active = key_break ? 0 : 1;
    return -1;
  }
  if (!was_extended && sc == 0x38) {
    runtime->alt_active = key_break ? 0 : 1;
    return -1;
  }
  if (!was_extended && sc == 0x3A && !key_break) {
    runtime->capslock_active = !runtime->capslock_active;
    return -1;
  }
  {
    int hk = handle_shell_hotkey(runtime, sc, was_extended, key_break, out_char);
    if (hk != 0) return hk;
  }
  if (key_break) return -1;
  if (emit_force_quit_key(runtime, sc, was_extended, out_char)) return 1;
  if (emit_tty_fallback_key(runtime, sc, was_extended, out_char)) return 1;
  if (!was_extended && sc == 0x45u) {
    runtime->keypad_navigation ^= 1;
    return -1;
  }
  if (!was_extended && ((sc >= 0x3Bu && sc <= 0x44u) ||
                        sc == 0x57u || sc == 0x58u)) {
    if (runtime->ctrl_active || runtime->alt_active || runtime->altgr_active ||
        runtime->super_active || runtime->shift_active) return -1;
    unsigned index = sc >= 0x57u ? sc - 0x57u + 10u : sc - 0x3Bu;
    return emit_csi_tail(runtime, keyboard_function_tail(index), 4u, out_char);
  }
  if (was_extended && sc == 0x73u) { *out_char = '/'; return 1; }
  if (!was_extended && sc == 0x37u) { *out_char = '*'; return 1; }
  if (!was_extended && sc >= 0x47u && sc <= 0x53u) {
    if (sc != 0x4Au && sc != 0x4Eu &&
        (runtime->keypad_navigation != !!runtime->shift_active))
      return emit_extended_escape(runtime, sc, out_char) ? 1 : -1;
    *out_char = "789-456+1230."[sc - 0x47u];
    if (sc == 0x53u && keyboard_current_layout() && keyboard_current_layout()[0] == 'b')
      *out_char = ',';
    return 1;
  }
  if (!was_extended && sc == 0x01u) {
    *out_char = 0x1B;
    return 1;
  }
  if (was_extended && emit_extended_escape(runtime, sc, out_char)) return 1;
  if (sc == 0x1C) {
    *out_char = '\n';
    return 1;
  }
  if (sc == 0x0E) {
    *out_char = '\b';
    return 1;
  }
  if (runtime->ctrl_active && !runtime->alt_active && !runtime->altgr_active) {
    char ctrl = translate_ctrl_combo(sc);
    if (ctrl) {
      *out_char = ctrl;
      return 1;
    }
    return -1;
  }
  {
    char c = scancode_to_ascii_ex(runtime, sc, runtime->shift_active,
                                  runtime->altgr_active,
                                  runtime->capslock_active);
    if (c) {
      *out_char = c;
      return 1;
    }
  }
  return -1;
}

int x64_input_poll_char(struct x64_input_runtime *runtime, char *out_char) {
  char c = 0;
  uint8_t sc = 0;
  int key_break = 0;

  if (!runtime || !out_char) return 0;

  if (runtime->escape_seq_pos < runtime->escape_seq_len) {
    *out_char = runtime->escape_seq[runtime->escape_seq_pos++];
    if (runtime->escape_seq_pos >= runtime->escape_seq_len) {
      runtime->escape_seq_len = 0u;
      runtime->escape_seq_pos = 0u;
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
          uint8_t ext_sc = 0;
          if (efi_sc == 0x01u) ext_sc = 0x48u;
          else if (efi_sc == 0x02u) ext_sc = 0x50u;
          else if (efi_sc == 0x03u) ext_sc = 0x4Du;
          else if (efi_sc == 0x04u) ext_sc = 0x4Bu;
          else if (efi_sc == 0x05u) ext_sc = 0x47u;
          else if (efi_sc == 0x06u) ext_sc = 0x4Fu;
          else if (efi_sc == 0x07u) ext_sc = 0x52u;
          else if (efi_sc == 0x08u) ext_sc = 0x53u;
          else if (efi_sc == 0x09u) ext_sc = 0x49u;
          else if (efi_sc == 0x0Au) ext_sc = 0x51u;
          if (ext_sc && emit_extended_escape(runtime, ext_sc, out_char)) {
            x64_input_note_backend(runtime, backend);
            return 1;
          }
          if (efi_sc >= 0x0Bu && efi_sc <= 0x16u) {
            x64_input_note_backend(runtime, backend);
            return emit_csi_tail(runtime, keyboard_function_tail(efi_sc - 0x0Bu),
                                 4u, out_char);
          }
          if (efi_sc == 0x17u) {
            *out_char = 0x1B;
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
        /* Pause is E1 1D 45 E1 9D C5, not Ctrl + Num Lock. */
        if (runtime->pause_remaining) { --runtime->pause_remaining; break; }
        if (sc == 0xE1u) { runtime->pause_remaining = 5; break; }
        if (!decode_prefixed_scancode(&runtime->ps2_extended_prefix, sc, &sc,
                                      &key_break)) {
          break;
        }
        was_extended = runtime->ps2_extended_prefix;
        runtime->ps2_extended_prefix = 0;
        if (handle_raw_scancode(runtime, sc, was_extended, key_break,
                                out_char) > 0) {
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
            if (hv_extended) hv_sc = normalize_extended_scancode(hv_sc);
            if (handle_raw_scancode(runtime, hv_sc, hv_extended, hv_break,
                                    out_char) > 0) {
              x64_input_note_backend(runtime, backend);
              return 1;
            }
          }
        }
      }
      break;
    case X64_INPUT_BACKEND_USB:
      if (runtime->has_usb && usb_hid_keyboard_poll(&c) == 1) {
        if (c == '\r') c = '\n';
        *out_char = c;
        x64_input_note_backend(runtime, backend);
        return 1;
      }
      break;
    case X64_INPUT_BACKEND_COM1:
      if (runtime->has_com1 && com1_poll_char(&c)) {
        if (c == '\r') c = '\n';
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

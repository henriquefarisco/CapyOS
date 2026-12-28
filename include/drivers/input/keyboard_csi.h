#ifndef DRIVERS_INPUT_KEYBOARD_CSI_H
#define DRIVERS_INPUT_KEYBOARD_CSI_H

/* VT function key suffixes after ESC, indexed by F1..F12 minus one. */
static inline const char *keyboard_function_tail(unsigned index) {
  static const char tails[][5] = {
    "[11~", "[12~", "[13~", "[14~", "[15~", "[17~",
    "[18~", "[19~", "[20~", "[21~", "[23~", "[24~"
  };
  return index < 12u ? tails[index] : 0;
}

#endif

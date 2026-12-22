#ifndef KEYBOARD_LAYOUT_H
#define KEYBOARD_LAYOUT_H

#include <stdint.h>

/* Special key codes returned for non-printable keys.
 * Kept strictly >= 0x100 so single-byte CP850/Latin-1 accented characters
 * (0x80..0xFF, e.g. á=0xA0, é=0x82, ç=0x87, Ç=0x80) can never collide with
 * navigation, function, or shell shortcut keys. */
#define KEY_NONE         0x000
#define KEY_UP           0x100
#define KEY_DOWN         0x101
#define KEY_LEFT         0x102
#define KEY_RIGHT        0x103
#define KEY_HOME         0x104
#define KEY_END          0x105
#define KEY_PGUP         0x106
#define KEY_PGDN         0x107
#define KEY_INSERT       0x108
#define KEY_DELETE       0x109
#define KEY_F1           0x110
#define KEY_F2           0x111
#define KEY_F3           0x112
#define KEY_F4           0x113
#define KEY_F5           0x114
#define KEY_F6           0x115
#define KEY_F7           0x116
#define KEY_F8           0x117
#define KEY_F9           0x118
#define KEY_F10          0x119
#define KEY_F11          0x11A
#define KEY_F12          0x11B
#define KEY_SUPER        0x120
#define KEY_TTY_FALLBACK 0x121
#define KEY_FORCE_QUIT   0x122
#define KEY_SEARCH       0x123
#define KEY_WORKSPACES   0x124
#define KEY_ALT_TAB      0x125
#define KEY_CLOSE_WIN    0x126

struct keyboard_layout {
    const char *name;
    const char *description;
    const char base[128];
    const char shift[128];
    const char altgr[128];
    /* Bit 0: base mapping is dead (accent), Bit 1: shift mapping is dead
     * Bit 2: altgr mapping is dead */
    const uint8_t dead[128];
};

extern const struct keyboard_layout g_keyboard_layout_us;
extern const struct keyboard_layout g_keyboard_layout_br_abnt2;

#endif

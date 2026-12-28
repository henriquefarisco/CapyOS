/*
 * userland/bin/capygfx/toolbar_render.c — Anti-aliased vector rendering for
 * Navegador Capy chrome: macOS/Windows rounded tab strip, hairline URL pill
 * (focus ring ONLY when focused), circular hover icons, clickable HTTPS
 * padlock security popover, smart collapsible banner, and compact 40px bar.
 */
#include "toolbar_internal.h"
#ifdef CAPYOS_HAVE_BROWSER_FONT_BLOB
#include "browser_font.h"
#endif

extern const uint8_t font8x8_basic[128][8];

#define TB_STRIP_BG          0xFFCBD9DCu
#define TB_STRIP_BG_PRIV     0xFF121D28u
#define TB_TAB_HOVER         0xFFD3E1E4u
#define TB_TAB_HOVER_PRIV    0xFF1C2B3Au
#define TB_BG                0xFFD9E4E7u
#define TB_BG_PRIVATE        0xFF1A2836u
#define TB_DIVIDER           0xFFB9C9CEu
#define TB_DIVIDER_PRIV      0xFF2B3D4Fu
#define TB_TAB_SEP           0xFFA6B9BEu
#define TB_TAB_SEP_PRIV      0xFF283949u
#define TB_ACTIVE_TOP        0xFFFFFFFFu
#define TB_ACTIVE_TOP_PRIV   0xFF334A60u
#define TB_HOVER             0xFFC5D6DAu
#define TB_HOVER_PRIV        0xFF2A3E52u
#define TB_CLOSE_HOVER       0xFFB9CDD2u
#define TB_CLOSE_HOVER_PRIV  0xFF32485Eu
#define TB_BORDER            0xFFB6C9CDu
#define TB_ADDR_BORDER_PRIV  0xFF33495Eu
#define TB_BORDER_FOCUS      0xFF0F8A73u
#define TB_BUTTON            0xFFF8FAFCu
#define TB_BUTTON_DISABLED   0xFFD1D5DBu
#define TB_ADDRESS           0xFFEDF3F5u
#define TB_ADDRESS_FOCUS     0xFFFFFFFFu
#define TB_ADDRESS_PRIVATE   0xFF243648u
#define TB_TEXT              0xFF12232Bu
#define TB_TEXT_PRIVATE      0xFFE8F1F5u
#define TB_MUTED             0xFF566B75u
#define TB_MUTED_PRIV        0xFF94A8B8u
#define TB_DISABLED_ICON     0xFF94A7B0u
#define TB_DISABLED_ICON_PRIV 0xFF4B6070u
#define TB_SECURE            0xFF16805Au
#define TB_SECURE_PRIV       0xFF34D399u
#define TB_WARN              0xFFB45309u
#define TB_WARN_PRIV         0xFFFBBF24u
#define TB_ERROR             0xFFB42318u
#define TB_ERROR_PRIV        0xFFF87171u
#define TB_BANNER_OK_BG      0xFFD6F0E0u
#define TB_BANNER_OK_FG      0xFF115C38u
#define TB_BANNER_OK_ICON    0xFF179A5Au
#define TB_BANNER_WARN_BG    0xFFFEF3C7u
#define TB_BANNER_WARN_FG    0xFF92400Eu
#define TB_BANNER_ERR_BG     0xFFFEE2E2u
#define TB_BANNER_ERR_FG     0xFF991B1Bu
#define TB_SEL_LIGHT         0xFFBAE6FDu
#define TB_SEL_PRIV          0xFF1D4E6Bu
#define TB_STAR_ACTIVE       0xFFD97706u
#define TB_SHIELD_ACTIVE     0xFF0F8A73u

static void tb_pixel(uint32_t *px, uint32_t w, uint32_t h, int32_t x, int32_t y, uint32_t c) {
  if (px && x >= 0 && y >= 0 && (uint32_t)x < w && (uint32_t)y < h)
    px[(size_t)(uint32_t)y * w + (uint32_t)x] = c;
}

static void tb_blend(uint32_t *px, uint32_t w, uint32_t h, int32_t x, int32_t y, uint32_t c, uint32_t a) {
  uint32_t d, inv, rb, g;
  if (!px || a == 0u || x < 0 || y < 0 || (uint32_t)x >= w || (uint32_t)y >= h) return;
  if (a >= 255u) { px[(size_t)(uint32_t)y * w + (uint32_t)x] = 0xFF000000u | (c & 0x00FFFFFFu); return; }
  d = px[(size_t)(uint32_t)y * w + (uint32_t)x];
  inv = 256u - a;
  rb = (((d & 0x00FF00FFu) * inv + (c & 0x00FF00FFu) * a) >> 8) & 0x00FF00FFu;
  g = ((((d >> 8) & 0xFFu) * inv + ((c >> 8) & 0xFFu) * a) >> 8) & 0xFFu;
  px[(size_t)(uint32_t)y * w + (uint32_t)x] = 0xFF000000u | rb | (g << 8);
}

static void tb_fill(uint32_t *px, uint32_t w, uint32_t h,
                    const struct capygfx_toolbar_rect *r, uint32_t c) {
  uint32_t y, x;
  if (!r) return;
  for (y = 0u; y < r->height && r->y + y < h; ++y)
    for (x = 0u; x < r->width && r->x + x < w; ++x)
      px[(size_t)(r->y + y) * w + r->x + x] = c;
}

static int tb_in_rrect(int32_t x, int32_t y, int32_t w, int32_t h, int32_t r) {
  int32_t dx = 0, dy = 0;
  if (r <= 0) return 1;
  if (x < r) dx = r - x;
  else if (x >= w - r) dx = x - (w - r - 1);
  if (y < r) dy = r - y;
  else if (y >= h - r) dy = y - (h - r - 1);
  return (dx == 0 || dy == 0) ? 1 : (dx * dx + dy * dy <= r * r);
}

static int tb_in_rrect_q4(int32_t x4, int32_t y4, int32_t w4, int32_t h4, int32_t r4) {
  int32_t dx = 0, dy = 0;
  if (r4 <= 0) return (x4 >= 0 && y4 >= 0 && x4 < w4 && y4 < h4);
  if (x4 < r4) dx = r4 - x4;
  else if (x4 > w4 - 1 - r4) dx = x4 - (w4 - 1 - r4);
  if (y4 < r4) dy = r4 - y4;
  else if (y4 > h4 - 1 - r4) dy = y4 - (h4 - 1 - r4);
  return (dx == 0 || dy == 0) ? 1 : (dx * dx + dy * dy <= r4 * r4);
}

static void tb_fill_round(uint32_t *px, uint32_t w, uint32_t h,
                          const struct capygfx_toolbar_rect *rc, uint32_t rad,
                          uint32_t fill, uint32_t border, int border_px) {
  int32_t x, y, rw, rh, r, r4, b4, w4, h4;
  if (!rc || rc->width == 0u || rc->height == 0u) return;
  rw = (int32_t)rc->width; rh = (int32_t)rc->height; r = (int32_t)rad;
  if (r > rw / 2) r = rw / 2;
  if (r > rh / 2) r = rh / 2;
  r4 = r * 4; b4 = border_px * 4; w4 = rw * 4; h4 = rh * 4;
  for (y = 0; y < rh; ++y) {
    for (x = 0; x < rw; ++x) {
      int in_corner = ((x <= r || x >= rw - r - 1) && (y <= r || y >= rh - r - 1));
      if (!in_corner) {
        int is_bd = (border_px > 0 && (x < border_px || y < border_px ||
                                       x >= rw - border_px || y >= rh - border_px));
        tb_pixel(px, w, h, (int32_t)rc->x + x, (int32_t)rc->y + y, is_bd ? border : fill);
      } else {
        int32_t cov_o = 0, cov_i = 0;
        for (int32_t sy = 0; sy < 4; ++sy) {
          for (int32_t sx = 0; sx < 4; ++sx) {
            int32_t qx = x * 4 + sx, qy = y * 4 + sy;
            if (tb_in_rrect_q4(qx, qy, w4, h4, r4)) {
              cov_o++;
              if (border_px <= 0 || tb_in_rrect_q4(qx - b4, qy - b4, w4 - 2 * b4, h4 - 2 * b4,
                                                   r4 > b4 ? r4 - b4 : 0))
                cov_i++;
            }
          }
        }
        if (cov_o == 0) continue;
        if (border_px > 0) {
          if (cov_o == 16 && cov_i == 16)
            tb_pixel(px, w, h, (int32_t)rc->x + x, (int32_t)rc->y + y, fill);
          else if (cov_o == 16 && cov_i == 0)
            tb_pixel(px, w, h, (int32_t)rc->x + x, (int32_t)rc->y + y, border);
          else {
            tb_blend(px, w, h, (int32_t)rc->x + x, (int32_t)rc->y + y, border, (uint32_t)(cov_o * 255 / 16));
            if (cov_i > 0)
              tb_blend(px, w, h, (int32_t)rc->x + x, (int32_t)rc->y + y, fill, (uint32_t)(cov_i * 255 / 16));
          }
        } else {
          tb_blend(px, w, h, (int32_t)rc->x + x, (int32_t)rc->y + y, fill, (uint32_t)(cov_o * 255 / 16));
        }
      }
    }
  }
}

static void tb_fill_top_round(uint32_t *px, uint32_t w, uint32_t h,
                              const struct capygfx_toolbar_rect *rc, uint32_t rad,
                              uint32_t fill, uint32_t border, uint32_t top_hi, uint32_t top_hi_a) {
  int32_t x, y, rw, rh, r, r4, w4;
  if (!rc || rc->width == 0u || rc->height == 0u) return;
  rw = (int32_t)rc->width; rh = (int32_t)rc->height; r = (int32_t)rad;
  if (r > rw / 2) r = rw / 2;
  if (r > rh) r = rh;
  r4 = r * 4; w4 = rw * 4;
  for (y = 0; y < rh; ++y) {
    for (x = 0; x < rw; ++x) {
      int in_tc = (y <= r && (x <= r || x >= rw - r - 1));
      if (!in_tc) {
        uint32_t c = (border && (x == 0 || y == 0 || x == rw - 1)) ? border : fill;
        tb_pixel(px, w, h, (int32_t)rc->x + x, (int32_t)rc->y + y, c);
        if (top_hi_a && y == 1 && x >= r && x < rw - r)
          tb_blend(px, w, h, (int32_t)rc->x + x, (int32_t)rc->y + y, top_hi, top_hi_a);
      } else {
        int32_t cov_o = 0, cov_i = 0;
        for (int32_t sy = 0; sy < 4; ++sy) {
          for (int32_t sx = 0; sx < 4; ++sx) {
            int32_t qx = x * 4 + sx, qy = y * 4 + sy;
            int32_t dx = (qx < r4) ? (r4 - qx) : ((qx > w4 - 1 - r4) ? (qx - (w4 - 1 - r4)) : 0);
            int32_t dy = (qy < r4) ? (r4 - qy) : 0;
            if (dx == 0 || dy == 0 || dx * dx + dy * dy <= r4 * r4) {
              cov_o++;
              if (!border || (qx >= 4 && qx < w4 - 4 && qy >= 4 &&
                              (dx == 0 || dy == 0 || dx * dx + dy * dy <= (r4 - 4) * (r4 - 4))))
                cov_i++;
            }
          }
        }
        if (cov_o == 0) continue;
        if (border) {
          tb_blend(px, w, h, (int32_t)rc->x + x, (int32_t)rc->y + y, border, (uint32_t)(cov_o * 255 / 16));
          if (cov_i > 0)
            tb_blend(px, w, h, (int32_t)rc->x + x, (int32_t)rc->y + y, fill, (uint32_t)(cov_i * 255 / 16));
        } else {
          tb_blend(px, w, h, (int32_t)rc->x + x, (int32_t)rc->y + y, fill, (uint32_t)(cov_o * 255 / 16));
        }
      }
    }
  }
}

static void tb_border(uint32_t *px, uint32_t w, uint32_t h,
                      const struct capygfx_toolbar_rect *r, uint32_t c) {
  uint32_t x, y;
  if (!r || !r->width || !r->height) return;
  for (x = 0u; x < r->width; ++x) {
    tb_pixel(px, w, h, (int32_t)(r->x + x), (int32_t)r->y, c);
    tb_pixel(px, w, h, (int32_t)(r->x + x), (int32_t)(r->y + r->height - 1u), c);
  }
  for (y = 0u; y < r->height; ++y) {
    tb_pixel(px, w, h, (int32_t)r->x, (int32_t)(r->y + y), c);
    tb_pixel(px, w, h, (int32_t)(r->x + r->width - 1u), (int32_t)(r->y + y), c);
  }
}

static int tb_use_aa_font(void) {
#ifdef CAPYOS_HAVE_BROWSER_FONT_BLOB
  return browser_font_available();
#else
  return 0;
#endif
}

static uint32_t tb_text_measure_n(const char *s, size_t len, uint32_t fs, int bold) {
  if (!s || len == 0u) return 0u;
#ifdef CAPYOS_HAVE_BROWSER_FONT_BLOB
  if (browser_font_available()) return browser_font_measure(s, len, fs, bold);
#else
  (void)fs; (void)bold;
#endif
  return (uint32_t)(len * CAPYGFX_TOOLBAR_GLYPH_W);
}

static size_t tb_utf8_step(const char *s, size_t len, size_t pos) {
  if (pos >= len) return len;
  pos++;
  while (pos < len && (((unsigned char)s[pos]) & 0xC0u) == 0x80u) pos++;
  return pos;
}

static void tb_text_box(uint32_t *px, uint32_t w, uint32_t h,
                        int32_t x, int32_t box_y, int32_t box_h, int32_t max_x,
                        const char *s, size_t len, uint32_t fs, int bold, uint32_t c) {
  size_t i = 0u;
  int32_t ty;
  if (!s || len == 0u || max_x <= x || box_h <= 0) return;
#ifdef CAPYOS_HAVE_BROWSER_FONT_BLOB
  if (browser_font_available()) {
    int32_t lh = (int32_t)browser_font_line_height(fs);
    int32_t cy0 = box_y < 0 ? 0 : box_y;
    int32_t cy1 = box_y + box_h;
    if (cy1 > (int32_t)h) cy1 = (int32_t)h;
    ty = box_y + (box_h - lh) / 2;
    (void)browser_font_draw_clipped(px, w, h, x, ty, x, cy0, max_x, cy1,
                                    s, len, fs, bold, c, 255u, 0);
    return;
  }
#else
  (void)fs; (void)bold;
#endif
  ty = box_y + (box_h - 8) / 2;
  while (s[i] && i < len) {
    const uint8_t *g = font8x8_basic[(unsigned char)s[i] & 0x7fu];
    int32_t gx = x + (int32_t)(i * 8u);
    if (gx + 8 > max_x) break;
    for (uint32_t gy = 0u; gy < 8u; ++gy)
      for (uint32_t rx = 0u; rx < 8u; ++rx)
        if (g[gy] & (uint8_t)(0x80u >> rx))
          tb_pixel(px, w, h, gx + (int32_t)rx, ty + (int32_t)gy, c);
    i++;
  }
}

static void tb_text_ellipsis(uint32_t *px, uint32_t w, uint32_t h,
                             int32_t x, int32_t box_y, int32_t box_h, int32_t max_x,
                             const char *s, uint32_t fs, int bold, uint32_t c) {
  size_t len = 0u, fit = 0u, pos = 0u;
  uint32_t avail, ell_w;
  char buf[196];
  if (!s || max_x <= x) return;
  avail = (uint32_t)(max_x - x);
  while (s[len] && len < sizeof(buf) - 4u) len++;
  if (tb_text_measure_n(s, len, fs, bold) <= avail) {
    tb_text_box(px, w, h, x, box_y, box_h, max_x, s, len, fs, bold, c);
    return;
  }
  ell_w = tb_text_measure_n("...", 3u, fs, bold);
  if (ell_w >= avail) return;
  while (pos < len) {
    size_t next = tb_utf8_step(s, len, pos);
    if (tb_text_measure_n(s, next, fs, bold) + ell_w > avail) break;
    fit = next;
    pos = next;
  }
  for (pos = 0u; pos < fit; ++pos) buf[pos] = s[pos];
  buf[fit] = '.'; buf[fit + 1u] = '.'; buf[fit + 2u] = '.'; buf[fit + 3u] = '\0';
  tb_text_box(px, w, h, x, box_y, box_h, max_x, buf, fit + 3u, fs, bold, c);
}

static size_t tb_url_start_aa(const struct capygfx_toolbar *tb, uint32_t avail_w) {
  size_t start = 0u;
  if (!tb || !tb->address_focused || avail_w <= 8u) return 0u;
  while (start < tb->cursor && start < tb->address_len &&
         tb_text_measure_n(tb->address + start, tb->cursor - start, 12u, 0) > avail_w - 4u) {
    start = tb_utf8_step(tb->address, tb->address_len, start);
  }
  return start;
}

static void tb_text_clip(uint32_t *px, uint32_t w, uint32_t h,
                         int32_t x, int32_t y, int32_t max_x,
                         const char *s, size_t max_chars, uint32_t fs, uint32_t c) {
  size_t len = 0u;
  if (!s) return;
  while (s[len] && len < max_chars) len++;
  tb_text_box(px, w, h, x, y, 8, max_x, s, len, fs, 0, c);
}

static void tb_draw_arrow(uint32_t *px, uint32_t w, uint32_t h, int32_t cx, int32_t cy, int dir, uint32_t c) {
  for (int32_t i = -5; i <= 5; ++i) { tb_pixel(px, w, h, cx + i, cy, c); tb_pixel(px, w, h, cx + i, cy + 1, c); }
  for (int32_t i = 1; i <= 4; ++i) {
    int32_t ax = (dir < 0) ? (cx - 5 + i) : (cx + 5 - i);
    tb_pixel(px, w, h, ax, cy - i, c); tb_pixel(px, w, h, ax, cy - i + 1, c);
    tb_pixel(px, w, h, ax, cy + i, c); tb_pixel(px, w, h, ax, cy + i + 1, c);
  }
}

static void tb_draw_reload(uint32_t *px, uint32_t w, uint32_t h, int32_t cx, int32_t cy, uint32_t c) {
  for (int32_t y = -5; y <= 5; ++y)
    for (int32_t x = -5; x <= 5; ++x)
      if (x * x + y * y >= 16 && x * x + y * y <= 29 && !(x > 1 && y < 0))
        tb_pixel(px, w, h, cx + x, cy + y, c);
  for (int32_t x = 1; x <= 4; ++x) tb_pixel(px, w, h, cx + x, cy - 3, c);
  tb_pixel(px, w, h, cx + 2, cy - 5, c); tb_pixel(px, w, h, cx + 3, cy - 4, c);
}

static void tb_draw_padlock(uint32_t *px, uint32_t w, uint32_t h, int32_t x, int32_t y,
                            uint32_t c, uint32_t hole_c, int secure) {
  int32_t i, j;
  if (secure) {
    for (i = 2; i <= 6; ++i) tb_pixel(px, w, h, x + i, y, c);
    for (j = 1; j <= 4; ++j) { tb_pixel(px, w, h, x + 2, y + j, c); tb_pixel(px, w, h, x + 6, y + j, c); }
    for (j = 4; j <= 10; ++j) for (i = 0; i <= 8; ++i) tb_pixel(px, w, h, x + i, y + j, c);
    tb_pixel(px, w, h, x + 4, y + 7, hole_c);
  } else {
    for (i = 0; i <= 4; ++i) tb_pixel(px, w, h, x + i, y, c);
    for (j = 1; j <= 4; ++j) tb_pixel(px, w, h, x, y + j, c);
    for (j = 4; j <= 10; ++j) { tb_pixel(px, w, h, x, y + j, c); tb_pixel(px, w, h, x + 8, y + j, c); }
    for (i = 0; i <= 8; ++i) { tb_pixel(px, w, h, x + i, y + 4, c); tb_pixel(px, w, h, x + i, y + 10, c); }
    tb_pixel(px, w, h, x + 4, y + 7, c);
  }
}

static void tb_draw_star(uint32_t *px, uint32_t w, uint32_t h, int32_t cx, int32_t cy, uint32_t c, int filled) {
  static const int8_t pts[10][2] = {{0,-6},{2,-2},{6,-2},{3,1},{4,6},{0,3},{-4,6},{-3,1},{-6,-2},{-2,-2}};
  if (filled) {
    for (int32_t y = -5; y <= 5; ++y)
      for (int32_t x = -5; x <= 5; ++x)
        if (x * x + y * y <= 14 || (y == -1 && x >= -5 && x <= 5)) tb_pixel(px, w, h, cx + x, cy + y, c);
  } else {
    for (int i = 0; i < 10; ++i) {
      int j = (i + 1) % 10;
      for (int s = 0; s <= 6; ++s)
        tb_pixel(px, w, h, cx + pts[i][0] + ((pts[j][0] - pts[i][0]) * s) / 6,
                 cy + pts[i][1] + ((pts[j][1] - pts[i][1]) * s) / 6, c);
    }
  }
}

static void tb_draw_shield(uint32_t *px, uint32_t w, uint32_t h, int32_t cx, int32_t cy, uint32_t c) {
  for (int32_t y = -5; y <= 5; ++y) {
    int32_t hw = (y <= 1) ? 4 : (5 - y);
    for (int32_t x = -hw; x <= hw; ++x)
      if (y == -5 || x == -hw || x == hw || y == 5) tb_pixel(px, w, h, cx + x, cy + y, c);
  }
  tb_pixel(px, w, h, cx - 2, cy, c); tb_pixel(px, w, h, cx - 1, cy + 1, c);
  tb_pixel(px, w, h, cx, cy, c); tb_pixel(px, w, h, cx + 1, cy - 1, c); tb_pixel(px, w, h, cx + 2, cy - 2, c);
}

static void tb_draw_download(uint32_t *px, uint32_t w, uint32_t h, int32_t cx, int32_t cy, uint32_t c) {
  for (int32_t i = -5; i <= 2; ++i) { tb_pixel(px, w, h, cx, cy + i, c); tb_pixel(px, w, h, cx + 1, cy + i, c); }
  for (int32_t i = 1; i <= 3; ++i) { tb_pixel(px, w, h, cx - i, cy + 2 - i, c); tb_pixel(px, w, h, cx + 1 + i, cy + 2 - i, c); }
  for (int32_t i = -5; i <= 5; ++i) { tb_pixel(px, w, h, cx + i, cy + 5, c); tb_pixel(px, w, h, cx + i, cy + 6, c); }
}

static void tb_draw_kebab(uint32_t *px, uint32_t w, uint32_t h, int32_t cx, int32_t cy, uint32_t c) {
  for (int32_t dy = -4; dy <= 4; dy += 4) {
    tb_pixel(px, w, h, cx, cy + dy, c); tb_pixel(px, w, h, cx + 1, cy + dy, c);
    tb_pixel(px, w, h, cx, cy + dy + 1, c); tb_pixel(px, w, h, cx + 1, cy + dy + 1, c);
  }
}

static void tb_draw_plus(uint32_t *px, uint32_t w, uint32_t h, int32_t cx, int32_t cy, uint32_t c) {
  for (int32_t i = -4; i <= 4; ++i) { tb_pixel(px, w, h, cx + i, cy, c); tb_pixel(px, w, h, cx, cy + i, c); }
}

static void tb_draw_x(uint32_t *px, uint32_t w, uint32_t h, int32_t cx, int32_t cy, uint32_t c) {
  for (int32_t i = -3; i <= 3; ++i) { tb_pixel(px, w, h, cx + i, cy + i, c); tb_pixel(px, w, h, cx + i, cy - i, c); }
}

static void tb_draw_check_badge(uint32_t *px, uint32_t w, uint32_t h, int32_t cx, int32_t cy, uint32_t bg) {
  for (int32_t y = -5; y <= 5; ++y)
    for (int32_t x = -5; x <= 5; ++x)
      if (x * x + y * y <= 26) tb_pixel(px, w, h, cx + x, cy + y, bg);
  tb_pixel(px, w, h, cx - 2, cy, 0xFFFFFFFFu); tb_pixel(px, w, h, cx - 1, cy + 1, 0xFFFFFFFFu);
  tb_pixel(px, w, h, cx, cy, 0xFFFFFFFFu); tb_pixel(px, w, h, cx + 1, cy - 1, 0xFFFFFFFFu);
  tb_pixel(px, w, h, cx + 2, cy - 2, 0xFFFFFFFFu);
}

static void tb_status_text(const struct capygfx_toolbar *toolbar, char *out, size_t cap) {
  const char *name = toolbar->detail[0] ? toolbar->detail : browser_navigation_state_name(toolbar->navigation_state);
  size_t pos = 0u, count = 0u;
  char digits[12];
  unsigned int status;
  while (name[pos] && pos + 1u < cap) { out[pos] = name[pos]; pos++; }
  if (toolbar->http_status > 0 && pos + 10u < cap) {
    static const char sfx[] = " (HTTP ";
    for (size_t i = 0u; sfx[i] && pos + 1u < cap; ++i) out[pos++] = sfx[i];
    status = (unsigned int)toolbar->http_status;
    do { digits[count++] = (char)('0' + status % 10u); status /= 10u; } while (status && count < sizeof(digits));
    while (count > 0u && pos + 1u < cap) out[pos++] = digits[--count];
    if (pos + 1u < cap) out[pos++] = ')';
  }
  if (cap > 0u) out[pos < cap ? pos : cap - 1u] = '\0';
}

static void tb_fmt_u32(char *dst, size_t cap, const char *pfx, uint32_t v) {
  char num[16];
  size_t p = 0u, n = 0u;
  while (pfx && pfx[p] && p + 1u < cap) { dst[p] = pfx[p]; p++; }
  do { num[n++] = (char)('0' + (v % 10u)); v /= 10u; } while (v && n < sizeof(num));
  while (n > 0u && p + 1u < cap) dst[p++] = num[--n];
  if (cap) dst[p < cap ? p : cap - 1u] = '\0';
}

static void tb_draw_popover(const struct capygfx_toolbar *tb, const struct capygfx_toolbar_layout *lo,
                            uint32_t *px, uint32_t w, uint32_t h) {
  struct capygfx_toolbar_rect pop, btn, sh;
  int https = tb_is_https_url(tb), priv = tb->private_mode;
  uint32_t pop_bg = priv ? 0xFF1E2F3Fu : 0xFFFFFFFFu;
  uint32_t pop_bd = priv ? TB_ADDR_BORDER_PRIV : TB_BORDER;
  uint32_t btn_bg = priv ? 0xFF283D50u : 0xFFEDF3F5u;
  uint32_t fg = priv ? TB_TEXT_PRIVATE : TB_TEXT;
  uint32_t muted = priv ? TB_MUTED_PRIV : TB_MUTED;
  uint32_t status_c = https ? (priv ? TB_SECURE_PRIV : TB_SECURE) : (priv ? TB_WARN_PRIV : TB_WARN);
  char line[64];
  tb_popover_rect(lo, w, h, &pop, &btn);
  if (pop.height < 64u) return;
  sh = tb_make_rect(pop.x + 2u, pop.y + 3u, pop.width, pop.height, w, h);
  for (uint32_t sy = 0u; sy < sh.height && sh.y + sy < h; ++sy)
    for (uint32_t sx = 0u; sx < sh.width && sh.x + sx < w; ++sx)
      if (tb_in_rrect((int32_t)sx, (int32_t)sy, (int32_t)sh.width, (int32_t)sh.height, 10))
        tb_blend(px, w, h, (int32_t)(sh.x + sx), (int32_t)(sh.y + sy), 0x000F172Au, priv ? 84u : 42u);
  tb_fill_round(px, w, h, &pop, 10u, pop_bg, pop_bd, 1);
  tb_text_ellipsis(px, w, h, (int32_t)pop.x + 14, (int32_t)pop.y + 10, 20,
                   (int32_t)(pop.x + pop.width - 12u),
                   https ? "Conexão HTTPS segura" : "Conexão HTTP (não segura)",
                   12u, 1, status_c);
  tb_fmt_u32(line, sizeof(line), "Rastreadores bloqueados: ", tb->trackers_blocked);
  tb_text_ellipsis(px, w, h, (int32_t)pop.x + 14, (int32_t)pop.y + 34, 18,
                   (int32_t)(pop.x + pop.width - 12u), line, 12u, 0, fg);
  tb_fmt_u32(line, sizeof(line), "Bloqueios CSP: ", tb->csp_blocked);
  tb_text_ellipsis(px, w, h, (int32_t)pop.x + 14, (int32_t)pop.y + 52, 18,
                   (int32_t)(pop.x + pop.width - 12u), line, 12u, 0, fg);
  tb_fmt_u32(line, sizeof(line), "Status HTTP: ", tb->http_status > 0 ? (uint32_t)tb->http_status : 0u);
  tb_text_ellipsis(px, w, h, (int32_t)pop.x + 14, (int32_t)pop.y + 70, 18,
                   (int32_t)(pop.x + pop.width - 12u), line, 12u, 0, muted);
  if (btn.height > 0u) {
    static const char btn_lbl[] = "Ver capy://security";
    uint32_t blw = tb_text_measure_n(btn_lbl, sizeof(btn_lbl) - 1u, 11u, 1);
    int32_t bx = (int32_t)btn.x + ((int32_t)btn.width > (int32_t)blw ? ((int32_t)btn.width - (int32_t)blw) / 2 : 6);
    tb_fill_round(px, w, h, &btn, 6u, btn_bg, pop_bd, 1);
    tb_text_box(px, w, h, bx, (int32_t)btn.y, (int32_t)btn.height,
                (int32_t)(btn.x + btn.width - 6u), btn_lbl, sizeof(btn_lbl) - 1u, 11u, 1, fg);
  }
}

static void tb_draw_compact(const struct capygfx_toolbar *tb, const struct capygfx_toolbar_layout *lo,
                            uint32_t *px, uint32_t w, uint32_t h) {
  struct capygfx_toolbar_rect whole = tb_make_rect(0u, 0u, w, lo->toolbar_height, w, h);
  char st[CAPYGFX_TOOLBAR_DETAIL_MAX + 16u];
  size_t start = tb_visible_start(tb, lo), cols, shown;
  uint32_t scol;
  tb_fill(px, w, h, &whole, TB_BG);
  tb_fill(px, w, h, &lo->back, tb->can_back ? TB_BUTTON : TB_BUTTON_DISABLED);
  tb_fill(px, w, h, &lo->forward, tb->can_forward ? TB_BUTTON : TB_BUTTON_DISABLED);
  tb_fill(px, w, h, &lo->reload, TB_BUTTON);
  tb_fill(px, w, h, &lo->go, TB_BUTTON);
  tb_fill(px, w, h, &lo->address, tb->address_focused ? TB_ADDRESS_FOCUS : TB_ADDRESS);
  tb_border(px, w, h, &lo->back, TB_BORDER); tb_border(px, w, h, &lo->forward, TB_BORDER);
  tb_border(px, w, h, &lo->reload, TB_BORDER); tb_border(px, w, h, &lo->address, TB_BORDER);
  tb_border(px, w, h, &lo->go, TB_BORDER);
  if (lo->back.width >= 12u) tb_text_clip(px, w, h, (int32_t)lo->back.x + 8, (int32_t)lo->back.y + 6, (int32_t)w, "<", 1u, 12u, TB_TEXT);
  if (lo->forward.width >= 12u) tb_text_clip(px, w, h, (int32_t)lo->forward.x + 8, (int32_t)lo->forward.y + 6, (int32_t)w, ">", 1u, 12u, TB_TEXT);
  if (lo->reload.width >= 12u) tb_text_clip(px, w, h, (int32_t)lo->reload.x + 8, (int32_t)lo->reload.y + 6, (int32_t)w, "R", 1u, 12u, TB_TEXT);
  if (lo->go.width >= 20u) tb_text_clip(px, w, h, (int32_t)lo->go.x + 7, (int32_t)lo->go.y + 6, (int32_t)w, "Go", 2u, 12u, TB_TEXT);
  cols = lo->address.width > 8u ? (lo->address.width - 8u) / CAPYGFX_TOOLBAR_GLYPH_W : 0u;
  shown = tb->address_len > start ? tb->address_len - start : 0u;
  if (shown > cols) shown = cols;
  if (shown > 0u)
    tb_text_clip(px, w, h, (int32_t)lo->address.x + 4, (int32_t)lo->address.y + 6,
                 (int32_t)(lo->address.x + lo->address.width - 2u), tb->address + start, shown, 12u, TB_TEXT);
  if (tb->address_focused && !tb->select_all && cols > 0u && lo->address.height >= 8u &&
      tb->cursor >= start && tb->cursor - start <= cols) {
    int32_t cx = (int32_t)lo->address.x + 4 + (int32_t)((tb->cursor - start) * 8u);
    for (int32_t cy = (int32_t)lo->address.y + 4; cy < (int32_t)(lo->address.y + lo->address.height - 3u); ++cy)
      tb_pixel(px, w, h, cx, cy, TB_TEXT);
  }
  tb_status_text(tb, st, sizeof(st));
  scol = tb_state_is_error(tb->navigation_state) ? TB_ERROR :
         ((tb->navigation_state == BROWSER_NAVIGATION_READY && tb_is_https_url(tb)) ? TB_SECURE : TB_MUTED);
  if (lo->status.width > 8u)
    tb_text_clip(px, w, h, (int32_t)lo->status.x + 2, (int32_t)lo->status.y + 3,
                 (int32_t)(lo->status.x + lo->status.width), st, lo->status.width / 8u, 12u, scol);
}

int capygfx_toolbar_draw(const struct capygfx_toolbar *toolbar, uint32_t *pixels,
                         uint32_t width, uint32_t height) {
  struct capygfx_toolbar_layout lo;
  size_t start, cols, shown, i;
  char st[CAPYGFX_TOOLBAR_DETAIL_MAX + 16u];
  uint32_t bg, strip_bg, fg, muted_c, dis_c, div_c, sep_c, hov_c, close_hov;
  uint32_t addr_bg, addr_bd, lock_col, sec_c, err_c, sel_c, top_hi, top_hi_a;
  uint32_t act_x0 = 0u, act_x1 = 0u;
  struct capygfx_toolbar_rect row0, row1, row2;
  int priv;
  if (!toolbar || !pixels || width == 0u || height == 0u) return -1;
  priv = toolbar->private_mode;
  capygfx_toolbar_compute_layout_ex(toolbar, width, height, &lo);
  if (!lo.desktop_mode) { tb_draw_compact(toolbar, &lo, pixels, width, height); return 0; }

  strip_bg = priv ? TB_STRIP_BG_PRIV : TB_STRIP_BG;
  bg = priv ? TB_BG_PRIVATE : TB_BG;
  fg = priv ? TB_TEXT_PRIVATE : TB_TEXT;
  muted_c = priv ? TB_MUTED_PRIV : TB_MUTED;
  dis_c = priv ? TB_DISABLED_ICON_PRIV : TB_DISABLED_ICON;
  div_c = priv ? TB_DIVIDER_PRIV : TB_DIVIDER;
  sep_c = priv ? TB_TAB_SEP_PRIV : TB_TAB_SEP;
  hov_c = priv ? TB_HOVER_PRIV : TB_HOVER;
  close_hov = priv ? TB_CLOSE_HOVER_PRIV : TB_CLOSE_HOVER;
  sec_c = priv ? TB_SECURE_PRIV : TB_SECURE;
  err_c = priv ? TB_ERROR_PRIV : TB_ERROR;
  sel_c = priv ? TB_SEL_PRIV : TB_SEL_LIGHT;
  top_hi = priv ? TB_ACTIVE_TOP_PRIV : TB_ACTIVE_TOP;
  top_hi_a = priv ? 255u : 136u;
  addr_bg = priv ? TB_ADDRESS_PRIVATE : (toolbar->address_focused ? TB_ADDRESS_FOCUS : TB_ADDRESS);
  addr_bd = toolbar->address_focused ? TB_BORDER_FOCUS : (priv ? TB_ADDR_BORDER_PRIV : TB_BORDER);
  lock_col = tb_state_is_error(toolbar->navigation_state) ? err_c : (tb_is_https_url(toolbar) ? sec_c : muted_c);

  /* Row 0: macOS/Windows rounded tab strip + merged active tab plane. */
  row0 = tb_make_rect(0u, 0u, width, CAPYGFX_TOOLBAR_TAB_HEIGHT, width, height);
  tb_fill(pixels, width, height, &row0, strip_bg);
  for (i = 0u; i < lo.tab_count_layout && i < CAPYGFX_MAX_TABS; ++i) {
    const struct capygfx_toolbar_rect *tr = &lo.tab_rects[i];
    int active = (i == toolbar->active_tab);
    int hovered = ((int)i == toolbar->hovered_tab);
    int close_h = ((int)i == toolbar->hovered_tab_close);
    uint32_t tfill = active ? bg : (hovered ? (priv ? TB_TAB_HOVER_PRIV : TB_TAB_HOVER) : strip_bg);
    uint32_t dot_c = toolbar->tabs[i].has_error ? err_c : (toolbar->tabs[i].is_secure ? sec_c : muted_c);
    struct capygfx_toolbar_rect fav = tb_make_rect(tr->x + 10u, tr->y + (tr->height > 8u ? (tr->height - 8u) / 2u : 0u), 8u, 8u, width, height);
    const char *ttitle = toolbar->tabs[i].title[0] ? toolbar->tabs[i].title : "Nova guia";
    int32_t tmax_x = (int32_t)(tr->x + tr->width - (lo.tab_close_rects[i].width ? 24u : 8u));
    if (active) { act_x0 = tr->x + 1u; act_x1 = tr->x + tr->width - 1u; }
    if (active || hovered)
      tb_fill_top_round(pixels, width, height, tr, 8u, tfill, active ? div_c : 0u,
                        active ? top_hi : 0u, active ? top_hi_a : 0u);
    tb_fill_round(pixels, width, height, &fav, 4u, dot_c, 0u, 0);
    tb_text_ellipsis(pixels, width, height, (int32_t)tr->x + 24, (int32_t)tr->y, (int32_t)tr->height,
                     tmax_x, ttitle, 12u, active ? 1 : 0, active ? fg : muted_c);
    if (lo.tab_close_rects[i].width > 0u) {
      const struct capygfx_toolbar_rect *cr = &lo.tab_close_rects[i];
      if (close_h) tb_fill_round(pixels, width, height, cr, 8u, close_hov, 0u, 0);
      tb_draw_x(pixels, width, height, (int32_t)(cr->x + cr->width / 2u),
                (int32_t)(cr->y + cr->height / 2u), close_h ? fg : muted_c);
    }
    if (i + 1u < lo.tab_count_layout && i + 1u < CAPYGFX_MAX_TABS &&
        !active && !hovered && (i + 1u) != toolbar->active_tab &&
        (int)(i + 1u) != toolbar->hovered_tab) {
      int32_t sx = (int32_t)(tr->x + tr->width + 2u);
      int32_t sy0 = (int32_t)(tr->y + (tr->height > 16u ? (tr->height - 16u) / 2u : 2u));
      for (int32_t sy = sy0; sy < sy0 + 16 && sy < (int32_t)CAPYGFX_TOOLBAR_TAB_HEIGHT; ++sy)
        tb_pixel(pixels, width, height, sx, sy, sep_c);
    }
  }
  if (lo.tab_add.width > 0u) {
    if (toolbar->hovered_action == CAPYGFX_TOOLBAR_ACTION_TAB_NEW)
      tb_fill_round(pixels, width, height, &lo.tab_add, 11u, hov_c, 0u, 0);
    tb_draw_plus(pixels, width, height, (int32_t)lo.tab_add.x + 12, (int32_t)lo.tab_add.y + 11, fg);
  }
  /* Seamless active-tab bottom merge: omit tab-strip bottom hairline under active tab. */
  for (uint32_t x = 0u; x < width; ++x)
    if (!(act_x1 > act_x0 && x >= act_x0 && x < act_x1))
      tb_pixel(pixels, width, height, (int32_t)x, (int32_t)(CAPYGFX_TOOLBAR_TAB_HEIGHT - 1u), div_c);

  /* Row 1: Navigation + hairline URL pill + right action buttons. */
  row1 = tb_make_rect(0u, CAPYGFX_TOOLBAR_TAB_HEIGHT, width, CAPYGFX_TOOLBAR_NAV_HEIGHT, width, height);
  tb_fill(pixels, width, height, &row1, bg);
  for (uint32_t x = 0u; x < width; ++x) tb_pixel(pixels, width, height, (int32_t)x, (int32_t)(CAPYGFX_TOOLBAR_DESKTOP_HEIGHT - 1u), div_c);
  if (toolbar->hovered_action == CAPYGFX_TOOLBAR_ACTION_BACK && toolbar->can_back) tb_fill_round(pixels, width, height, &lo.back, 14u, hov_c, 0u, 0);
  if (toolbar->hovered_action == CAPYGFX_TOOLBAR_ACTION_FORWARD && toolbar->can_forward) tb_fill_round(pixels, width, height, &lo.forward, 14u, hov_c, 0u, 0);
  if (toolbar->hovered_action == CAPYGFX_TOOLBAR_ACTION_RELOAD) tb_fill_round(pixels, width, height, &lo.reload, 14u, hov_c, 0u, 0);
  if (toolbar->hovered_action == CAPYGFX_TOOLBAR_ACTION_BOOKMARK) tb_fill_round(pixels, width, height, &lo.bookmark, 14u, hov_c, 0u, 0);
  if (toolbar->hovered_action == CAPYGFX_TOOLBAR_ACTION_SECURITY) tb_fill_round(pixels, width, height, &lo.shield, 14u, hov_c, 0u, 0);
  if (toolbar->hovered_action == CAPYGFX_TOOLBAR_ACTION_DOWNLOADS) tb_fill_round(pixels, width, height, &lo.downloads, 14u, hov_c, 0u, 0);
  if (toolbar->hovered_action == CAPYGFX_TOOLBAR_ACTION_MENU) tb_fill_round(pixels, width, height, &lo.menu, 14u, hov_c, 0u, 0);
  tb_draw_arrow(pixels, width, height, (int32_t)lo.back.x + 14, (int32_t)lo.back.y + 14, -1, toolbar->can_back ? fg : dis_c);
  tb_draw_arrow(pixels, width, height, (int32_t)lo.forward.x + 14, (int32_t)lo.forward.y + 14, 1, toolbar->can_forward ? fg : dis_c);
  tb_draw_reload(pixels, width, height, (int32_t)lo.reload.x + 14, (int32_t)lo.reload.y + 14, fg);

  tb_fill_round(pixels, width, height, &lo.address, 10u, addr_bg, addr_bd, toolbar->address_focused ? 2 : 1);
  tb_draw_padlock(pixels, width, height, (int32_t)lo.address.x + 11, (int32_t)lo.address.y + 10, lock_col, addr_bg, tb_is_https_url(toolbar));
  {
    int use_aa = tb_use_aa_font();
    uint32_t url_avail = lo.address.width > lo.address_text_pad + 10u
                             ? (lo.address.width - lo.address_text_pad - 10u) : 0u;
    int32_t url_x = (int32_t)(lo.address.x + lo.address_text_pad);
    int32_t url_max_x = (int32_t)(lo.address.x + lo.address.width - 10u);
    start = use_aa ? tb_url_start_aa(toolbar, url_avail) : tb_visible_start(toolbar, &lo);
    cols = url_avail / CAPYGFX_TOOLBAR_GLYPH_W;
    shown = toolbar->address_len > start ? toolbar->address_len - start : 0u;
    if (!use_aa && shown > cols) shown = cols;
    if (toolbar->address_focused && toolbar->select_all && shown > 0u && url_avail > 0u) {
      uint32_t sw = tb_text_measure_n(toolbar->address + start, shown, 12u, 0);
      struct capygfx_toolbar_rect sel;
      if (sw > url_avail) sw = url_avail;
      sel = tb_make_rect(lo.address.x + lo.address_text_pad, lo.address.y + 6u, sw, 18u, width, height);
      tb_fill(pixels, width, height, &sel, sel_c);
    }
    if (shown > 0u && url_avail > 0u)
      tb_text_box(pixels, width, height, url_x, (int32_t)lo.address.y, (int32_t)lo.address.height,
                  url_max_x, toolbar->address + start, shown, 12u, 0, fg);
    if (toolbar->address_focused && !toolbar->select_all && url_avail > 0u &&
        toolbar->cursor >= start && (use_aa || toolbar->cursor - start <= cols)) {
      uint32_t cw = tb_text_measure_n(toolbar->address + start, toolbar->cursor - start, 12u, 0);
      int32_t cx;
      if (cw > url_avail) cw = url_avail;
      cx = url_x + (int32_t)cw;
      for (int32_t cy = (int32_t)lo.address.y + 7; cy < (int32_t)(lo.address.y + lo.address.height - 7u); ++cy)
        tb_pixel(pixels, width, height, cx, cy, TB_BORDER_FOCUS);
    }
  }
  tb_draw_star(pixels, width, height, (int32_t)lo.bookmark.x + 14, (int32_t)lo.bookmark.y + 14,
               toolbar->is_bookmarked ? TB_STAR_ACTIVE : fg, toolbar->is_bookmarked);
  tb_draw_shield(pixels, width, height, (int32_t)lo.shield.x + 14, (int32_t)lo.shield.y + 14,
                 priv ? TB_SECURE_PRIV : TB_SHIELD_ACTIVE);
  if (toolbar->trackers_blocked > 0u) {
    struct capygfx_toolbar_rect dot = tb_make_rect(lo.shield.x + 19u, lo.shield.y + 4u, 6u, 6u, width, height);
    tb_fill_round(pixels, width, height, &dot, 3u, sec_c, 0u, 0);
  }
  tb_draw_download(pixels, width, height, (int32_t)lo.downloads.x + 14, (int32_t)lo.downloads.y + 14,
                   toolbar->downloads_count > 0u ? sec_c : fg);
  tb_draw_kebab(pixels, width, height, (int32_t)lo.menu.x + 13, (int32_t)lo.menu.y + 14, fg);

  /* Row 2: Smart collapsible status banner (shown ONLY on load/warn/err/pinned). */
  if (lo.status_visible) {
    int is_err = tb_state_is_error(toolbar->navigation_state) || toolbar->http_status >= 400;
    int is_load = toolbar->navigation_state == BROWSER_NAVIGATION_LOADING;
    uint32_t b_bg = is_err ? (priv ? 0xFF3F1D1Du : TB_BANNER_ERR_BG) :
                    (is_load ? (priv ? 0xFF3B2F12u : TB_BANNER_WARN_BG) : (priv ? 0xFF143528u : TB_BANNER_OK_BG));
    uint32_t b_fg = is_err ? (priv ? 0xFFFCA5A5u : TB_BANNER_ERR_FG) :
                    (is_load ? (priv ? 0xFFFCD34Du : TB_BANNER_WARN_FG) : (priv ? 0xFF86EFACu : TB_BANNER_OK_FG));
    uint32_t b_ic = is_err ? err_c : (is_load ? (priv ? TB_WARN_PRIV : TB_WARN) : TB_BANNER_OK_ICON);
    row2 = tb_make_rect(0u, CAPYGFX_TOOLBAR_DESKTOP_HEIGHT, width, CAPYGFX_TOOLBAR_STATUS_HEIGHT, width, height);
    tb_fill(pixels, width, height, &row2, priv ? 0xFF13202Bu : 0xFFFFFFFFu);
    tb_fill_round(pixels, width, height, &lo.status, 8u, b_bg, 0u, 0);
    tb_draw_check_badge(pixels, width, height, (int32_t)lo.status.x + 12,
                        (int32_t)(lo.status.y + lo.status.height / 2u), b_ic);
    tb_status_text(toolbar, st, sizeof(st));
    if (lo.status.width > 34u)
      tb_text_ellipsis(pixels, width, height, (int32_t)lo.status.x + 24,
                       (int32_t)lo.status.y, (int32_t)lo.status.height,
                       (int32_t)(lo.status.x + lo.status.width - 10u), st, 12u, 0, b_fg);
  }
  if (toolbar->security_popover_open) tb_draw_popover(toolbar, &lo, pixels, width, height);
  return 0;
}

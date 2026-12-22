/*
 * userland/bin/capygfx/toolbar.c — Navegador Capy toolbar & status chrome.
 *
 * Implements Refinamento-Layout/image6.png tokens on desktop viewports
 * (>= 480x300): light frosted bar (#D9E4E7), rounded pill address bar with
 * HTTPS padlock, bookmark star, privacy shield, downloads button, overflow
 * menu, and rounded green/amber/red status banner; keeps compact 40px geometry
 * on <= 320x240 unit-test surfaces. Pure freestanding C (<= 850 lines).
 */
#include "toolbar.h"
#ifdef CAPYOS_HAVE_BROWSER_FONT_BLOB
#include "browser_font.h"
#endif

#include "drivers/input/keyboard_layout.h"

extern const uint8_t font8x8_basic[128][8];

/* Design tokens aligned with Refinamento-Layout/image6.png (#12 sec 2.5). */
#define TB_BG                0xFFD9E4E7u
#define TB_BG_PRIVATE        0xFF1A2836u
#define TB_DIVIDER           0xFFB9C9CEu
#define TB_HOVER             0xFFC5D6DAu
#define TB_BORDER            0xFFB6C9CDu
#define TB_BORDER_FOCUS      0xFF0F8A73u
#define TB_BUTTON            0xFFF8FAFCu
#define TB_BUTTON_DISABLED   0xFFD1D5DBu
#define TB_ADDRESS           0xFFEDF3F5u
#define TB_ADDRESS_FOCUS     0xFFFFFFFFu
#define TB_ADDRESS_PRIVATE   0xFF243648u
#define TB_TEXT              0xFF12232Bu
#define TB_TEXT_PRIVATE      0xFFE8F1F5u
#define TB_MUTED             0xFF566B75u
#define TB_DISABLED_ICON     0xFF94A7B0u
#define TB_SECURE            0xFF16805Au
#define TB_WARN              0xFFB45309u
#define TB_ERROR             0xFFB42318u
#define TB_BANNER_OK_BG      0xFFD6F0E0u
#define TB_BANNER_OK_FG      0xFF115C38u
#define TB_BANNER_OK_ICON    0xFF179A5Au
#define TB_BANNER_WARN_BG    0xFFFEF3C7u
#define TB_BANNER_WARN_FG    0xFF92400Eu
#define TB_BANNER_ERR_BG     0xFFFEE2E2u
#define TB_BANNER_ERR_FG     0xFF991B1Bu
#define TB_STAR_ACTIVE       0xFFD97706u
#define TB_SHIELD_ACTIVE     0xFF0F8A73u

static int tb_copy(char *dst, size_t cap, const char *src, size_t *out_len) {
  size_t len = 0u, i;
  if (!dst || cap == 0u || !src) return 0;
  while (src[len]) {
    if (len + 1u >= cap) return 0;
    len++;
  }
  for (i = len; i > 0u; --i) dst[i - 1u] = src[i - 1u];
  dst[len] = '\0';
  if (out_len) *out_len = len;
  return 1;
}

static void tb_zero_rect(struct capygfx_toolbar_rect *r) {
  r->x = r->y = r->width = r->height = 0u;
}

static struct capygfx_toolbar_rect tb_rect(uint32_t x, uint32_t y, uint32_t w,
                                           uint32_t h, uint32_t max_w,
                                           uint32_t max_h) {
  struct capygfx_toolbar_rect r;
  if (x >= max_w || y >= max_h) {
    tb_zero_rect(&r);
    return r;
  }
  if (w > max_w - x) w = max_w - x;
  if (h > max_h - y) h = max_h - y;
  r.x = x;
  r.y = y;
  r.width = w;
  r.height = h;
  return r;
}

void capygfx_toolbar_compute_layout(uint32_t width, uint32_t height,
                                    struct capygfx_toolbar_layout *out) {
  if (!out) return;
  tb_zero_rect(&out->back);
  tb_zero_rect(&out->forward);
  tb_zero_rect(&out->reload);
  tb_zero_rect(&out->address);
  tb_zero_rect(&out->go);
  tb_zero_rect(&out->bookmark);
  tb_zero_rect(&out->shield);
  tb_zero_rect(&out->downloads);
  tb_zero_rect(&out->menu);
  tb_zero_rect(&out->status);

  out->desktop_mode = (width >= 480u && height >= 300u) ? 1 : 0;
  if (!out->desktop_mode) {
    const uint32_t margin = 2u, gap = 2u, button_w = 24u, controls_h = 20u;
    const uint32_t go_w = 30u;
    uint32_t toolbar_h =
        height < CAPYGFX_TOOLBAR_HEIGHT ? height : CAPYGFX_TOOLBAR_HEIGHT;
    uint32_t address_x = margin + (button_w + gap) * 3u;
    uint32_t go_x = width > margin + go_w ? width - margin - go_w : width;
    out->address_text_pad = 4u;
    out->toolbar_height = toolbar_h;
    out->page_y = toolbar_h;
    out->page_height = height - toolbar_h;
    if (width == 0u || toolbar_h == 0u) return;
    out->back = tb_rect(margin, margin, button_w, controls_h, width, toolbar_h);
    out->forward = tb_rect(margin + button_w + gap, margin, button_w,
                           controls_h, width, toolbar_h);
    out->reload = tb_rect(margin + (button_w + gap) * 2u, margin, button_w,
                          controls_h, width, toolbar_h);
    if (go_x > address_x + gap) {
      out->address = tb_rect(address_x, margin, go_x - address_x - gap,
                             controls_h, width, toolbar_h);
      out->go = tb_rect(go_x, margin, go_w, controls_h, width, toolbar_h);
    }
    if (toolbar_h > 24u) {
      out->status = tb_rect(margin, 24u,
                            width > 2u * margin ? width - 2u * margin : 0u,
                            toolbar_h - 24u, width, toolbar_h);
    }
    return;
  }

  /* Desktop Refinamento-Layout/image6.png mode (bar H=44 + status H=28). */
  {
    const uint32_t pad_x = 10u;
    const uint32_t btn_sz = 28u;
    const uint32_t btn_y = 8u;
    const uint32_t gap = 4u;
    const uint32_t addr_y = 7u;
    const uint32_t addr_h = 30u;
    uint32_t toolbar_h = CAPYGFX_TOOLBAR_DESKTOP_HEIGHT;
    uint32_t left_end = pad_x + (btn_sz + gap) * 3u + 4u;
    uint32_t right_block = (btn_sz + gap) * 4u + pad_x;
    uint32_t right_x = width > right_block ? width - right_block : left_end;

    out->address_text_pad = 28u; /* room for padlock icon */
    out->toolbar_height = toolbar_h;
    out->page_y = toolbar_h;
    out->page_height = height - toolbar_h;

    out->back = tb_rect(pad_x, btn_y, btn_sz, btn_sz, width, toolbar_h);
    out->forward = tb_rect(pad_x + btn_sz + gap, btn_y, btn_sz, btn_sz, width,
                           toolbar_h);
    out->reload = tb_rect(pad_x + (btn_sz + gap) * 2u, btn_y, btn_sz, btn_sz,
                          width, toolbar_h);

    if (right_x > left_end + 80u) {
      out->address = tb_rect(left_end, addr_y, right_x - left_end - 8u, addr_h,
                             width, toolbar_h);
    }
    out->bookmark = tb_rect(right_x, btn_y, btn_sz, btn_sz, width, toolbar_h);
    out->shield = tb_rect(right_x + btn_sz + gap, btn_y, btn_sz, btn_sz, width,
                          toolbar_h);
    out->downloads = tb_rect(right_x + (btn_sz + gap) * 2u, btn_y, btn_sz,
                             btn_sz, width, toolbar_h);
    out->menu = tb_rect(right_x + (btn_sz + gap) * 3u, btn_y, btn_sz, btn_sz,
                        width, toolbar_h);
    out->status = tb_rect(10u, 46u, width > 20u ? width - 20u : 0u, 22u, width,
                          toolbar_h);
  }
}

void capygfx_toolbar_init(struct capygfx_toolbar *toolbar) {
  if (!toolbar) return;
  toolbar->address[0] = '\0';
  toolbar->address_len = 0u;
  toolbar->cursor = 0u;
  toolbar->address_focused = 0;
  toolbar->select_all = 0;
  toolbar->can_back = 0;
  toolbar->can_forward = 0;
  toolbar->is_bookmarked = 0;
  toolbar->private_mode = 0;
  toolbar->trackers_blocked = 0u;
  toolbar->downloads_count = 0u;
  toolbar->hovered_action = CAPYGFX_TOOLBAR_ACTION_NONE;
  toolbar->navigation_state = BROWSER_NAVIGATION_IDLE;
  toolbar->http_status = 0;
  toolbar->detail[0] = '\0';
}

void capygfx_toolbar_set_detail(struct capygfx_toolbar *toolbar,
                                const char *detail) {
  size_t i = 0u;
  if (!toolbar) return;
  if (!detail) {
    toolbar->detail[0] = '\0';
    return;
  }
  while (detail[i] && i + 1u < sizeof(toolbar->detail)) {
    toolbar->detail[i] = detail[i];
    i++;
  }
  toolbar->detail[i] = '\0';
}

int capygfx_toolbar_set_address(struct capygfx_toolbar *toolbar,
                                const char *address) {
  char copy[BROWSER_NAVIGATION_URL_MAX];
  size_t len = 0u;
  if (!toolbar || !address || !tb_copy(copy, sizeof(copy), address, &len))
    return 0;
  (void)tb_copy(toolbar->address, sizeof(toolbar->address), copy, NULL);
  toolbar->address_len = len;
  toolbar->cursor = len;
  toolbar->select_all = 0;
  return 1;
}

void capygfx_toolbar_sync_navigation(
    struct capygfx_toolbar *toolbar,
    const struct browser_navigation *navigation) {
  if (!toolbar || !navigation) return;
  toolbar->can_back = browser_navigation_can_back(navigation);
  toolbar->can_forward = browser_navigation_can_forward(navigation);
  toolbar->navigation_state = navigation->state;
  toolbar->http_status = navigation->last_http_status;
  if (navigation->state == BROWSER_NAVIGATION_READY &&
      !toolbar->address_focused && navigation->current_url[0] != '\0')
    (void)capygfx_toolbar_set_address(toolbar, navigation->current_url);
}

static int tb_contains(const struct capygfx_toolbar_rect *r, int32_t x,
                       int32_t y) {
  uint32_t ux, uy;
  if (!r || r->width == 0u || r->height == 0u || x < 0 || y < 0) return 0;
  ux = (uint32_t)x;
  uy = (uint32_t)y;
  return ux >= r->x && uy >= r->y && ux - r->x < r->width &&
         uy - r->y < r->height;
}

enum capygfx_toolbar_action capygfx_toolbar_hit_test(
    const struct capygfx_toolbar *toolbar,
    const struct capygfx_toolbar_layout *layout, int32_t x, int32_t y) {
  if (!toolbar || !layout) return CAPYGFX_TOOLBAR_ACTION_NONE;
  if (tb_contains(&layout->back, x, y))
    return toolbar->can_back ? CAPYGFX_TOOLBAR_ACTION_BACK
                             : CAPYGFX_TOOLBAR_ACTION_NONE;
  if (tb_contains(&layout->forward, x, y))
    return toolbar->can_forward ? CAPYGFX_TOOLBAR_ACTION_FORWARD
                                : CAPYGFX_TOOLBAR_ACTION_NONE;
  if (tb_contains(&layout->reload, x, y)) return CAPYGFX_TOOLBAR_ACTION_RELOAD;
  if (tb_contains(&layout->address, x, y))
    return CAPYGFX_TOOLBAR_ACTION_FOCUS_ADDRESS;
  if (tb_contains(&layout->go, x, y)) return CAPYGFX_TOOLBAR_ACTION_GO;
  if (tb_contains(&layout->bookmark, x, y))
    return CAPYGFX_TOOLBAR_ACTION_BOOKMARK;
  if (tb_contains(&layout->shield, x, y))
    return CAPYGFX_TOOLBAR_ACTION_SECURITY;
  if (tb_contains(&layout->downloads, x, y))
    return CAPYGFX_TOOLBAR_ACTION_DOWNLOADS;
  if (tb_contains(&layout->menu, x, y)) return CAPYGFX_TOOLBAR_ACTION_MENU;
  return CAPYGFX_TOOLBAR_ACTION_NONE;
}

static size_t tb_visible_start(const struct capygfx_toolbar *toolbar,
                               const struct capygfx_toolbar_layout *layout) {
  size_t pad = layout ? layout->address_text_pad : 4u;
  size_t columns;
  if (!toolbar || !layout || layout->address.width <= pad + 4u) return 0u;
  columns = (layout->address.width - pad - 4u) / CAPYGFX_TOOLBAR_GLYPH_W;
  if (columns == 0u || !toolbar->address_focused || toolbar->cursor < columns)
    return 0u;
  return toolbar->cursor - columns + 1u;
}

enum capygfx_toolbar_action capygfx_toolbar_mouse_down(
    struct capygfx_toolbar *toolbar,
    const struct capygfx_toolbar_layout *layout, int32_t x, int32_t y) {
  enum capygfx_toolbar_action action;
  if (!toolbar || !layout) return CAPYGFX_TOOLBAR_ACTION_NONE;
  action = capygfx_toolbar_hit_test(toolbar, layout, x, y);
  if (action == CAPYGFX_TOOLBAR_ACTION_FOCUS_ADDRESS) {
    size_t start = tb_visible_start(toolbar, layout);
    size_t column = 0u;
    int32_t text_x = (int32_t)layout->address.x + (int32_t)layout->address_text_pad;
    toolbar->address_focused = 1;
    toolbar->select_all = 0;
    if (x > text_x)
      column = (size_t)(x - text_x) / CAPYGFX_TOOLBAR_GLYPH_W;
    toolbar->cursor = start + column;
    if (toolbar->cursor > toolbar->address_len)
      toolbar->cursor = toolbar->address_len;
  } else {
    toolbar->address_focused = 0;
    toolbar->select_all = 0;
  }
  return action;
}

static void tb_delete_selection(struct capygfx_toolbar *toolbar) {
  if (!toolbar->select_all) return;
  toolbar->address[0] = '\0';
  toolbar->address_len = 0u;
  toolbar->cursor = 0u;
  toolbar->select_all = 0;
}

enum capygfx_toolbar_action capygfx_toolbar_key(
    struct capygfx_toolbar *toolbar, uint32_t keycode) {
  size_t i;
  if (!toolbar) return CAPYGFX_TOOLBAR_ACTION_NONE;
  if (keycode == KEY_F5) return CAPYGFX_TOOLBAR_ACTION_RELOAD;
  if (keycode == KEY_F6) {
    toolbar->address_focused = 1;
    toolbar->select_all = 1;
    toolbar->cursor = toolbar->address_len;
    return CAPYGFX_TOOLBAR_ACTION_FOCUS_ADDRESS;
  }
  if (!toolbar->address_focused) return CAPYGFX_TOOLBAR_ACTION_NONE;
  if (keycode == '\r' || keycode == '\n')
    return toolbar->address_len ? CAPYGFX_TOOLBAR_ACTION_GO
                                : CAPYGFX_TOOLBAR_ACTION_NONE;
  if (keycode == 0x1bu) {
    toolbar->address_focused = 0;
    toolbar->select_all = 0;
    return CAPYGFX_TOOLBAR_ACTION_NONE;
  }
  if (keycode == KEY_LEFT) {
    toolbar->select_all = 0;
    if (toolbar->cursor > 0u) toolbar->cursor--;
    return CAPYGFX_TOOLBAR_ACTION_NONE;
  }
  if (keycode == KEY_RIGHT) {
    toolbar->select_all = 0;
    if (toolbar->cursor < toolbar->address_len) toolbar->cursor++;
    return CAPYGFX_TOOLBAR_ACTION_NONE;
  }
  if (keycode == KEY_HOME) {
    toolbar->select_all = 0;
    toolbar->cursor = 0u;
    return CAPYGFX_TOOLBAR_ACTION_NONE;
  }
  if (keycode == KEY_END) {
    toolbar->select_all = 0;
    toolbar->cursor = toolbar->address_len;
    return CAPYGFX_TOOLBAR_ACTION_NONE;
  }
  if (keycode == '\b' || keycode == 0x7fu) {
    if (toolbar->select_all) {
      tb_delete_selection(toolbar);
    } else if (toolbar->cursor > 0u) {
      for (i = toolbar->cursor; i <= toolbar->address_len; ++i)
        toolbar->address[i - 1u] = toolbar->address[i];
      toolbar->cursor--;
      toolbar->address_len--;
    }
    return CAPYGFX_TOOLBAR_ACTION_NONE;
  }
  if (keycode == KEY_DELETE) {
    if (toolbar->select_all) {
      tb_delete_selection(toolbar);
    } else if (toolbar->cursor < toolbar->address_len) {
      for (i = toolbar->cursor + 1u; i <= toolbar->address_len; ++i)
        toolbar->address[i - 1u] = toolbar->address[i];
      toolbar->address_len--;
    }
    return CAPYGFX_TOOLBAR_ACTION_NONE;
  }
  if (keycode >= 0x20u && keycode <= 0x7eu) {
    tb_delete_selection(toolbar);
    if (toolbar->address_len + 1u >= sizeof(toolbar->address))
      return CAPYGFX_TOOLBAR_ACTION_NONE;
    for (i = toolbar->address_len + 1u; i > toolbar->cursor; --i)
      toolbar->address[i] = toolbar->address[i - 1u];
    toolbar->address[toolbar->cursor++] = (char)keycode;
    toolbar->address_len++;
  }
  return CAPYGFX_TOOLBAR_ACTION_NONE;
}

/* ---- clipped drawing primitives ----------------------------------------- */

static void tb_pixel(uint32_t *pixels, uint32_t width, uint32_t height,
                     int32_t x, int32_t y, uint32_t color) {
  if (!pixels || x < 0 || y < 0 || (uint32_t)x >= width ||
      (uint32_t)y >= height)
    return;
  pixels[(size_t)(uint32_t)y * width + (uint32_t)x] = color;
}

static void tb_fill(uint32_t *pixels, uint32_t width, uint32_t height,
                    const struct capygfx_toolbar_rect *r, uint32_t color) {
  uint32_t y, x;
  if (!r) return;
  for (y = 0u; y < r->height && r->y + y < height; ++y)
    for (x = 0u; x < r->width && r->x + x < width; ++x)
      pixels[(size_t)(r->y + y) * width + r->x + x] = color;
}

static int tb_in_rounded(int32_t x, int32_t y, int32_t w, int32_t h,
                         int32_t r) {
  int32_t dx = 0, dy = 0;
  if (r <= 0) return 1;
  if (x < r) dx = r - x;
  else if (x >= w - r) dx = x - (w - r - 1);
  if (y < r) dy = r - y;
  else if (y >= h - r) dy = y - (h - r - 1);
  if (dx == 0 || dy == 0) return 1;
  return dx * dx + dy * dy <= r * r;
}

static void tb_fill_round(uint32_t *pixels, uint32_t width, uint32_t height,
                          const struct capygfx_toolbar_rect *rc, uint32_t rad,
                          uint32_t fill, uint32_t border, int border_px) {
  int32_t x, y, w, h, r;
  if (!rc || rc->width == 0u || rc->height == 0u) return;
  w = (int32_t)rc->width;
  h = (int32_t)rc->height;
  r = (int32_t)rad;
  if (r > w / 2) r = w / 2;
  if (r > h / 2) r = h / 2;
  for (y = 0; y < h; ++y) {
    for (x = 0; x < w; ++x) {
      if (!tb_in_rounded(x, y, w, h, r)) continue;
      if (border_px > 0 &&
          (x < border_px || y < border_px || x >= w - border_px ||
           y >= h - border_px ||
           !tb_in_rounded(x - border_px, y - border_px, w - border_px * 2,
                          h - border_px * 2,
                          r > border_px ? r - border_px : 0))) {
        tb_pixel(pixels, width, height, (int32_t)rc->x + x, (int32_t)rc->y + y,
                 border);
      } else {
        tb_pixel(pixels, width, height, (int32_t)rc->x + x, (int32_t)rc->y + y,
                 fill);
      }
    }
  }
}

static void tb_border(uint32_t *pixels, uint32_t width, uint32_t height,
                      const struct capygfx_toolbar_rect *r, uint32_t color) {
  uint32_t x, y;
  if (!r || r->width == 0u || r->height == 0u) return;
  for (x = 0u; x < r->width; ++x) {
    tb_pixel(pixels, width, height, (int32_t)(r->x + x), (int32_t)r->y, color);
    tb_pixel(pixels, width, height, (int32_t)(r->x + x),
             (int32_t)(r->y + r->height - 1u), color);
  }
  for (y = 0u; y < r->height; ++y) {
    tb_pixel(pixels, width, height, (int32_t)r->x, (int32_t)(r->y + y), color);
    tb_pixel(pixels, width, height, (int32_t)(r->x + r->width - 1u),
             (int32_t)(r->y + y), color);
  }
}

static void tb_glyph(uint32_t *pixels, uint32_t width, uint32_t height,
                     int32_t x, int32_t y, unsigned char ch, uint32_t color) {
  uint32_t gy, gx;
  const uint8_t *glyph = font8x8_basic[ch & 0x7fu];
  for (gy = 0u; gy < 8u; ++gy)
    for (gx = 0u; gx < 8u; ++gx)
      if (glyph[gy] & (uint8_t)(0x80u >> gx))
        tb_pixel(pixels, width, height, x + (int32_t)gx, y + (int32_t)gy,
                 color);
}

static void tb_text(uint32_t *pixels, uint32_t width, uint32_t height,
                    int32_t x, int32_t y, const char *text, size_t max_chars,
                    uint32_t color) {
  size_t i = 0u;
  if (!text) return;
#ifdef CAPYOS_HAVE_BROWSER_FONT_BLOB
  if (browser_font_available()) {
    size_t len = 0u;
    while (text[len] && len < max_chars) len++;
    (void)browser_font_draw(pixels, width, height, x, y - 3, (int32_t)width,
                            text, len, 12u, 0, color, 255u, 0);
    return;
  }
#endif
  while (text[i] && i < max_chars) {
    tb_glyph(pixels, width, height, x + (int32_t)(i * 8u), y,
             (unsigned char)text[i], color);
    i++;
  }
}

/* Crisp vector icons matching Refinamento-Layout/image6.png. */
static void tb_draw_arrow(uint32_t *px, uint32_t w, uint32_t h, int32_t cx,
                          int32_t cy, int dir, uint32_t col) {
  int32_t i;
  for (i = -5; i <= 5; ++i) {
    tb_pixel(px, w, h, cx + i, cy, col);
    tb_pixel(px, w, h, cx + i, cy + 1, col);
  }
  for (i = 1; i <= 4; ++i) {
    int32_t ax = (dir < 0) ? (cx - 5 + i) : (cx + 5 - i);
    tb_pixel(px, w, h, ax, cy - i, col);
    tb_pixel(px, w, h, ax, cy - i + 1, col);
    tb_pixel(px, w, h, ax, cy + i, col);
    tb_pixel(px, w, h, ax, cy + i + 1, col);
  }
}

static void tb_draw_reload(uint32_t *px, uint32_t w, uint32_t h, int32_t cx,
                           int32_t cy, uint32_t col) {
  int32_t y, x;
  for (y = -5; y <= 5; ++y)
    for (x = -5; x <= 5; ++x)
      if (x * x + y * y >= 16 && x * x + y * y <= 29 && !(x > 1 && y < 0))
        tb_pixel(px, w, h, cx + x, cy + y, col);
  for (x = 1; x <= 4; ++x) tb_pixel(px, w, h, cx + x, cy - 3, col);
  tb_pixel(px, w, h, cx + 2, cy - 5, col);
  tb_pixel(px, w, h, cx + 3, cy - 4, col);
}

static void tb_draw_http_info(uint32_t *px, uint32_t w, uint32_t h, int32_t x,
                              int32_t y, uint32_t col) {
  int32_t i, j;
  /* Open shackle (shifted left, right side open) signals unencrypted HTTP. */
  for (i = 0; i <= 4; ++i) tb_pixel(px, w, h, x + i, y, col);
  for (j = 1; j <= 4; ++j) tb_pixel(px, w, h, x, y + j, col);
  for (j = 4; j <= 10; ++j) {
    tb_pixel(px, w, h, x, y + j, col);
    tb_pixel(px, w, h, x + 8, y + j, col);
  }
  for (i = 0; i <= 8; ++i) {
    tb_pixel(px, w, h, x + i, y + 4, col);
    tb_pixel(px, w, h, x + i, y + 10, col);
  }
  tb_pixel(px, w, h, x + 4, y + 7, col);
}

static void tb_draw_padlock(uint32_t *px, uint32_t w, uint32_t h, int32_t x,
                            int32_t y, uint32_t col) {
  int32_t i, j;
  for (i = 2; i <= 6; ++i) tb_pixel(px, w, h, x + i, y, col);
  for (j = 1; j <= 4; ++j) {
    tb_pixel(px, w, h, x + 2, y + j, col);
    tb_pixel(px, w, h, x + 6, y + j, col);
  }
  for (j = 4; j <= 10; ++j)
    for (i = 0; i <= 8; ++i) tb_pixel(px, w, h, x + i, y + j, col);
  tb_pixel(px, w, h, x + 4, y + 7, 0xFFFFFFFFu);
}

static void tb_draw_star(uint32_t *px, uint32_t w, uint32_t h, int32_t cx,
                         int32_t cy, uint32_t col, int filled) {
  static const int8_t pts[10][2] = {{0, -6}, {2, -2}, {6, -2}, {3, 1}, {4, 6},
                                    {0, 3}, {-4, 6}, {-3, 1}, {-6, -2}, {-2, -2}};
  int32_t y, x, i, s;
  if (filled) {
    for (y = -5; y <= 5; ++y)
      for (x = -5; x <= 5; ++x)
        if ((x * x + y * y) <= 14 || (y == -1 && x >= -5 && x <= 5))
          tb_pixel(px, w, h, cx + x, cy + y, col);
  } else {
    for (i = 0; i < 10; ++i) {
      int j = (i + 1) % 10;
      for (s = 0; s <= 6; ++s)
        tb_pixel(px, w, h, cx + pts[i][0] + ((pts[j][0] - pts[i][0]) * s) / 6,
                 cy + pts[i][1] + ((pts[j][1] - pts[i][1]) * s) / 6, col);
    }
  }
}

static void tb_draw_shield(uint32_t *px, uint32_t w, uint32_t h, int32_t cx,
                           int32_t cy, uint32_t col) {
  int32_t y, x;
  for (y = -5; y <= 5; ++y) {
    int32_t hw = (y <= 1) ? 4 : (5 - y);
    for (x = -hw; x <= hw; ++x)
      if (y == -5 || x == -hw || x == hw || y == 5)
        tb_pixel(px, w, h, cx + x, cy + y, col);
  }
  tb_pixel(px, w, h, cx - 2, cy, col);
  tb_pixel(px, w, h, cx - 1, cy + 1, col);
  tb_pixel(px, w, h, cx, cy, col);
  tb_pixel(px, w, h, cx + 1, cy - 1, col);
  tb_pixel(px, w, h, cx + 2, cy - 2, col);
}

static void tb_draw_download(uint32_t *px, uint32_t w, uint32_t h, int32_t cx,
                             int32_t cy, uint32_t col) {
  int32_t i;
  for (i = -5; i <= 2; ++i) {
    tb_pixel(px, w, h, cx, cy + i, col);
    tb_pixel(px, w, h, cx + 1, cy + i, col);
  }
  for (i = 1; i <= 3; ++i) {
    tb_pixel(px, w, h, cx - i, cy + 2 - i, col);
    tb_pixel(px, w, h, cx + 1 + i, cy + 2 - i, col);
  }
  for (i = -5; i <= 5; ++i) {
    tb_pixel(px, w, h, cx + i, cy + 5, col);
    tb_pixel(px, w, h, cx + i, cy + 6, col);
  }
}

static void tb_draw_kebab(uint32_t *px, uint32_t w, uint32_t h, int32_t cx,
                          int32_t cy, uint32_t col) {
  int32_t dy;
  for (dy = -4; dy <= 4; dy += 4) {
    tb_pixel(px, w, h, cx, cy + dy, col);
    tb_pixel(px, w, h, cx + 1, cy + dy, col);
    tb_pixel(px, w, h, cx, cy + dy + 1, col);
    tb_pixel(px, w, h, cx + 1, cy + dy + 1, col);
  }
}

static void tb_draw_check_badge(uint32_t *px, uint32_t w, uint32_t h,
                                int32_t cx, int32_t cy, uint32_t bg_col) {
  int32_t y, x;
  for (y = -5; y <= 5; ++y)
    for (x = -5; x <= 5; ++x)
      if (x * x + y * y <= 26) tb_pixel(px, w, h, cx + x, cy + y, bg_col);
  tb_pixel(px, w, h, cx - 2, cy, 0xFFFFFFFFu);
  tb_pixel(px, w, h, cx - 1, cy + 1, 0xFFFFFFFFu);
  tb_pixel(px, w, h, cx, cy, 0xFFFFFFFFu);
  tb_pixel(px, w, h, cx + 1, cy - 1, 0xFFFFFFFFu);
  tb_pixel(px, w, h, cx + 2, cy - 2, 0xFFFFFFFFu);
}

static int tb_state_is_error(enum browser_navigation_state state) {
  return state >= BROWSER_NAVIGATION_INVALID_URL &&
         state <= BROWSER_NAVIGATION_NO_HISTORY;
}

static void tb_status_text(const struct capygfx_toolbar *toolbar, char *out,
                           size_t cap) {
  const char *name =
      toolbar->detail[0]
          ? toolbar->detail
          : browser_navigation_state_name(toolbar->navigation_state);
  size_t pos = 0u, count = 0u;
  char digits[12];
  unsigned int status;
  while (name[pos] && pos + 1u < cap) {
    out[pos] = name[pos];
    pos++;
  }
  if (toolbar->http_status > 0 && pos + 10u < cap) {
    static const char suffix[] = " (HTTP ";
    size_t i;
    for (i = 0u; suffix[i] && pos + 1u < cap; ++i) out[pos++] = suffix[i];
    status = (unsigned int)toolbar->http_status;
    do {
      digits[count++] = (char)('0' + status % 10u);
      status /= 10u;
    } while (status && count < sizeof(digits));
    while (count > 0u && pos + 1u < cap) out[pos++] = digits[--count];
    if (pos + 1u < cap) out[pos++] = ')';
  }
  if (cap > 0u) out[pos < cap ? pos : cap - 1u] = '\0';
}

static int tb_is_https_url(const struct capygfx_toolbar *tb) {
  return tb->address_len >= 8u &&
         (tb->address[0] == 'h' || tb->address[0] == 'H') &&
         (tb->address[4] == 's' || tb->address[4] == 'S') &&
         tb->address[5] == ':';
}

int capygfx_toolbar_draw(const struct capygfx_toolbar *toolbar,
                         uint32_t *pixels, uint32_t width, uint32_t height) {
  struct capygfx_toolbar_layout layout;
  struct capygfx_toolbar_rect whole;
  size_t start, columns, shown;
  char status_text[CAPYGFX_TOOLBAR_DETAIL_MAX + 16u];
  if (!toolbar || !pixels || width == 0u || height == 0u) return -1;
  capygfx_toolbar_compute_layout(width, height, &layout);
  whole = tb_rect(0u, 0u, width, layout.toolbar_height, width, height);

  if (!layout.desktop_mode) {
    uint32_t status_color;
    tb_fill(pixels, width, height, &whole, TB_BG);
    tb_fill(pixels, width, height, &layout.back,
            toolbar->can_back ? TB_BUTTON : TB_BUTTON_DISABLED);
    tb_fill(pixels, width, height, &layout.forward,
            toolbar->can_forward ? TB_BUTTON : TB_BUTTON_DISABLED);
    tb_fill(pixels, width, height, &layout.reload, TB_BUTTON);
    tb_fill(pixels, width, height, &layout.go, TB_BUTTON);
    tb_fill(pixels, width, height, &layout.address,
            toolbar->address_focused ? TB_ADDRESS_FOCUS : TB_ADDRESS);
    tb_border(pixels, width, height, &layout.back, TB_BORDER);
    tb_border(pixels, width, height, &layout.forward, TB_BORDER);
    tb_border(pixels, width, height, &layout.reload, TB_BORDER);
    tb_border(pixels, width, height, &layout.address, TB_BORDER);
    tb_border(pixels, width, height, &layout.go, TB_BORDER);
    if (layout.back.width >= 12u)
      tb_text(pixels, width, height, (int32_t)layout.back.x + 8,
              (int32_t)layout.back.y + 6, "<", 1u, TB_TEXT);
    if (layout.forward.width >= 12u)
      tb_text(pixels, width, height, (int32_t)layout.forward.x + 8,
              (int32_t)layout.forward.y + 6, ">", 1u, TB_TEXT);
    if (layout.reload.width >= 12u)
      tb_text(pixels, width, height, (int32_t)layout.reload.x + 8,
              (int32_t)layout.reload.y + 6, "R", 1u, TB_TEXT);
    if (layout.go.width >= 20u)
      tb_text(pixels, width, height, (int32_t)layout.go.x + 7,
              (int32_t)layout.go.y + 6, "Go", 2u, TB_TEXT);

    start = tb_visible_start(toolbar, &layout);
    columns = layout.address.width > 8u
                  ? (layout.address.width - 8u) / CAPYGFX_TOOLBAR_GLYPH_W
                  : 0u;
    shown = toolbar->address_len > start ? toolbar->address_len - start : 0u;
    if (shown > columns) shown = columns;
    if (shown > 0u)
      tb_text(pixels, width, height, (int32_t)layout.address.x + 4,
              (int32_t)layout.address.y + 6, toolbar->address + start, shown,
              TB_TEXT);
    if (toolbar->address_focused && !toolbar->select_all && columns > 0u &&
        layout.address.height >= 8u && toolbar->cursor >= start &&
        toolbar->cursor - start <= columns) {
      int32_t cx = (int32_t)layout.address.x + 4 +
                   (int32_t)((toolbar->cursor - start) * 8u);
      int32_t cy;
      for (cy = (int32_t)layout.address.y + 4;
           cy < (int32_t)(layout.address.y + layout.address.height - 3u); ++cy)
        tb_pixel(pixels, width, height, cx, cy, TB_TEXT);
    }
    tb_status_text(toolbar, status_text, sizeof(status_text));
    status_color = tb_state_is_error(toolbar->navigation_state)
                       ? TB_ERROR
                       : (toolbar->navigation_state == BROWSER_NAVIGATION_READY &&
                                  tb_is_https_url(toolbar)
                              ? TB_SECURE
                              : TB_MUTED);
    if (layout.status.width > 8u)
      tb_text(pixels, width, height, (int32_t)layout.status.x + 2,
              (int32_t)layout.status.y + 3, status_text,
              layout.status.width / 8u, status_color);
    return 0;
  }

  /* Desktop Refinamento-Layout/image6.png mode! */
  {
    uint32_t bg = toolbar->private_mode ? TB_BG_PRIVATE : TB_BG;
    uint32_t fg = toolbar->private_mode ? TB_TEXT_PRIVATE : TB_TEXT;
    uint32_t addr_bg = toolbar->private_mode
                           ? TB_ADDRESS_PRIVATE
                           : (toolbar->address_focused ? TB_ADDRESS_FOCUS
                                                       : TB_ADDRESS);
    uint32_t addr_bd = toolbar->address_focused ? TB_BORDER_FOCUS : TB_BORDER;
    uint32_t lock_col = tb_state_is_error(toolbar->navigation_state)
                            ? TB_ERROR
                            : (tb_is_https_url(toolbar) ? TB_SECURE : TB_MUTED);
    struct capygfx_toolbar_rect row1 = tb_rect(0u, 0u, width, 44u, width, height);
    struct capygfx_toolbar_rect row2 =
        tb_rect(0u, 44u, width, layout.toolbar_height - 44u, width, height);
    uint32_t x;

    tb_fill(pixels, width, height, &row1, bg);
    tb_fill(pixels, width, height, &row2,
            toolbar->private_mode ? 0xFF13202Bu : 0xFFFFFFFFu);
    for (x = 0u; x < width; ++x)
      tb_pixel(pixels, width, height, (int32_t)x, 43, TB_DIVIDER);

    /* Hover circular pills on nav & right actions. */
    if (toolbar->hovered_action == CAPYGFX_TOOLBAR_ACTION_BACK && toolbar->can_back)
      tb_fill_round(pixels, width, height, &layout.back, 14u, TB_HOVER, 0u, 0);
    if (toolbar->hovered_action == CAPYGFX_TOOLBAR_ACTION_FORWARD &&
        toolbar->can_forward)
      tb_fill_round(pixels, width, height, &layout.forward, 14u, TB_HOVER, 0u, 0);
    if (toolbar->hovered_action == CAPYGFX_TOOLBAR_ACTION_RELOAD)
      tb_fill_round(pixels, width, height, &layout.reload, 14u, TB_HOVER, 0u, 0);
    if (toolbar->hovered_action == CAPYGFX_TOOLBAR_ACTION_BOOKMARK)
      tb_fill_round(pixels, width, height, &layout.bookmark, 14u, TB_HOVER, 0u, 0);
    if (toolbar->hovered_action == CAPYGFX_TOOLBAR_ACTION_SECURITY)
      tb_fill_round(pixels, width, height, &layout.shield, 14u, TB_HOVER, 0u, 0);
    if (toolbar->hovered_action == CAPYGFX_TOOLBAR_ACTION_DOWNLOADS)
      tb_fill_round(pixels, width, height, &layout.downloads, 14u, TB_HOVER, 0u, 0);
    if (toolbar->hovered_action == CAPYGFX_TOOLBAR_ACTION_MENU)
      tb_fill_round(pixels, width, height, &layout.menu, 14u, TB_HOVER, 0u, 0);

    tb_draw_arrow(pixels, width, height, (int32_t)layout.back.x + 14,
                  (int32_t)layout.back.y + 14, -1,
                  toolbar->can_back ? fg : TB_DISABLED_ICON);
    tb_draw_arrow(pixels, width, height, (int32_t)layout.forward.x + 14,
                  (int32_t)layout.forward.y + 14, 1,
                  toolbar->can_forward ? fg : TB_DISABLED_ICON);
    tb_draw_reload(pixels, width, height, (int32_t)layout.reload.x + 14,
                   (int32_t)layout.reload.y + 14, fg);

    /* Rounded pill address bar (H=30, r=15) + HTTPS padlock / open HTTP icon + URL text + caret. */
    tb_fill_round(pixels, width, height, &layout.address, 15u, addr_bg, addr_bd,
                  toolbar->address_focused ? 2 : 1);
    if (tb_is_https_url(toolbar)) {
      tb_draw_padlock(pixels, width, height, (int32_t)layout.address.x + 11,
                      (int32_t)layout.address.y + 9, lock_col);
    } else {
      tb_draw_http_info(pixels, width, height, (int32_t)layout.address.x + 11,
                        (int32_t)layout.address.y + 9, lock_col);
    }

    start = tb_visible_start(toolbar, &layout);
    columns = layout.address.width > layout.address_text_pad + 8u
                  ? (layout.address.width - layout.address_text_pad - 8u) /
                        CAPYGFX_TOOLBAR_GLYPH_W
                  : 0u;
    shown = toolbar->address_len > start ? toolbar->address_len - start : 0u;
    if (shown > columns) shown = columns;
    if (toolbar->select_all && shown > 0u) {
#ifdef CAPYOS_HAVE_BROWSER_FONT_BLOB
      uint32_t sw = browser_font_measure(toolbar->address + start, shown, 11u, 0);
#else
      uint32_t sw = (uint32_t)(shown * CAPYGFX_TOOLBAR_GLYPH_W);
#endif
      struct capygfx_toolbar_rect sel =
          tb_rect(layout.address.x + layout.address_text_pad,
                  layout.address.y + 6u, sw, 18u, width, height);
      tb_fill(pixels, width, height, &sel, 0xFFBAE6FDu);
    }
    if (shown > 0u)
      tb_text(pixels, width, height,
              (int32_t)(layout.address.x + layout.address_text_pad),
              (int32_t)layout.address.y + 11, toolbar->address + start, shown,
              fg);
    if (toolbar->address_focused && !toolbar->select_all && columns > 0u &&
        toolbar->cursor >= start && toolbar->cursor - start <= columns) {
#ifdef CAPYOS_HAVE_BROWSER_FONT_BLOB
      int32_t cw = (int32_t)browser_font_measure(toolbar->address + start, toolbar->cursor - start, 11u, 0);
#else
      int32_t cw = (int32_t)((toolbar->cursor - start) * CAPYGFX_TOOLBAR_GLYPH_W);
#endif
      int32_t cx = (int32_t)(layout.address.x + layout.address_text_pad) + cw;
      int32_t cy;
      for (cy = (int32_t)layout.address.y + 7;
           cy < (int32_t)(layout.address.y + layout.address.height - 7u); ++cy)
        tb_pixel(pixels, width, height, cx, cy, TB_BORDER_FOCUS);
    }

    /* Right action buttons: Bookmark star, Shield, Downloads, Menu. */
    tb_draw_star(pixels, width, height, (int32_t)layout.bookmark.x + 14,
                 (int32_t)layout.bookmark.y + 14,
                 toolbar->is_bookmarked ? TB_STAR_ACTIVE : fg,
                 toolbar->is_bookmarked);
    tb_draw_shield(pixels, width, height, (int32_t)layout.shield.x + 14,
                   (int32_t)layout.shield.y + 14, TB_SHIELD_ACTIVE);
    if (toolbar->trackers_blocked > 0u) {
      struct capygfx_toolbar_rect dot =
          tb_rect(layout.shield.x + 19u, layout.shield.y + 4u, 6u, 6u, width,
                  height);
      tb_fill_round(pixels, width, height, &dot, 3u, TB_SECURE, 0u, 0);
    }
    tb_draw_download(pixels, width, height, (int32_t)layout.downloads.x + 14,
                     (int32_t)layout.downloads.y + 14,
                     toolbar->downloads_count > 0u ? TB_SECURE : fg);
    tb_draw_kebab(pixels, width, height, (int32_t)layout.menu.x + 13,
                  (int32_t)layout.menu.y + 14, fg);

    /* Rounded tinted status banner (#D6F0E0 on safe ready, amber/red on warn/err). */
    {
      int is_err = tb_state_is_error(toolbar->navigation_state);
      uint32_t b_bg = is_err ? TB_BANNER_ERR_BG
                             : (toolbar->navigation_state ==
                                        BROWSER_NAVIGATION_LOADING
                                    ? TB_BANNER_WARN_BG
                                    : TB_BANNER_OK_BG);
      uint32_t b_fg = is_err ? TB_BANNER_ERR_FG
                             : (toolbar->navigation_state ==
                                        BROWSER_NAVIGATION_LOADING
                                    ? TB_BANNER_WARN_FG
                                    : TB_BANNER_OK_FG);
      uint32_t b_ic = is_err ? TB_ERROR
                             : (toolbar->navigation_state ==
                                        BROWSER_NAVIGATION_LOADING
                                    ? TB_WARN
                                    : TB_BANNER_OK_ICON);
      tb_fill_round(pixels, width, height, &layout.status, 8u, b_bg, 0u, 0);
      tb_draw_check_badge(pixels, width, height, (int32_t)layout.status.x + 12,
                          (int32_t)layout.status.y + 11, b_ic);
      tb_status_text(toolbar, status_text, sizeof(status_text));
      if (layout.status.width > 30u) {
        tb_text(pixels, width, height, (int32_t)layout.status.x + 24,
                (int32_t)layout.status.y + 7, status_text,
                (layout.status.width - 30u) / 8u, b_fg);
      }
    }
  }
  return 0;
}

int capygfx_toolbar_link_hit_test(const struct capy_dl *display_list,
                                  int32_t window_x, int32_t window_y,
                                  uint32_t page_y, int32_t scroll_x,
                                  int32_t scroll_y, uint32_t cell_width,
                                  uint32_t cell_height, char *out_url,
                                  size_t out_url_cap) {
  int64_t page_x, page_pixel_y, cell_x, cell_y;
  size_t i;
  if (!out_url || out_url_cap == 0u) return 0;
  out_url[0] = '\0';
  if (!display_list || display_list->version != CAPY_DL_VERSION ||
      window_x < 0 || window_y < 0 || (uint32_t)window_y < page_y ||
      cell_width == 0u || cell_height == 0u)
    return 0;
  page_x = (int64_t)window_x + (int64_t)scroll_x;
  page_pixel_y = (int64_t)window_y - (int64_t)page_y + (int64_t)scroll_y;
  if (page_x < 0 || page_pixel_y < 0) return 0;
  cell_x = page_x / (int64_t)cell_width;
  cell_y = page_pixel_y / (int64_t)cell_height;
  for (i = display_list->node_count; i > 0u; --i) {
    const struct capy_dl_node *node = &display_list->nodes[i - 1u];
    if (node->kind != CAPY_DL_LINK || node->x < 0 || node->y < 0 ||
        node->width <= 0 || node->height <= 0)
      continue;
    if (cell_x < node->x || cell_y < node->y ||
        cell_x - node->x >= node->width || cell_y - node->y >= node->height)
      continue;
    if (node->url_len == 0u || node->url_off > display_list->string_len ||
        node->url_len > display_list->string_len - node->url_off ||
        node->url_len + 1u > out_url_cap)
      return 0;
    for (size_t j = 0u; j < node->url_len; ++j)
      out_url[j] = display_list->strings[node->url_off + j];
    out_url[node->url_len] = '\0';
    return 1;
  }
  return 0;
}

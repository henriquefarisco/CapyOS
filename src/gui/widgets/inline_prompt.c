/* src/gui/widgets/inline_prompt.c
 *
 * Etapa UX W7-ish (2026-05-03): popup modal de single-line text input.
 * Implementacao do contrato em include/gui/inline_prompt.h.
 *
 * Estilo: window undecorada com corner_radius 6 px, fundo window_bg,
 * border accent. Layout vertical:
 *   [4 px padding]
 *   [titulo (font_default)]
 *   [campo: 1 px border + 18 px alto, texto + caret]
 *   [hint "Enter / Esc"]
 */
#include "gui/inline_prompt.h"
#include "gui/compositor.h"
#include "gui/compositor_v2.h"
#include "gui/font.h"
#include "drivers/input/keyboard_compose.h"
#include "drivers/input/keyboard_layout.h"
#include "lang/app_language.h"
#include <stddef.h>

#define IP_AGUAS_W 264u
#define IP_AGUAS_H 94u
#define IP_AGUAS_R 14u

#if defined(CAPYOS_HAVE_CAPYUI_WIDGET)
int inline_prompt_render_display_list(struct gui_window *win,
                                      const char *title,
                                      const char *text,
                                      uint32_t cursor,
                                      int secret);
void inline_prompt_display_list_reset(void);
#endif

static struct {
  struct gui_window *win;
  char  title[INLINE_PROMPT_TITLE_MAX];
  char  text[INLINE_PROMPT_TEXT_MAX];
  uint32_t cursor;
  int secret;
  inline_prompt_submit_fn on_submit;
  void *ctx;
} g_p = {0};

static uint32_t ip_strlen(const char *s) {
  uint32_t n = 0;
  while (s && s[n]) n++;
  return n;
}

static void ip_strcpy(char *d, const char *s, uint32_t max) {
  uint32_t i = 0;
  if (!d || max == 0u) return;
  if (s) while (i + 1u < max && s[i]) { d[i] = s[i]; i++; }
  d[i] = '\0';
}

static void ip_zero(char *d, uint32_t max) {
  if (!d) return;
  volatile char *p = d;
  for (uint32_t i = 0; i < max; i++) p[i] = '\0';
}

static void ip_fit_text(const struct font *f, const char *src,
                        uint32_t max_width, char *out, uint32_t out_len) {
  uint32_t len = 0;
  uint32_t max_chars = 0;
  if (!out || out_len == 0u) return;
  out[0] = '\0';
  if (!f || !src || max_width == 0u || f->glyph_width == 0u) return;
  max_chars = max_width / f->glyph_width;
  if (max_chars == 0u) return;
  while (src[len]) len++;
  if (len <= max_chars) {
    ip_strcpy(out, src, out_len);
    return;
  }
  if (max_chars <= 3u) {
    uint32_t n = max_chars;
    if (n >= out_len) n = out_len - 1u;
    for (uint32_t i = 0; i < n; i++) out[i] = '.';
    out[n] = '\0';
    return;
  }
  {
    uint32_t copy = max_chars - 3u;
    if (copy > out_len - 4u) copy = out_len - 4u;
    for (uint32_t i = 0; i < copy; i++) out[i] = src[i];
    out[copy] = '.';
    out[copy + 1u] = '.';
    out[copy + 2u] = '.';
    out[copy + 3u] = '\0';
  }
}

static void ip_draw_fit(struct gui_surface *s, const struct font *f,
                        int32_t x, int32_t y, uint32_t max_width,
                        const char *text, uint32_t color) {
  char fitted[80];
  ip_fit_text(f, text, max_width, fitted, sizeof(fitted));
  if (fitted[0]) font_draw_string(s, f, x, y, fitted, color);
}

static uint32_t ip_visible_start(uint32_t cursor, uint32_t visible_chars) {
  if (visible_chars == 0u || cursor <= visible_chars) return 0u;
  return cursor - visible_chars;
}

static void ip_visible_text(uint32_t start, uint32_t count, char *out,
                            uint32_t out_len) {
  uint32_t len = ip_strlen(g_p.text);
  uint32_t copied = 0;
  if (!out || out_len == 0u) return;
  out[0] = '\0';
  if (start > len) start = len;
  while (copied < count && copied + 1u < out_len &&
         g_p.text[start + copied]) {
    out[copied] = g_p.secret ? '*' : g_p.text[start + copied];
    copied++;
  }
  out[copied] = '\0';
}

static uint32_t ip_visible_chars_for_width(const struct font *f,
                                           int32_t input_width) {
  uint32_t gw = (f && f->glyph_width) ? f->glyph_width : 8u;
  if (input_width <= 8) return 0u;
  return (uint32_t)(input_width - 8) / gw;
}

static int ip_is_aguas(void) {
  return comp2_theme()->shell_mode == CAPY_SHELL_AGUAS;
}

static void ip_invalidate_input(void) {
  if (!g_p.win) return;
  if (ip_is_aguas()) {
    struct gui_rect rect = {12, 32, g_p.win->surface.width - 24u, 32u};
    compositor_invalidate_rect(g_p.win->id, &rect);
  } else {
    struct gui_rect rect = {8, 24, INLINE_PROMPT_WIDTH - 16u, 18u};
    compositor_invalidate_rect(g_p.win->id, &rect);
  }
}

static void ip_fill_rect(struct gui_surface *s, int32_t x, int32_t y,
                          uint32_t w, uint32_t h, uint32_t color) {
  if (!s) return;
  for (uint32_t r = 0; r < h; r++) {
    int32_t py = y + (int32_t)r;
    if (py < 0 || (uint32_t)py >= s->height) continue;
    uint32_t *line = (uint32_t *)((uint8_t *)s->pixels +
                                  (uint32_t)py * s->pitch);
    for (uint32_t c = 0; c < w; c++) {
      int32_t px = x + (int32_t)c;
      if (px >= 0 && (uint32_t)px < s->width) line[px] = color;
    }
  }
}

static void ip_paint_aguas(struct gui_window *win) {
  const struct gui_theme_v2 *t2 = comp2_theme();
  struct gui_surface *s = &win->surface;
  uint32_t bg = t2->dark_mode ? 0x000F222Cu : 0x00F4FAF9u;
  uint32_t border = t2->dark_mode ? 0x003D6A75u : 0x00B8D5D2u;
  uint32_t field_bg = t2->dark_mode ? 0x00152B36u : 0x00FFFFFFu;
  struct gui_rect full = {0, 0, s->width, s->height};
  struct gui_rect inner = {1, 1, s->width > 2u ? s->width - 2u : s->width,
                           s->height > 2u ? s->height - 2u : s->height};
  struct gui_rect box = {14, 34, s->width > 28u ? s->width - 28u : 120u, 30u};
  char shown[INLINE_PROMPT_TEXT_MAX];
  char prefix[INLINE_PROMPT_TEXT_MAX];
  uint32_t len = ip_strlen(g_p.text);
  uint32_t cur = g_p.cursor > len ? len : g_p.cursor;
  int32_t body_h = (int32_t)comp2_text_line_height(CAPY_FONT_BODY);
  uint32_t cw = 0u;

  win->glass_style = t2->dark_mode ? CAPY_GLASS_DARK : CAPY_GLASS_LIGHT;
  win->bg_color = bg;
  comp2_fill_rounded_rect(s, NULL, &full, IP_AGUAS_R, bg, 255u);
  comp2_stroke_rounded_rect(s, NULL, &full, IP_AGUAS_R, 1u, border, 235u);
  comp2_stroke_rounded_rect(s, NULL, &inner, IP_AGUAS_R - 1u, 1u,
                            0x00FFFFFFu, t2->dark_mode ? 42u : 155u);
  comp2_draw_text_ellipsized(s, NULL, 14, 11, s->width > 28u ? s->width - 28u : 80u,
                             CAPY_FONT_BODY, g_p.title, t2->text_primary, 255u);
  comp2_fill_rounded_rect(s, NULL, &box, 8u, field_bg, 255u);
  comp2_stroke_rounded_rect(s, NULL, &box, 8u, 1u, t2->accent, 225u);

  for (uint32_t i = 0u; i < len && i + 1u < sizeof(shown); ++i) {
    shown[i] = g_p.secret ? '*' : g_p.text[i];
  }
  shown[len < sizeof(shown) ? len : sizeof(shown) - 1u] = '\0';
  for (uint32_t i = 0u; i < cur && i + 1u < sizeof(prefix); ++i) {
    prefix[i] = g_p.secret ? '*' : g_p.text[i];
  }
  prefix[cur < sizeof(prefix) ? cur : sizeof(prefix) - 1u] = '\0';
  cw = comp2_measure_text(CAPY_FONT_BODY, prefix);

  comp2_draw_text_ellipsized(s, &box, box.x + 9,
                             box.y + ((int32_t)box.height - body_h) / 2,
                             box.width > 18u ? box.width - 18u : 60u,
                             CAPY_FONT_BODY, shown, t2->text_primary, 255u);
  {
    int32_t cx = box.x + 9 + (int32_t)cw;
    if (cx > box.x + (int32_t)box.width - 8) cx = box.x + (int32_t)box.width - 8;
    struct gui_rect caret = {cx, box.y + 6, 2u, box.height - 12u};
    comp2_fill_rect_alpha(s, &box, &caret, t2->accent, 255u);
  }
  comp2_draw_text_ellipsized(
      s, NULL, 14, 70, s->width > 28u ? s->width - 28u : 80u,
      CAPY_FONT_CAPTION,
      APP_T("Enter: confirmar  \xc2\xb7  Esc: cancelar",
            "Enter: confirm  \xc2\xb7  Esc: cancel",
            "Enter: confirmar  \xc2\xb7  Esc: cancelar"),
      t2->text_secondary, 255u);
}

static void ip_paint(struct gui_window *win) {
  if (!win || win != g_p.win) return;
  if (ip_is_aguas()) {
    ip_paint_aguas(win);
    return;
  }
#if defined(CAPYOS_HAVE_CAPYUI_WIDGET)
  if (inline_prompt_render_display_list(win, g_p.title, g_p.text, g_p.cursor,
                                        g_p.secret) == 0) return;
#endif
  const struct gui_theme_palette *theme = compositor_theme();
  const struct font *f = font_default();
  struct gui_surface *s = &win->surface;
  if (!f) return;

  /* Fundo. Compositor mascara cantos arredondados. */
  ip_fill_rect(s, 0, 0, s->width, s->height, theme->window_bg);
  /* Faixa accent no topo (4 px) — afirma destaque visual. */
  ip_fill_rect(s, 0, 0, s->width, 4, theme->accent);

  ip_draw_fit(s, f, 8, 8, s->width > 16u ? s->width - 16u : 0u,
              g_p.title, theme->text);

  /* Caixa do input: 1 px border accent_alt + interior accent_alt
   * lighter. Fica 8 .. width-8 horizontal, 26 .. 44 vertical. */
  int32_t bx = 8, by = 24;
  int32_t bw = (int32_t)s->width - 16;
  int32_t bh = 18;
  ip_fill_rect(s, bx, by, bw, bh, theme->terminal_bg);
  ip_fill_rect(s, bx, by, bw, 1, theme->accent_alt);
  ip_fill_rect(s, bx, by + bh - 1, bw, 1, theme->accent_alt);
  ip_fill_rect(s, bx, by, 1, bh, theme->accent_alt);
  ip_fill_rect(s, bx + bw - 1, by, 1, bh, theme->accent_alt);

  uint32_t gw = f->glyph_width ? f->glyph_width : 8u;
  uint32_t visible_chars = (bw > 8 && gw > 0u) ? (uint32_t)(bw - 8) / gw : 0u;
  uint32_t start = ip_visible_start(g_p.cursor, visible_chars);
  char visible[INLINE_PROMPT_TEXT_MAX];
  ip_visible_text(start, visible_chars, visible, sizeof(visible));
  font_draw_string(s, f, bx + 4, by + 4, visible, theme->terminal_fg);
  int32_t cx = bx + 4 + (int32_t)((g_p.cursor - start) * gw);
  if (cx < bx + bw - 2)
    ip_fill_rect(s, cx, by + 3, 1, (uint32_t)bh - 6, theme->accent);

  /* Hint Enter / Esc na base.
   * Etapa F4 i18n (2026-05-03): localizado por sessao. */
  if (s->height > 50u) {
    ip_draw_fit(s, f, 8, 46, s->width > 16u ? s->width - 16u : 0u,
                APP_T("Enter: ok   Esc: cancelar",
                      "Enter: ok   Esc: cancel",
                      "Enter: ok   Esc: cancelar"),
                theme->text_muted);
  }
}

static int inline_prompt_show_mode(const char *title, const char *default_text,
                                   int32_t screen_x, int32_t screen_y,
                                   inline_prompt_submit_fn on_submit,
                                   void *ctx, int secret) {
  inline_prompt_close();
#if defined(CAPYOS_HAVE_CAPYUI_WIDGET)
  inline_prompt_display_list_reset();
#endif
  ip_strcpy(g_p.title, title ? title : "", INLINE_PROMPT_TITLE_MAX);
  ip_strcpy(g_p.text, default_text ? default_text : "",
            INLINE_PROMPT_TEXT_MAX);
  g_p.cursor = ip_strlen(g_p.text);
  g_p.secret = secret ? 1 : 0;
  g_p.on_submit = on_submit;
  g_p.ctx = ctx;
  uint32_t pw = ip_is_aguas() ? IP_AGUAS_W : INLINE_PROMPT_WIDTH;
  uint32_t ph = ip_is_aguas() ? IP_AGUAS_H : INLINE_PROMPT_HEIGHT;
  uint32_t sw = 0u, sh = 0u;
  compositor_screen_size(&sw, &sh);
  if (screen_x < 0) screen_x = 0;
  if (screen_y < 0) screen_y = 0;
  if (sw > pw && screen_x > (int32_t)(sw - pw - 6u)) screen_x = (int32_t)(sw - pw - 6u);
  if (sh > ph && screen_y > (int32_t)(sh - ph - 6u)) screen_y = (int32_t)(sh - ph - 6u);
  g_p.win = compositor_create_window("Prompt", screen_x, screen_y, pw, ph);
  if (!g_p.win) {
    g_p.on_submit = NULL;
    g_p.ctx = NULL;
    g_p.secret = 0;
    return -1;
  }
  g_p.win->decorated = 0;
  g_p.win->movable = 0;
  g_p.win->resizable = 0;
  if (ip_is_aguas()) {
    const struct gui_theme_v2 *t2 = comp2_theme();
    g_p.win->corner_radius = IP_AGUAS_R;
    g_p.win->glass_style = t2->dark_mode ? CAPY_GLASS_DARK : CAPY_GLASS_LIGHT;
    g_p.win->border_color = t2->dark_mode ? 0x003D6A75u : 0x00B8D5D2u;
    g_p.win->bg_color = t2->dark_mode ? 0x000F222Cu : 0x00F4FAF9u;
  } else {
    g_p.win->corner_radius = 6;
    g_p.win->border_color = compositor_theme()->accent;
    g_p.win->bg_color = compositor_theme()->window_bg;
  }
  g_p.win->z_order = COMPOSITOR_MAX_WINDOWS + 7;
  g_p.win->user_data = NULL;
  g_p.win->on_paint = ip_paint;
  compositor_show_window(g_p.win->id);
  compositor_focus_window(g_p.win->id);
  return 0;
}

int inline_prompt_show(const char *title, const char *default_text,
                       int32_t screen_x, int32_t screen_y,
                       inline_prompt_submit_fn on_submit, void *ctx) {
  return inline_prompt_show_mode(title, default_text, screen_x, screen_y,
                                 on_submit, ctx, 0);
}

int inline_prompt_show_secret(const char *title, const char *default_text,
                              int32_t screen_x, int32_t screen_y,
                              inline_prompt_submit_fn on_submit, void *ctx) {
  return inline_prompt_show_mode(title, default_text, screen_x, screen_y,
                                 on_submit, ctx, 1);
}

void inline_prompt_close(void) {
  if (g_p.win) {
    compositor_destroy_window(g_p.win->id);
    g_p.win = NULL;
  }
  g_p.title[0] = '\0';
  ip_zero(g_p.text, INLINE_PROMPT_TEXT_MAX);
  g_p.cursor = 0;
  g_p.secret = 0;
  g_p.on_submit = NULL;
  g_p.ctx = NULL;
  comp2_blur_cache_invalidate_all();
#if defined(CAPYOS_HAVE_CAPYUI_WIDGET)
  inline_prompt_display_list_reset();
#endif
}

int inline_prompt_is_open(void) {
  return g_p.win != NULL;
}

int inline_prompt_handle_key(uint32_t keycode, char ch) {
  if (!g_p.win) return 0;

  /* Esc -> cancela sem callback. */
  if (ch == 0x1B || keycode == 0x1B) {
    inline_prompt_close();
    return 1;
  }
  /* Enter -> submit. */
  if (ch == '\n' || ch == '\r') {
    inline_prompt_submit_fn cb = g_p.on_submit;
    void *cb_ctx = g_p.ctx;
    char snap[INLINE_PROMPT_TEXT_MAX];
    ip_strcpy(snap, g_p.text, INLINE_PROMPT_TEXT_MAX);
    inline_prompt_close();
    if (cb) cb(snap, cb_ctx);
    ip_zero(snap, INLINE_PROMPT_TEXT_MAX);
    return 1;
  }
  /* Backspace (UTF-8 aware). */
  if (ch == '\b' || keycode == '\b') {
    if (g_p.cursor > 0u) {
      uint32_t len = ip_strlen(g_p.text);
      uint32_t start = g_p.cursor - 1u;
      if (g_p.cursor <= len) {
        while (start > 0u && ((uint8_t)g_p.text[start] & 0xC0u) == 0x80u) start--;
        uint32_t drop = g_p.cursor - start;
        for (uint32_t i = start; i + drop <= len; ++i) {
          g_p.text[i] = g_p.text[i + drop];
        }
        g_p.cursor = start;
      }
    }
    ip_invalidate_input();
    return 1;
  }
  if (keycode == KEY_LEFT) {
    if (g_p.cursor > 0u) {
      g_p.cursor--;
      while (g_p.cursor > 0u && ((uint8_t)g_p.text[g_p.cursor] & 0xC0u) == 0x80u) {
        g_p.cursor--;
      }
    }
    ip_invalidate_input();
    return 1;
  }
  if (keycode == KEY_RIGHT) {
    uint32_t len = ip_strlen(g_p.text);
    if (g_p.cursor < len) {
      g_p.cursor++;
      while (g_p.cursor < len && ((uint8_t)g_p.text[g_p.cursor] & 0xC0u) == 0x80u) {
        g_p.cursor++;
      }
    }
    ip_invalidate_input();
    return 1;
  }
  if (keycode == KEY_HOME) {
    g_p.cursor = 0;
    ip_invalidate_input();
    return 1;
  }
  if (keycode == KEY_END) {
    g_p.cursor = ip_strlen(g_p.text);
    ip_invalidate_input();
    return 1;
  }
  if (keycode == KEY_DELETE) {
    uint32_t len = ip_strlen(g_p.text);
    if (g_p.cursor < len) {
      uint32_t end = g_p.cursor + 1u;
      while (end < len && ((uint8_t)g_p.text[end] & 0xC0u) == 0x80u) end++;
      uint32_t drop = end - g_p.cursor;
      for (uint32_t i = g_p.cursor; i + drop <= len; ++i) {
        g_p.text[i] = g_p.text[i + drop];
      }
    }
    ip_invalidate_input();
    return 1;
  }
  if (ch == 0x15) { /* Ctrl+U: clear field */
    g_p.text[0] = '\0';
    g_p.cursor = 0u;
    ip_invalidate_input();
    return 1;
  }
  /* Printable ASCII or CP850 accented character -> insert UTF-8 at cursor. */
  if (keycode < 0x100u && ch != 0) {
    char u8[4];
    unsigned n = keyboard_compose_cp850_to_utf8((unsigned char)ch, u8);
    if (n > 0u) {
      uint32_t len = ip_strlen(g_p.text);
      if (len + n < INLINE_PROMPT_TEXT_MAX) {
        for (uint32_t i = len; i >= g_p.cursor; --i) {
          g_p.text[i + n] = g_p.text[i];
          if (i == 0u) break;
        }
        for (unsigned k = 0u; k < n; ++k) {
          g_p.text[g_p.cursor + k] = u8[k];
        }
        g_p.cursor += n;
        g_p.text[len + n] = '\0';
      }
      ip_invalidate_input();
      return 1;
    }
  }
  /* Outras teclas sao absorvidas pelo prompt sem efeito. */
  return 1;
}

int inline_prompt_handle_click(int32_t screen_x, int32_t screen_y) {
  if (!g_p.win) return 0;
  int32_t px = g_p.win->frame.x;
  int32_t py = g_p.win->frame.y;
  uint32_t pw = g_p.win->frame.width;
  uint32_t ph = g_p.win->frame.height;
  if (screen_x < px || screen_x >= px + (int32_t)pw ||
      screen_y < py || screen_y >= py + (int32_t)ph) {
    inline_prompt_close();
    return 1;
  }
  {
    int32_t lx = screen_x - px;
    int32_t ly = screen_y - py;
    if (ip_is_aguas()) {
      int32_t bx = 14, by = 34, bw = (int32_t)pw - 28, bh = 30;
      if (lx >= bx && lx < bx + bw && ly >= by && ly < by + bh) {
        g_p.cursor = ip_strlen(g_p.text);
        ip_invalidate_input();
      }
      return 1;
    }
    int32_t bx = 8, by = 24;
    int32_t bw = (int32_t)pw - 16;
    int32_t bh = 18;
    if (lx >= bx && lx < bx + bw && ly >= by && ly < by + bh) {
      const struct font *f = font_default();
      uint32_t gw = (f && f->glyph_width) ? f->glyph_width : 8u;
      uint32_t visible_chars = ip_visible_chars_for_width(f, bw);
      uint32_t start = ip_visible_start(g_p.cursor, visible_chars);
      int32_t rel = lx - (bx + 4);
      uint32_t col = 0u;
      uint32_t len = ip_strlen(g_p.text);
      if (rel > 0) col = (uint32_t)(rel + (int32_t)(gw / 2u)) / gw;
      g_p.cursor = start + col;
      if (g_p.cursor > len) g_p.cursor = len;
      ip_invalidate_input();
    }
  }
  return 1;
}

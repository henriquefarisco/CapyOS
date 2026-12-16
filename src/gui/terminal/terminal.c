#include "gui/terminal.h"
#include <stddef.h>

#if defined(CAPYOS_HAVE_CAPYUI_WIDGET)
int terminal_render_display_list(struct terminal *term);
void terminal_display_list_reset(void);
#endif

static void term_memset(void *dst, int val, size_t len) {
  uint8_t *d = (uint8_t *)dst; for (size_t i = 0; i < len; i++) d[i] = (uint8_t)val;
}

static uint32_t terminal_inner_pad(const struct gui_window *win) {
  return (win && win->glass_style != 0u && win->frame.width >= 320u &&
          win->frame.height >= 160u)
             ? 14u
             : 0u;
}

void terminal_init(struct terminal *term, struct gui_window *win) {
  uint32_t glyph_width = FONT_GLYPH_WIDTH;
  uint32_t glyph_height = FONT_GLYPH_HEIGHT;
  uint32_t pad = terminal_inner_pad(win);
  if (!term) return;
  term_memset(term, 0, sizeof(*term));
  term->window = win;
  term->font = font_default();
  if (term->font) {
    if (term->font->glyph_width != 0) glyph_width = term->font->glyph_width;
    if (term->font->glyph_height != 0) glyph_height = term->font->glyph_height;
  }
  term->fg_color = 0xCCCCCC;
  term->fg_base_color = term->fg_color;
  term->bg_color = 0x1A1A2E;
  term->default_fg = 0xCCCCCC;
  term->default_bg = 0x1A1A2E;
  term->ansi_state = 0;
  term->ansi_len = 0;
  term->cursor_visible = 1;
  term->cursor_blink = 1;
  term->echo = 1;

  if (win && term->font) {
    uint32_t usable_w = win->frame.width > pad * 2u ? win->frame.width - pad * 2u : win->frame.width;
    uint32_t usable_h = win->frame.height > pad * 2u ? win->frame.height - pad * 2u : win->frame.height;
    term->cols = glyph_width ? (usable_w / glyph_width) : 80;
    term->rows = glyph_height ? (usable_h / glyph_height) : 25;
    if (term->cols > TERM_MAX_COLS) term->cols = TERM_MAX_COLS;
    if (term->rows > TERM_MAX_ROWS) term->rows = TERM_MAX_ROWS;
  } else {
    term->cols = 80;
    term->rows = 25;
  }

  if (term->cols == 0) term->cols = 80;
  if (term->rows == 0) term->rows = 25;

  for (uint32_t r = 0; r < term->rows; r++) {
    for (uint32_t c = 0; c < term->cols; c++) {
      term->cells[r][c].ch = ' ';
      term->cells[r][c].fg = term->fg_color;
      term->cells[r][c].bg = term->bg_color;
      term->cells[r][c].attrs = 0;
    }
  }
#if defined(CAPYOS_HAVE_CAPYUI_WIDGET)
  terminal_display_list_reset();
#endif
}

static void terminal_scroll_line(struct terminal *term) {
  if (term->scrollback_lines < TERM_SCROLLBACK) {
    for (uint32_t c = 0; c < term->cols; c++)
      term->scrollback[term->scrollback_lines][c] = term->cells[0][c];
    term->scrollback_lines++;
  } else {
    for (uint32_t r = 0; r < TERM_SCROLLBACK - 1; r++)
      for (uint32_t c = 0; c < term->cols; c++)
        term->scrollback[r][c] = term->scrollback[r + 1][c];
    for (uint32_t c = 0; c < term->cols; c++)
      term->scrollback[TERM_SCROLLBACK - 1][c] = term->cells[0][c];
  }

  for (uint32_t r = 0; r < term->rows - 1; r++)
    for (uint32_t c = 0; c < term->cols; c++)
      term->cells[r][c] = term->cells[r + 1][c];

  for (uint32_t c = 0; c < term->cols; c++) {
    term->cells[term->rows - 1][c].ch = ' ';
    term->cells[term->rows - 1][c].fg = term->fg_color;
    term->cells[term->rows - 1][c].bg = term->bg_color;
    term->cells[term->rows - 1][c].attrs = term->attrs;
  }
}

static const uint32_t ansi_colors[8] = {
  0x00000000, 0x00CC3333, 0x0033CC33, 0x00CCCC33,
  0x003333CC, 0x00CC33CC, 0x0033CCCC, 0x00CCCCCC,
};

#define TERMINAL_ATTR_BOLD 0x01u
#define TERMINAL_ATTR_DIM 0x02u

static uint32_t ansi_brighten(uint32_t color) {
  return color | 0x00404040;
}

static uint32_t ansi_dim(uint32_t color) {
  return (color & 0x00FEFEFEu) >> 1;
}

static uint32_t ansi_apply_intensity(struct terminal *term, uint32_t color) {
  if (term->attrs & TERMINAL_ATTR_DIM) color = ansi_dim(color);
  if (term->attrs & TERMINAL_ATTR_BOLD) color = ansi_brighten(color);
  return color;
}

static void ansi_apply_sgr(struct terminal *term, int code) {
  if (code == 0) {
    term->fg_base_color = term->default_fg;
    term->fg_color = term->fg_base_color;
    term->bg_color = term->default_bg;
    term->attrs = 0u;
  }
  else if (code == 1) {
    /* bold — brighten fg */
    term->attrs |= TERMINAL_ATTR_BOLD;
    term->fg_color = ansi_apply_intensity(term, term->fg_base_color);
  }
  else if (code == 2) {
    term->attrs |= TERMINAL_ATTR_DIM;
    term->fg_color = ansi_apply_intensity(term, term->fg_base_color);
  }
  else if (code == 22) {
    term->attrs &= (uint8_t)~(TERMINAL_ATTR_BOLD | TERMINAL_ATTR_DIM);
    term->fg_color = ansi_apply_intensity(term, term->fg_base_color);
  }
  else if (code >= 30 && code <= 37) {
    term->fg_base_color = ansi_colors[code - 30];
    term->fg_color = ansi_apply_intensity(term, term->fg_base_color);
  }
  else if (code == 39) {
    term->fg_base_color = term->default_fg;
    term->fg_color = ansi_apply_intensity(term, term->fg_base_color);
  }
  else if (code >= 90 && code <= 97) {
    term->fg_base_color = ansi_brighten(ansi_colors[code - 90]);
    term->fg_color = ansi_apply_intensity(term, term->fg_base_color);
  }
  else if (code >= 40 && code <= 47) { term->bg_color = ansi_colors[code - 40]; }
  else if (code >= 100 && code <= 107) { term->bg_color = ansi_brighten(ansi_colors[code - 100]); }
  else if (code == 49) { term->bg_color = term->default_bg; }
}

static void ansi_process(struct terminal *term) {
  int val = 0;
  for (int i = 0; i < term->ansi_len; i++) {
    char ch = term->ansi_buf[i];
    if (ch >= '0' && ch <= '9') {
      val = val * 10 + (ch - '0');
    } else if (ch == ';' || ch == 'm') {
      ansi_apply_sgr(term, val);
      val = 0;
    }
  }
}

void terminal_write_char(struct terminal *term, char c) {
  if (!term) return;

  /* ANSI escape sequence state machine */
  if (term->ansi_state == 1) {
    if (c == '[') { term->ansi_state = 2; term->ansi_len = 0; return; }
    term->ansi_state = 0;
  } else if (term->ansi_state == 2) {
    if ((c >= '0' && c <= '9') || c == ';') {
      if (term->ansi_len < 15) term->ansi_buf[term->ansi_len++] = c;
      return;
    }
    if (c == 'm') {
      term->ansi_buf[term->ansi_len++] = 'm';
      ansi_process(term);
      term->ansi_state = 0;
      return;
    }
    term->ansi_state = 0;
    return;
  }
  if (c == '\x1B') { term->ansi_state = 1; return; }

  if (c == '\n') {
    term->cursor_x = 0;
    term->cursor_y++;
    if (term->cursor_y >= term->rows) {
      terminal_scroll_line(term);
      term->cursor_y = term->rows - 1;
    }
    return;
  }
  if (c == '\r') { term->cursor_x = 0; return; }
  if (c == '\t') {
    uint32_t next = ((term->cursor_x / TERM_TAB_SIZE) + 1) * TERM_TAB_SIZE;
    while (term->cursor_x < next && term->cursor_x < term->cols)
      terminal_write_char(term, ' ');
    return;
  }
  if (c == '\b') {
    if (term->cursor_x > 0) term->cursor_x--;
    return;
  }

  if (term->cursor_x >= term->cols) {
    term->cursor_x = 0;
    term->cursor_y++;
    if (term->cursor_y >= term->rows) {
      terminal_scroll_line(term);
      term->cursor_y = term->rows - 1;
    }
  }

  term->cells[term->cursor_y][term->cursor_x].ch = c;
  term->cells[term->cursor_y][term->cursor_x].fg = term->fg_color;
  term->cells[term->cursor_y][term->cursor_x].bg = term->bg_color;
  term->cells[term->cursor_y][term->cursor_x].attrs = term->attrs;
  term->cursor_x++;
}

void terminal_write(struct terminal *term, const char *data, size_t len) {
  for (size_t i = 0; i < len; i++) terminal_write_char(term, data[i]);
}

void terminal_write_string(struct terminal *term, const char *str) {
  if (!str) return;
  while (*str) terminal_write_char(term, *str++);
}

void terminal_clear(struct terminal *term) {
  if (!term) return;
  for (uint32_t r = 0; r < term->rows; r++) {
    for (uint32_t c = 0; c < term->cols; c++) {
      term->cells[r][c].ch = ' ';
      term->cells[r][c].fg = term->fg_color;
      term->cells[r][c].bg = term->bg_color;
      term->cells[r][c].attrs = term->attrs;
    }
  }
  term->cursor_x = 0;
  term->cursor_y = 0;
}

void terminal_scroll_up(struct terminal *term, uint32_t lines) {
  if (!term) return;
  if (term->scroll_offset + lines > term->scrollback_lines)
    term->scroll_offset = term->scrollback_lines;
  else
    term->scroll_offset += lines;
}

void terminal_scroll_down(struct terminal *term, uint32_t lines) {
  if (!term) return;
  if (lines > term->scroll_offset) term->scroll_offset = 0;
  else term->scroll_offset -= lines;
}

void terminal_set_cursor(struct terminal *term, uint32_t x, uint32_t y) {
  if (!term) return;
  if (x < term->cols) term->cursor_x = x;
  if (y < term->rows) term->cursor_y = y;
}

void terminal_set_color(struct terminal *term, uint32_t fg, uint32_t bg) {
  if (!term) return;
  term->fg_base_color = fg;
  term->fg_color = ansi_apply_intensity(term, term->fg_base_color);
  term->bg_color = bg;
}

/* Scrollback-aware view: with scroll_offset == N, the top N visible rows come
 * from the tail of the scrollback ring and the remainder from the live cells.
 * scroll_offset is already clamped to scrollback_lines by terminal_scroll_up,
 * so `scrollback_lines - off + row` never underflows. */
const struct terminal_cell *terminal_view_cell(const struct terminal *term,
                                               uint32_t row, uint32_t col) {
  uint32_t off;
  if (!term || row >= term->rows || col >= term->cols) return 0;
  off = term->scroll_offset;
  if (off > term->scrollback_lines) off = term->scrollback_lines;
  if (row < off) {
    return &term->scrollback[term->scrollback_lines - off + row][col];
  }
  return &term->cells[row - off][col];
}

void terminal_paint(struct terminal *term) {
  if (!term || !term->window || !term->font) return;
#if defined(CAPYOS_HAVE_CAPYUI_WIDGET)
  if (terminal_render_display_list(term) == 0) return;
#endif
  struct gui_surface *s = &term->window->surface;

  uint32_t gw = term->font->glyph_width;
  uint32_t gh = term->font->glyph_height;
  uint32_t pad = terminal_inner_pad(term->window);
  uint32_t base_bg = term->window->bg_color ? term->window->bg_color : term->default_bg;

  if (pad > 0u) {
    for (uint32_t y = 0; y < s->height; y++) {
      uint32_t *line = (uint32_t *)((uint8_t *)s->pixels + y * s->pitch);
      for (uint32_t x = 0; x < s->width; x++) line[x] = base_bg;
    }
  }

  for (uint32_t r = 0; r < term->rows; r++) {
    for (uint32_t c = 0; c < term->cols; c++) {
      int32_t px = (int32_t)(pad + c * gw);
      int32_t py = (int32_t)(pad + r * gh);

      const struct terminal_cell *cell = terminal_view_cell(term, r, c);
      if (!cell) continue;

      for (uint32_t y = 0; y < gh; y++) {
        int32_t dy = py + (int32_t)y;
        if (dy < 0 || (uint32_t)dy >= s->height) continue;
        uint32_t *line = (uint32_t *)((uint8_t *)s->pixels + dy * s->pitch);
        for (uint32_t x = 0; x < gw; x++) {
          int32_t dx = px + (int32_t)x;
          if (dx >= 0 && (uint32_t)dx < s->width) line[dx] = cell->bg;
        }
      }

      if (cell->ch != ' ')
        font_draw_char(s, term->font, px, py, cell->ch, cell->fg);
    }
  }

  if (term->cursor_visible && term->scroll_offset == 0) {
    int32_t cx = (int32_t)(pad + term->cursor_x * gw);
    if (pad > 0u) {
      uint32_t ch_h = gh > 2u ? gh - 2u : gh;
      for (uint32_t y = 0u; y < ch_h; y++) {
        int32_t dy = (int32_t)(pad + term->cursor_y * gh + 1u + y);
        if (dy < 0 || (uint32_t)dy >= s->height) continue;
        uint32_t *line = (uint32_t *)((uint8_t *)s->pixels + (uint32_t)dy * s->pitch);
        for (uint32_t x = 0u; x < gw; x++) {
          int32_t dx = cx + (int32_t)x;
          if (dx >= 0 && (uint32_t)dx < s->width) line[dx] = 0x00FFFFFFu;
        }
      }
    } else {
      int32_t cy = (int32_t)(term->cursor_y * gh + gh - 2);
      for (uint32_t x = 0; x < gw; x++) {
        int32_t dx = cx + (int32_t)x;
        if (dx >= 0 && (uint32_t)dx < s->width && cy >= 0 && (uint32_t)cy < s->height) {
          uint32_t *line = (uint32_t *)((uint8_t *)s->pixels + cy * s->pitch);
          line[dx] = term->fg_color;
        }
      }
    }
  }
}

void terminal_handle_key(struct terminal *term, uint32_t keycode, char ch) {
  if (!term) return;
  (void)keycode;

  /* Typing snaps the view back to the live screen (standard terminal
   * behavior): otherwise the user edits a line they cannot see. */
  if (ch != 0) term->scroll_offset = 0;

  if (ch == '\b') {
    if (term->input_pos > 0) {
      term->input_pos--;
      term->input_len--;
      if (term->echo) terminal_write_char(term, '\b');
    }
    return;
  }

  if (ch == '\n' || ch == '\r') {
    term->input_buf[term->input_len] = '\0';
    if (term->echo) terminal_write_char(term, '\n');
    if (term->output_callback)
      term->output_callback(term, term->input_buf, term->input_len);
    term->input_len = 0;
    term->input_pos = 0;
    return;
  }

  if (ch >= 32 && ch < 127 && term->input_len < TERM_INPUT_BUF - 1) {
    term->input_buf[term->input_len++] = ch;
    term->input_pos++;
    if (term->echo) terminal_write_char(term, ch);
  }
}

void terminal_handle_mouse_scroll(struct terminal *term, int delta) {
  if (!term) return;
  if (delta > 0) terminal_scroll_up(term, (uint32_t)delta);
  else if (delta < 0) terminal_scroll_down(term, (uint32_t)(-delta));
}

size_t terminal_read_line(struct terminal *term, char *buf, size_t maxlen) {
  (void)term; (void)buf; (void)maxlen;
  return 0;
}

void terminal_set_output_callback(struct terminal *term,
                                   void (*cb)(struct terminal *, const char *, size_t),
                                   void *user_data) {
  if (!term) return;
  term->output_callback = cb;
  term->user_data = user_data;
}

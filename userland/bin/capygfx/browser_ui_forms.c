/*
 * userland/bin/capygfx/browser_ui_forms.c — Interactive form controls and
 * Navegador Capy overflow menu popover. Pure freestanding C (<= 500 lines).
 */
#include "browser_ui_forms.h"

#include "drivers/input/keyboard_layout.h"

extern const uint8_t font8x8_basic[128][8];

static char fm_lower(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static int fm_eq_ci(const char *a, const char *b) {
  size_t i = 0u;
  if (!a || !b) return 0;
  while (a[i] && b[i]) {
    if (fm_lower(a[i]) != fm_lower(b[i])) return 0;
    i++;
  }
  return a[i] == '\0' && b[i] == '\0';
}

static int fm_eq_ci_range(const char *s, size_t len, const char *lit) {
  size_t i = 0u;
  if (!s || !lit) return 0;
  while (i < len && lit[i]) {
    if (fm_lower(s[i]) != fm_lower(lit[i])) return 0;
    i++;
  }
  return i == len && lit[i] == '\0';
}

static size_t fm_append(char *dst, size_t cap, size_t pos, const char *s,
                        size_t len) {
  size_t i;
  for (i = 0u; i < len && pos + 1u < cap; ++i) dst[pos++] = s[i];
  if (pos < cap) dst[pos] = '\0';
  return pos;
}

static char fm_hex(unsigned int v) {
  return (v < 10u) ? (char)('0' + v) : (char)('A' + (v - 10u));
}

static size_t fm_append_urlencoded(char *dst, size_t cap, size_t pos,
                                   const char *s, size_t len) {
  size_t i;
  for (i = 0u; i < len && pos + 4u < cap; ++i) {
    unsigned char c = (unsigned char)s[i];
    if (c == ' ') {
      dst[pos++] = '+';
    } else if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
               (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' ||
               c == '~') {
      dst[pos++] = (char)c;
    } else {
      dst[pos++] = '%';
      dst[pos++] = fm_hex((c >> 4u) & 0x0Fu);
      dst[pos++] = fm_hex(c & 0x0Fu);
    }
  }
  if (pos < cap) dst[pos] = '\0';
  return pos;
}

void browser_forms_reset(struct browser_form_state *st) {
  if (!st) return;
  st->focused_dom_node = CAPY_DOM_NONE;
  st->text[0] = '\0';
  st->len = 0u;
  st->cursor = 0u;
  st->last_url[0] = '\0';
}

static size_t fm_find_enclosing_form(const struct capy_dom_doc *dom,
                                     size_t node_idx) {
  size_t cur = node_idx;
  size_t hops = 0u;
  if (!dom) return CAPY_DOM_NONE;
  while (cur != CAPY_DOM_NONE && cur < dom->node_count && hops++ < 64u) {
    const struct capy_dom_node *n = &dom->nodes[cur];
    if (n->type == CAPY_DOM_ELEMENT && fm_eq_ci(n->name, "form")) return cur;
    cur = n->parent;
  }
  return CAPY_DOM_NONE;
}

static void fm_sync_focused_to_dom(const struct browser_form_state *st,
                                   struct capy_dom_doc *dom) {
  if (!st || !dom || st->focused_dom_node == CAPY_DOM_NONE) return;
  (void)capy_dom_set_attr(dom, st->focused_dom_node, "value", 5u, st->text,
                          st->len);
}

static void fm_collect_subtree(const struct capy_dom_doc *dom, size_t root,
                               const struct browser_form_state *st,
                               char *encoded, size_t enc_cap, size_t *enc_pos,
                               int *first_field, size_t depth) {
  size_t child;
  if (!dom || root >= dom->node_count || depth > 32u) return;
  child = dom->nodes[root].first_child;
  while (child != CAPY_DOM_NONE && child < dom->node_count) {
    const struct capy_dom_node *n = &dom->nodes[child];
    if (n->type == CAPY_DOM_ELEMENT) {
      if (fm_eq_ci(n->name, "input") || fm_eq_ci(n->name, "textarea")) {
        size_t noff = 0u, nlen = 0u, toff = 0u, tlen = 0u;
        int skip = 0;
        if (capy_dom_find_attr(dom, n, "type", &toff, &tlen)) {
          if (fm_eq_ci_range(dom->strings + toff, tlen, "submit") ||
              fm_eq_ci_range(dom->strings + toff, tlen, "button") ||
              fm_eq_ci_range(dom->strings + toff, tlen, "reset"))
            skip = 1;
        }
        if (!skip && capy_dom_find_attr(dom, n, "name", &noff, &nlen) &&
            nlen > 0u) {
          const char *val = "";
          size_t vlen = 0u;
          if (st && st->focused_dom_node == child) {
            val = st->text;
            vlen = st->len;
          } else {
            size_t voff = 0u;
            if (capy_dom_find_attr(dom, n, "value", &voff, &vlen))
              val = dom->strings + voff;
          }
          if (!*first_field && *enc_pos + 1u < enc_cap)
            encoded[(*enc_pos)++] = '&';
          *enc_pos = fm_append_urlencoded(encoded, enc_cap, *enc_pos,
                                          dom->strings + noff, nlen);
          if (*enc_pos + 1u < enc_cap) encoded[(*enc_pos)++] = '=';
          *enc_pos = fm_append_urlencoded(encoded, enc_cap, *enc_pos, val, vlen);
          *first_field = 0;
        }
      }
      fm_collect_subtree(dom, child, st, encoded, enc_cap, enc_pos, first_field,
                         depth + 1u);
    }
    child = n->next_sibling;
  }
}

static int fm_submit_form(struct browser_form_state *st,
                          struct capy_dom_doc *dom, size_t trigger_dom_node,
                          const char *base_url, char *out_url,
                          size_t out_url_cap, char *out_post_body,
                          size_t out_post_cap, int *out_is_post) {
  size_t form_idx;
  char action_raw[BROWSER_NAVIGATION_URL_MAX];
  char resolved[BROWSER_NAVIGATION_URL_MAX];
  char encoded[BROWSER_FORM_POST_MAX];
  size_t enc_pos = 0u;
  int first_field = 1;
  int is_post = 0;
  size_t aoff = 0u, alen = 0u, moff = 0u, mlen = 0u;

  if (!dom || !out_url || out_url_cap == 0u || !out_is_post) return 0;
  fm_sync_focused_to_dom(st, dom);
  form_idx = fm_find_enclosing_form(dom, trigger_dom_node);
  if (form_idx == CAPY_DOM_NONE && st && st->focused_dom_node != CAPY_DOM_NONE)
    form_idx = fm_find_enclosing_form(dom, st->focused_dom_node);
  if (form_idx == CAPY_DOM_NONE) return 0;

  action_raw[0] = '\0';
  if (capy_dom_find_attr(dom, &dom->nodes[form_idx], "action", &aoff, &alen) &&
      alen > 0u) {
    (void)fm_append(action_raw, sizeof(action_raw), 0u, dom->strings + aoff,
                    alen);
  }
  if (capy_dom_find_attr(dom, &dom->nodes[form_idx], "method", &moff, &mlen) &&
      fm_eq_ci_range(dom->strings + moff, mlen, "post")) {
    is_post = 1;
  }

  if (action_raw[0] == '\0') {
    if (!base_url || !base_url[0]) return 0;
    (void)fm_append(resolved, sizeof(resolved), 0u, base_url,
                    sizeof(resolved) - 1u);
  } else if (browser_navigation_resolve_redirect(base_url, action_raw, resolved,
                                                 sizeof(resolved)) < 0) {
    if (browser_navigation_normalize_input(action_raw, resolved,
                                           sizeof(resolved)) < 0)
      return 0;
  }

  encoded[0] = '\0';
  fm_collect_subtree(dom, form_idx, st, encoded, sizeof(encoded), &enc_pos,
                     &first_field, 0u);

  *out_is_post = is_post;
  if (is_post) {
    size_t rlen = 0u;
    while (resolved[rlen]) rlen++;
    (void)fm_append(out_url, out_url_cap, 0u, resolved, rlen);
    if (out_post_body && out_post_cap > 0u)
      (void)fm_append(out_post_body, out_post_cap, 0u, encoded, enc_pos);
    return 1;
  }

  /* GET: append ?encoded (or &encoded if action already has query). */
  {
    size_t pos = 0u, rlen = 0u;
    int has_q = 0;
    while (resolved[rlen]) {
      if (resolved[rlen] == '?') has_q = 1;
      rlen++;
    }
    pos = fm_append(out_url, out_url_cap, 0u, resolved, rlen);
    if (enc_pos > 0u) {
      pos = fm_append(out_url, out_url_cap, pos, has_q ? "&" : "?", 1u);
      (void)fm_append(out_url, out_url_cap, pos, encoded, enc_pos);
    }
    if (out_post_body && out_post_cap > 0u) out_post_body[0] = '\0';
  }
  return 1;
}

int browser_forms_mouse_down(struct browser_form_state *st,
                             struct capy_dom_doc *dom,
                             const struct capy_dl *dl, const char *base_url,
                             int32_t mouse_x, int32_t mouse_y, uint32_t page_y,
                             int32_t scroll_y, uint32_t cell_w, uint32_t cell_h,
                             char *out_url, size_t out_url_cap,
                             char *out_post_body, size_t out_post_cap,
                             int *out_is_post) {
  size_t i;
  if (!st || !dom || !dl || mouse_y < (int32_t)page_y || cell_w == 0u ||
      cell_h == 0u)
    return 0;
  for (i = dl->node_count; i > 0u; --i) {
    const struct capy_dl_node *nd = &dl->nodes[i - 1u];
    int64_t x0, y0, w, h;
    if (nd->kind != CAPY_DL_INPUT && nd->kind != CAPY_DL_BUTTON) continue;
    if (nd->kind == CAPY_DL_INPUT &&
        (nd->media_flags & CAPY_DL_INPUT_HIDDEN) != 0u)
      continue;
    x0 = (int64_t)nd->x * (int64_t)cell_w;
    y0 = (int64_t)page_y + (int64_t)nd->y * (int64_t)cell_h - (int64_t)scroll_y;
    w = (int64_t)(nd->width > 0 ? nd->width
                                : (nd->kind == CAPY_DL_INPUT ? 28 : 12)) *
        (int64_t)cell_w;
    h = (int64_t)(nd->height > 0 ? nd->height : 2) * (int64_t)cell_h;
    if (h < 22) h = 22;
    if ((int64_t)mouse_x < x0 || (int64_t)mouse_x >= x0 + w ||
        (int64_t)mouse_y < y0 || (int64_t)mouse_y >= y0 + h)
      continue;

    if (nd->kind == CAPY_DL_BUTTON) {
      if (fm_submit_form(st, dom, nd->dom_node, base_url, out_url, out_url_cap,
                         out_post_body, out_post_cap, out_is_post))
        return 2;
      return 0;
    }
    /* Focus INPUT and load existing text. */
    fm_sync_focused_to_dom(st, dom);
    st->focused_dom_node = nd->dom_node;
    st->text[0] = '\0';
    st->len = 0u;
    if (nd->dom_node != CAPY_DOM_NONE && nd->dom_node < dom->node_count) {
      size_t voff = 0u, vlen = 0u;
      if (capy_dom_find_attr(dom, &dom->nodes[nd->dom_node], "value", &voff,
                             &vlen) &&
          vlen > 0u) {
        st->len = fm_append(st->text, sizeof(st->text), 0u,
                            dom->strings + voff, vlen);
      }
    }
    st->cursor = st->len;
    return 1;
  }
  fm_sync_focused_to_dom(st, dom);
  st->focused_dom_node = CAPY_DOM_NONE;
  return 0;
}

int browser_forms_key(struct browser_form_state *st, struct capy_dom_doc *dom,
                      const struct capy_dl *dl, const char *base_url,
                      uint32_t keycode, char *out_url, size_t out_url_cap,
                      char *out_post_body, size_t out_post_cap,
                      int *out_is_post) {
  size_t i;
  (void)dl;
  if (!st || st->focused_dom_node == CAPY_DOM_NONE) return 0;
  if (keycode == 0x1bu) {
    fm_sync_focused_to_dom(st, dom);
    st->focused_dom_node = CAPY_DOM_NONE;
    return 1;
  }
  if (keycode == '\r' || keycode == '\n') {
    if (fm_submit_form(st, dom, st->focused_dom_node, base_url, out_url,
                       out_url_cap, out_post_body, out_post_cap, out_is_post))
      return 2;
    return 1;
  }
  if (keycode == KEY_LEFT) {
    if (st->cursor > 0u) st->cursor--;
    return 1;
  }
  if (keycode == KEY_RIGHT) {
    if (st->cursor < st->len) st->cursor++;
    return 1;
  }
  if (keycode == KEY_HOME) {
    st->cursor = 0u;
    return 1;
  }
  if (keycode == KEY_END) {
    st->cursor = st->len;
    return 1;
  }
  if (keycode == '\b' || keycode == 0x7fu) {
    if (st->cursor > 0u) {
      size_t del = 1u;
      while (del < st->cursor &&
             (((unsigned char)st->text[st->cursor - del] & 0xC0u) == 0x80u)) {
        del++;
      }
      for (i = st->cursor; i <= st->len; ++i)
        st->text[i - del] = st->text[i];
      st->cursor -= del;
      st->len -= del;
      fm_sync_focused_to_dom(st, dom);
    }
    return 1;
  }
  if (keycode == KEY_DELETE) {
    if (st->cursor < st->len) {
      size_t del = 1u;
      while (st->cursor + del < st->len &&
             (((unsigned char)st->text[st->cursor + del] & 0xC0u) == 0x80u)) {
        del++;
      }
      for (i = st->cursor + del; i <= st->len; ++i)
        st->text[i - del] = st->text[i];
      st->len -= del;
      fm_sync_focused_to_dom(st, dom);
    }
    return 1;
  }
  if (keycode >= 0x20u && keycode <= 0x7eu) {
    if (st->len + 1u < sizeof(st->text)) {
      for (i = st->len + 1u; i > st->cursor; --i)
        st->text[i] = st->text[i - 1u];
      st->text[st->cursor++] = (char)keycode;
      st->len++;
      fm_sync_focused_to_dom(st, dom);
    }
    return 1;
  }
  return 0;
}

int browser_forms_insert_utf8(struct browser_form_state *st,
                              struct capy_dom_doc *dom,
                              const char *utf8, size_t len) {
  size_t i;
  if (!st || !dom || !utf8 || len == 0u ||
      st->focused_dom_node == CAPY_DOM_NONE)
    return 0;
  if (len >= sizeof(st->text) || st->len + len >= sizeof(st->text)) return 0;
  for (i = 0u; i < len; ++i) {
    if ((unsigned char)utf8[i] < 0x20u || utf8[i] == 0x7f) return 0;
  }
  for (i = st->len + 1u; i > st->cursor; --i)
    st->text[i - 1u + len] = st->text[i - 1u];
  for (i = 0u; i < len; ++i) st->text[st->cursor + i] = utf8[i];
  st->cursor += len;
  st->len += len;
  fm_sync_focused_to_dom(st, dom);
  return 1;
}

/* ---- Overflow menu popover ---------------------------------------------- */

#define MENU_W      220u
#define MENU_ROW_H  26u
#define MENU_PAD    6u
#define MENU_COUNT  7

struct menu_entry {
  const char *label;
  const char *url;
};

static const struct menu_entry g_menu_items[MENU_COUNT] = {
    {"Inicio (Start)",      "capy://start"},
    {"Jogos HTML5",         "capy://games"},
    {"Historico",           "capy://history"},
    {"Downloads",           "capy://downloads"},
    {"Favoritos",           "capy://bookmarks"},
    {"Escudo / Seguranca",  "capy://security"},
    {"Alternar Privado",    "capy://toggle-private"},
};

static void fm_menu_bounds(uint32_t width, uint32_t height,
                           uint32_t anchor_right_x, uint32_t anchor_y,
                           int32_t *rx, int32_t *ry, uint32_t *rw,
                           uint32_t *rh) {
  uint32_t w = MENU_W;
  uint32_t h = MENU_COUNT * MENU_ROW_H + MENU_PAD * 2u;
  int32_t x = (int32_t)anchor_right_x - (int32_t)w;
  int32_t y = (int32_t)anchor_y;
  if (x < 4) x = 4;
  if ((uint32_t)(x + (int32_t)w) > width) x = (int32_t)width - (int32_t)w;
  if (x < 0) x = 0;
  if ((uint32_t)(y + (int32_t)h) > height) y = (int32_t)height - (int32_t)h;
  if (y < 0) y = 0;
  *rx = x;
  *ry = y;
  *rw = w;
  *rh = h;
}

static void fm_px(uint32_t *px, uint32_t w, uint32_t h, int32_t x, int32_t y,
                  uint32_t col) {
  if (x < 0 || y < 0 || (uint32_t)x >= w || (uint32_t)y >= h) return;
  px[(size_t)(uint32_t)y * w + (uint32_t)x] = col;
}

static void fm_text(uint32_t *px, uint32_t w, uint32_t h, int32_t x, int32_t y,
                    const char *s, uint32_t col) {
  size_t i = 0u;
  while (s[i]) {
    const uint8_t *g = font8x8_basic[(unsigned char)s[i] & 0x7fu];
    uint32_t gy, gx;
    for (gy = 0u; gy < 8u; ++gy)
      for (gx = 0u; gx < 8u; ++gx)
        if (g[gy] & (uint8_t)(0x80u >> gx))
          fm_px(px, w, h, x + (int32_t)(i * 8u + gx), y + (int32_t)gy, col);
    i++;
  }
}

void browser_menu_draw(uint32_t *pixels, uint32_t width, uint32_t height,
                       uint32_t anchor_right_x, uint32_t anchor_y,
                       int private_mode, int hover_row) {
  int32_t rx, ry, x, y;
  uint32_t rw, rh;
  int row;
  uint32_t bg = private_mode ? 0xFF1A2836u : 0xFFF4F8FAu;
  uint32_t bd = private_mode ? 0xFF3A5268u : 0xFFB0C4CAu;
  uint32_t fg = private_mode ? 0xFFE8F1F5u : 0xFF12232Bu;
  uint32_t hv = private_mode ? 0xFF284256u : 0xFFD6F0E0u;
  if (!pixels || width == 0u || height == 0u) return;
  fm_menu_bounds(width, height, anchor_right_x, anchor_y, &rx, &ry, &rw, &rh);
  for (y = 0; y < (int32_t)rh; ++y) {
    for (x = 0; x < (int32_t)rw; ++x) {
      int edge = (x == 0 || y == 0 || x == (int32_t)rw - 1 ||
                  y == (int32_t)rh - 1);
      fm_px(pixels, width, height, rx + x, ry + y, edge ? bd : bg);
    }
  }
  for (row = 0; row < MENU_COUNT; ++row) {
    int32_t row_y = ry + (int32_t)MENU_PAD + row * (int32_t)MENU_ROW_H;
    if (row == hover_row) {
      for (y = 1; y < (int32_t)MENU_ROW_H - 1; ++y)
        for (x = 4; x < (int32_t)rw - 4; ++x)
          fm_px(pixels, width, height, rx + x, row_y + y, hv);
    }
    fm_text(pixels, width, height, rx + 14, row_y + 9, g_menu_items[row].label,
            fg);
  }
}

int browser_menu_hover(uint32_t width, uint32_t height, uint32_t anchor_right_x,
                       uint32_t anchor_y, int32_t mx, int32_t my) {
  int32_t rx, ry;
  uint32_t rw, rh;
  fm_menu_bounds(width, height, anchor_right_x, anchor_y, &rx, &ry, &rw, &rh);
  if (mx < rx || my < ry || mx >= rx + (int32_t)rw || my >= ry + (int32_t)rh)
    return -1;
  {
    int row = (my - (ry + (int32_t)MENU_PAD)) / (int32_t)MENU_ROW_H;
    if (row < 0 || row >= MENU_COUNT) return -1;
    return row;
  }
}

int browser_menu_click(uint32_t width, uint32_t height, uint32_t anchor_right_x,
                       uint32_t anchor_y, int32_t mx, int32_t my,
                       char *out_url, size_t out_url_cap) {
  int row = browser_menu_hover(width, height, anchor_right_x, anchor_y, mx, my);
  if (row < 0 || !out_url || out_url_cap == 0u) return 0;
  {
    const char *u = g_menu_items[row].url;
    size_t len = 0u;
    while (u[len]) len++;
    (void)fm_append(out_url, out_url_cap, 0u, u, len);
  }
  return 1;
}

/*
 * userland/bin/capygfx/browser_ui_forms.c — Interactive form controls
 * (input, textarea, select, checkbox, radio, file, label, disabled, Shift+Arrow
 * selection, unified URL-encoded submit) and overflow menu popover.
 * Pure freestanding C11 (<= 900 lines).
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
  if (!dst || cap == 0u) return 0u;
  for (i = 0u; i < len && pos + 1u < cap; ++i) dst[pos++] = s[i];
  if (pos < cap) dst[pos] = '\0';
  return pos;
}

static size_t fm_cstr_len(const char *s) {
  size_t n = 0u;
  if (!s) return 0u;
  while (s[n]) n++;
  return n;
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

static size_t fm_utf8_prev(const char *s, size_t pos) {
  if (!s || pos == 0u) return 0u;
  pos--;
  while (pos > 0u && (((unsigned char)s[pos] & 0xC0u) == 0x80u)) pos--;
  return pos;
}

static size_t fm_utf8_next(const char *s, size_t len, size_t pos) {
  if (!s || pos >= len) return len;
  pos++;
  while (pos < len && (((unsigned char)s[pos] & 0xC0u) == 0x80u)) pos++;
  return pos;
}

static int fm_is_checked(const struct capy_dom_doc *dom,
                         const struct capy_dom_node *n) {
  size_t off = 0u, len = 0u;
  if (capy_dom_find_attr(dom, n, "data-capy-checked", &off, &len))
    return (len > 0u && dom->strings[off] == '1') ? 1 : 0;
  if (capy_dom_find_attr(dom, n, "checked", &off, &len)) {
    if (fm_eq_ci_range(dom->strings + off, len, "false") ||
        fm_eq_ci_range(dom->strings + off, len, "0"))
      return 0;
    return 1;
  }
  return 0;
}

static int fm_is_opt_selected(const struct capy_dom_doc *dom,
                              const struct capy_dom_node *n) {
  size_t off = 0u, len = 0u;
  if (capy_dom_find_attr(dom, n, "data-capy-selected", &off, &len))
    return (len > 0u && dom->strings[off] == '1') ? 1 : 0;
  if (capy_dom_find_attr(dom, n, "selected", &off, &len)) {
    if (fm_eq_ci_range(dom->strings + off, len, "false") ||
        fm_eq_ci_range(dom->strings + off, len, "0"))
      return 0;
    return 1;
  }
  return 0;
}

int browser_forms_node_disabled(const struct capy_dom_doc *dom, size_t node) {
  size_t off = 0u, len = 0u;
  if (!dom || node == CAPY_DOM_NONE || node >= dom->node_count) return 0;
  if (!capy_dom_find_attr(dom, &dom->nodes[node], "disabled", &off, &len))
    return 0;
  if (fm_eq_ci_range(dom->strings + off, len, "false")) return 0;
  return 1;
}

static enum browser_form_ctrl_kind fm_classify_node(
    const struct capy_dom_doc *dom, size_t node) {
  const struct capy_dom_node *n;
  size_t toff = 0u, tlen = 0u;
  if (!dom || node == CAPY_DOM_NONE || node >= dom->node_count)
    return BROWSER_CTRL_NONE;
  n = &dom->nodes[node];
  if (n->type != CAPY_DOM_ELEMENT) return BROWSER_CTRL_NONE;
  if (fm_eq_ci(n->name, "textarea")) return BROWSER_CTRL_TEXTAREA;
  if (fm_eq_ci(n->name, "select")) return BROWSER_CTRL_SELECT;
  if (fm_eq_ci(n->name, "button")) return BROWSER_CTRL_BUTTON;
  if (fm_eq_ci(n->name, "input")) {
    if (capy_dom_find_attr(dom, n, "type", &toff, &tlen)) {
      const char *t = dom->strings + toff;
      if (fm_eq_ci_range(t, tlen, "checkbox")) return BROWSER_CTRL_CHECKBOX;
      if (fm_eq_ci_range(t, tlen, "radio")) return BROWSER_CTRL_RADIO;
      if (fm_eq_ci_range(t, tlen, "file")) return BROWSER_CTRL_FILE;
      if (fm_eq_ci_range(t, tlen, "submit") ||
          fm_eq_ci_range(t, tlen, "button") ||
          fm_eq_ci_range(t, tlen, "reset"))
        return BROWSER_CTRL_BUTTON;
      if (fm_eq_ci_range(t, tlen, "hidden")) return BROWSER_CTRL_NONE;
    }
    return BROWSER_CTRL_INPUT;
  }
  return BROWSER_CTRL_NONE;
}

static void fm_clear_sel(struct browser_form_state *st) {
  st->has_sel = 0;
  st->sel_anchor = st->cursor;
  st->sel_end = st->cursor;
}

void browser_forms_reset(struct browser_form_state *st) {
  if (!st) return;
  st->focused_dom_node = CAPY_DOM_NONE;
  st->focused_kind = BROWSER_CTRL_NONE;
  st->focused_multiline = 0;
  st->focused_disabled = 0;
  st->text[0] = '\0';
  st->len = 0u;
  st->cursor = 0u;
  st->sel_anchor = 0u;
  st->sel_end = 0u;
  st->has_sel = 0;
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
  if (st->focused_kind == BROWSER_CTRL_INPUT ||
      st->focused_kind == BROWSER_CTRL_TEXTAREA) {
    (void)capy_dom_set_attr(dom, st->focused_dom_node, "value", 5u, st->text,
                            st->len);
  }
}

static size_t fm_find_nested_ctrl(const struct capy_dom_doc *dom, size_t root,
                                  size_t depth) {
  size_t child;
  if (!dom || root >= dom->node_count || depth > 16u) return CAPY_DOM_NONE;
  child = dom->nodes[root].first_child;
  while (child != CAPY_DOM_NONE && child < dom->node_count) {
    if (fm_classify_node(dom, child) != BROWSER_CTRL_NONE) return child;
    {
      size_t hit = fm_find_nested_ctrl(dom, child, depth + 1u);
      if (hit != CAPY_DOM_NONE) return hit;
    }
    child = dom->nodes[child].next_sibling;
  }
  return CAPY_DOM_NONE;
}

size_t browser_forms_resolve_label(const struct capy_dom_doc *dom,
                                   size_t label_node) {
  size_t foff = 0u, flen = 0u;
  if (!dom || label_node == CAPY_DOM_NONE || label_node >= dom->node_count)
    return CAPY_DOM_NONE;
  if (capy_dom_find_attr(dom, &dom->nodes[label_node], "for", &foff, &flen) &&
      flen > 0u) {
    size_t target = capy_dom_find_by_id(dom, dom->strings + foff, flen);
    if (target != CAPY_DOM_NONE) return target;
  }
  return fm_find_nested_ctrl(dom, label_node, 0u);
}

static void fm_uncheck_radio_group(struct capy_dom_doc *dom, size_t root,
                                   const char *name, size_t name_len,
                                   size_t keep_node, size_t depth) {
  size_t child;
  if (!dom || root >= dom->node_count || depth > 32u) return;
  child = dom->nodes[root].first_child;
  while (child != CAPY_DOM_NONE && child < dom->node_count) {
    const struct capy_dom_node *n = &dom->nodes[child];
    if (n->type == CAPY_DOM_ELEMENT) {
      if (child != keep_node && fm_classify_node(dom, child) == BROWSER_CTRL_RADIO) {
        size_t noff = 0u, nlen = 0u;
        if (capy_dom_find_attr(dom, n, "name", &noff, &nlen) &&
            nlen == name_len && fm_eq_ci_range(dom->strings + noff, nlen, name)) {
          (void)capy_dom_set_attr(dom, child, "data-capy-checked", 17u, "0", 1u);
          (void)capy_dom_set_attr(dom, child, "checked", 7u, "false", 5u);
        }
      }
      fm_uncheck_radio_group(dom, child, name, name_len, keep_node, depth + 1u);
    }
    child = n->next_sibling;
  }
}

int browser_forms_toggle_check(struct browser_form_state *st,
                               struct capy_dom_doc *dom, size_t dom_node) {
  enum browser_form_ctrl_kind kind = fm_classify_node(dom, dom_node);
  if (!dom || browser_forms_node_disabled(dom, dom_node)) return 0;
  if (kind == BROWSER_CTRL_CHECKBOX) {
    int next = !fm_is_checked(dom, &dom->nodes[dom_node]);
    (void)capy_dom_set_attr(dom, dom_node, "data-capy-checked", 17u,
                            next ? "1" : "0", 1u);
    (void)capy_dom_set_attr(dom, dom_node, "checked", 7u,
                            next ? "checked" : "false", next ? 7u : 5u);
    if (st) {
      st->focused_dom_node = dom_node;
      st->focused_kind = kind;
    }
    return 1;
  }
  if (kind == BROWSER_CTRL_RADIO) {
    size_t noff = 0u, nlen = 0u;
    size_t form_idx = fm_find_enclosing_form(dom, dom_node);
    if (form_idx == CAPY_DOM_NONE) form_idx = 0u;
    if (capy_dom_find_attr(dom, &dom->nodes[dom_node], "name", &noff, &nlen) &&
        nlen > 0u) {
      char rname[64];
      (void)fm_append(rname, sizeof(rname), 0u, dom->strings + noff, nlen);
      fm_uncheck_radio_group(dom, form_idx, rname, fm_cstr_len(rname),
                             dom_node, 0u);
    }
    (void)capy_dom_set_attr(dom, dom_node, "data-capy-checked", 17u, "1", 1u);
    (void)capy_dom_set_attr(dom, dom_node, "checked", 7u, "checked", 7u);
    if (st) {
      st->focused_dom_node = dom_node;
      st->focused_kind = kind;
    }
    return 1;
  }
  return 0;
}

static size_t fm_select_options(const struct capy_dom_doc *dom,
                                size_t select_node, size_t *opts,
                                size_t max_opts, size_t *sel_idx_out) {
  size_t child, cnt = 0u, sel = 0u;
  int found_sel = 0;
  if (!dom || select_node >= dom->node_count) return 0u;
  child = dom->nodes[select_node].first_child;
  while (child != CAPY_DOM_NONE && child < dom->node_count && cnt < max_opts) {
    const struct capy_dom_node *n = &dom->nodes[child];
    if (n->type == CAPY_DOM_ELEMENT && fm_eq_ci(n->name, "option")) {
      if (!found_sel && fm_is_opt_selected(dom, n)) {
        sel = cnt;
        found_sel = 1;
      }
      opts[cnt++] = child;
    }
    child = n->next_sibling;
  }
  if (sel_idx_out) *sel_idx_out = sel;
  return cnt;
}

static void fm_get_option_value(const struct capy_dom_doc *dom, size_t opt_node,
                                char *out, size_t cap) {
  size_t voff = 0u, vlen = 0u;
  if (!out || cap == 0u) return;
  if (capy_dom_find_attr(dom, &dom->nodes[opt_node], "value", &voff, &vlen)) {
    (void)fm_append(out, cap, 0u, dom->strings + voff, vlen);
    return;
  }
  (void)capy_dom_get_text(dom, opt_node, out, cap);
}

int browser_forms_cycle_select(struct browser_form_state *st,
                               struct capy_dom_doc *dom, size_t dom_node) {
  size_t opts[32];
  size_t cnt, sel = 0u, next, i;
  char val[BROWSER_FORM_INPUT_MAX];
  if (!dom || browser_forms_node_disabled(dom, dom_node)) return 0;
  if (fm_classify_node(dom, dom_node) != BROWSER_CTRL_SELECT) return 0;
  cnt = fm_select_options(dom, dom_node, opts, 32u, &sel);
  if (cnt == 0u) return 0;
  next = (sel + 1u) % cnt;
  for (i = 0u; i < cnt; ++i) {
    int is_on = (i == next);
    (void)capy_dom_set_attr(dom, opts[i], "data-capy-selected", 18u,
                            is_on ? "1" : "0", 1u);
    (void)capy_dom_set_attr(dom, opts[i], "selected", 8u,
                            is_on ? "selected" : "false", is_on ? 8u : 5u);
  }
  val[0] = '\0';
  fm_get_option_value(dom, opts[next], val, sizeof(val));
  (void)capy_dom_set_attr(dom, dom_node, "value", 5u, val, fm_cstr_len(val));
  if (st) {
    st->focused_dom_node = dom_node;
    st->focused_kind = BROWSER_CTRL_SELECT;
    st->len = fm_append(st->text, sizeof(st->text), 0u, val, fm_cstr_len(val));
    st->cursor = st->len;
    fm_clear_sel(st);
  }
  return 1;
}

int browser_forms_set_focus(struct browser_form_state *st,
                            struct capy_dom_doc *dom, size_t dom_node) {
  enum browser_form_ctrl_kind kind;
  if (!st || !dom || dom_node == CAPY_DOM_NONE || dom_node >= dom->node_count)
    return 0;
  if (browser_forms_node_disabled(dom, dom_node)) return 0;
  kind = fm_classify_node(dom, dom_node);
  if (kind == BROWSER_CTRL_NONE || kind == BROWSER_CTRL_BUTTON) return 0;
  fm_sync_focused_to_dom(st, dom);
  st->focused_dom_node = dom_node;
  st->focused_kind = kind;
  st->focused_multiline = (kind == BROWSER_CTRL_TEXTAREA);
  st->focused_disabled = 0;
  st->text[0] = '\0';
  st->len = 0u;
  if (kind == BROWSER_CTRL_INPUT || kind == BROWSER_CTRL_TEXTAREA) {
    size_t voff = 0u, vlen = 0u;
    if (capy_dom_find_attr(dom, &dom->nodes[dom_node], "value", &voff, &vlen) &&
        vlen > 0u) {
      st->len = fm_append(st->text, sizeof(st->text), 0u,
                          dom->strings + voff, vlen);
    } else if (kind == BROWSER_CTRL_TEXTAREA) {
      (void)capy_dom_get_text(dom, dom_node, st->text, sizeof(st->text));
      st->len = fm_cstr_len(st->text);
    }
  } else if (kind == BROWSER_CTRL_SELECT) {
    size_t opts[32], cnt, sel = 0u;
    cnt = fm_select_options(dom, dom_node, opts, 32u, &sel);
    if (cnt > 0u) {
      fm_get_option_value(dom, opts[sel], st->text, sizeof(st->text));
      st->len = fm_cstr_len(st->text);
    }
  }
  st->cursor = st->len;
  fm_clear_sel(st);
  return 1;
}

int browser_forms_selection_range(const struct browser_form_state *st,
                                  size_t *out_start, size_t *out_end) {
  size_t a, b;
  if (!st || !st->has_sel || st->sel_anchor == st->sel_end) {
    if (out_start) *out_start = 0u;
    if (out_end) *out_end = 0u;
    return 0;
  }
  a = st->sel_anchor < st->sel_end ? st->sel_anchor : st->sel_end;
  b = st->sel_anchor < st->sel_end ? st->sel_end : st->sel_anchor;
  if (b > st->len) b = st->len;
  if (a >= b) return 0;
  if (out_start) *out_start = a;
  if (out_end) *out_end = b;
  return 1;
}

size_t browser_forms_get_selected(const struct browser_form_state *st,
                                  char *out, size_t out_cap) {
  size_t a = 0u, b = 0u, i;
  if (!out || out_cap == 0u) return 0u;
  out[0] = '\0';
  if (!browser_forms_selection_range(st, &a, &b)) return 0u;
  for (i = 0u; a + i < b && i + 1u < out_cap; ++i) out[i] = st->text[a + i];
  out[i] = '\0';
  return i;
}

void browser_forms_select_all(struct browser_form_state *st) {
  if (!st || st->focused_dom_node == CAPY_DOM_NONE) return;
  st->sel_anchor = 0u;
  st->sel_end = st->len;
  st->cursor = st->len;
  st->has_sel = (st->len > 0u);
}

int browser_forms_replace_selection(struct browser_form_state *st,
                                    struct capy_dom_doc *dom,
                                    const char *utf8, size_t len) {
  size_t a = 0u, b = 0u, i, new_len;
  if (!st || !dom || st->focused_dom_node == CAPY_DOM_NONE) return 0;
  if (st->focused_kind != BROWSER_CTRL_INPUT &&
      st->focused_kind != BROWSER_CTRL_TEXTAREA)
    return 0;
  for (i = 0u; i < len; ++i) {
    unsigned char c = (unsigned char)utf8[i];
    if (c == '\n' && st->focused_multiline) continue;
    if (c < 0x20u || c == 0x7fu) return 0;
  }
  if (!browser_forms_selection_range(st, &a, &b)) {
    a = st->cursor;
    b = st->cursor;
  }
  if (st->len - (b - a) + len >= sizeof(st->text)) return 0;
  new_len = st->len - (b - a) + len;
  if (a + len < b) {
    for (i = b; i <= st->len; ++i) st->text[a + len + (i - b)] = st->text[i];
  } else if (a + len > b) {
    for (i = st->len + 1u; i > b; --i)
      st->text[a + len + (i - 1u - b)] = st->text[i - 1u];
  }
  for (i = 0u; i < len; ++i) st->text[a + i] = utf8[i];
  st->len = new_len;
  st->text[st->len] = '\0';
  st->cursor = a + len;
  fm_clear_sel(st);
  fm_sync_focused_to_dom(st, dom);
  return 1;
}

static void fm_emit_field(char *encoded, size_t enc_cap, size_t *enc_pos,
                          int *first_field, const char *name, size_t nlen,
                          const char *val, size_t vlen) {
  if (!*first_field && *enc_pos + 1u < enc_cap)
    encoded[(*enc_pos)++] = '&';
  *enc_pos = fm_append_urlencoded(encoded, enc_cap, *enc_pos, name, nlen);
  if (*enc_pos + 1u < enc_cap) encoded[(*enc_pos)++] = '=';
  *enc_pos = fm_append_urlencoded(encoded, enc_cap, *enc_pos, val, vlen);
  *first_field = 0;
}

static void fm_collect_subtree(const struct capy_dom_doc *dom, size_t root,
                               const struct browser_form_state *st,
                               const struct capy_file_pick_state *fp,
                               const char *origin, char *encoded,
                               size_t enc_cap, size_t *enc_pos,
                               int *first_field, size_t depth) {
  size_t child;
  if (!dom || root >= dom->node_count || depth > 32u) return;
  child = dom->nodes[root].first_child;
  while (child != CAPY_DOM_NONE && child < dom->node_count) {
    const struct capy_dom_node *n = &dom->nodes[child];
    if (n->type == CAPY_DOM_ELEMENT) {
      enum browser_form_ctrl_kind kind = fm_classify_node(dom, child);
      size_t noff = 0u, nlen = 0u;
      if (!browser_forms_node_disabled(dom, child) &&
          kind != BROWSER_CTRL_NONE && kind != BROWSER_CTRL_BUTTON &&
          capy_dom_find_attr(dom, n, "name", &noff, &nlen) && nlen > 0u) {
        if (kind == BROWSER_CTRL_CHECKBOX || kind == BROWSER_CTRL_RADIO) {
          if (fm_is_checked(dom, n)) {
            size_t voff = 0u, vlen = 2u;
            const char *val = "on";
            if (capy_dom_find_attr(dom, n, "value", &voff, &vlen))
              val = dom->strings + voff;
            fm_emit_field(encoded, enc_cap, enc_pos, first_field,
                          dom->strings + noff, nlen, val, vlen);
          }
        } else if (kind == BROWSER_CTRL_SELECT) {
          size_t opts[32], cnt, sel = 0u;
          cnt = fm_select_options(dom, child, opts, 32u, &sel);
          if (cnt > 0u) {
            char sval[BROWSER_FORM_INPUT_MAX];
            sval[0] = '\0';
            fm_get_option_value(dom, opts[sel], sval, sizeof(sval));
            fm_emit_field(encoded, enc_cap, enc_pos, first_field,
                          dom->strings + noff, nlen, sval, fm_cstr_len(sval));
          }
        } else if (kind == BROWSER_CTRL_FILE) {
          const char *fname = browser_file_pick_filename(fp, child, origin);
          if (fname && fname[0]) {
            fm_emit_field(encoded, enc_cap, enc_pos, first_field,
                          dom->strings + noff, nlen, fname, fm_cstr_len(fname));
          }
        } else {
          const char *val = "";
          size_t vlen = 0u;
          char tbuf[BROWSER_FORM_INPUT_MAX];
          if (st && st->focused_dom_node == child) {
            val = st->text;
            vlen = st->len;
          } else {
            size_t voff = 0u;
            if (capy_dom_find_attr(dom, n, "value", &voff, &vlen)) {
              val = dom->strings + voff;
            } else if (kind == BROWSER_CTRL_TEXTAREA) {
              tbuf[0] = '\0';
              (void)capy_dom_get_text(dom, child, tbuf, sizeof(tbuf));
              val = tbuf;
              vlen = fm_cstr_len(tbuf);
            }
          }
          fm_emit_field(encoded, enc_cap, enc_pos, first_field,
                        dom->strings + noff, nlen, val, vlen);
        }
      }
      fm_collect_subtree(dom, child, st, fp, origin, encoded, enc_cap, enc_pos,
                         first_field, depth + 1u);
    }
    child = n->next_sibling;
  }
}

int browser_forms_submit_node(struct browser_form_state *st,
                              struct capy_dom_doc *dom,
                              size_t trigger_dom_node, const char *base_url,
                              const struct capy_file_pick_state *fp,
                              const char *origin, char *out_url,
                              size_t out_url_cap, char *out_post_body,
                              size_t out_post_cap, int *out_is_post) {
  size_t form_idx;
  char action_raw[BROWSER_NAVIGATION_URL_MAX];
  char resolved[BROWSER_NAVIGATION_URL_MAX];
  char encoded[BROWSER_FORM_POST_MAX];
  size_t enc_pos = 0u;
  int first_field = 1, is_post = 0;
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
  fm_collect_subtree(dom, form_idx, st, fp, origin, encoded, sizeof(encoded),
                     &enc_pos, &first_field, 0u);

  *out_is_post = is_post;
  if (is_post) {
    (void)fm_append(out_url, out_url_cap, 0u, resolved, fm_cstr_len(resolved));
    if (out_post_body && out_post_cap > 0u)
      (void)fm_append(out_post_body, out_post_cap, 0u, encoded, enc_pos);
    return 1;
  }
  {
    size_t pos = 0u, rlen = fm_cstr_len(resolved);
    int has_q = 0;
    size_t i;
    for (i = 0u; i < rlen; ++i)
      if (resolved[i] == '?') has_q = 1;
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
    if (browser_forms_node_disabled(dom, nd->dom_node)) return 0;
    if (nd->kind == CAPY_DL_BUTTON) {
      if (browser_forms_submit_node(st, dom, nd->dom_node, base_url, NULL,
                                    NULL, out_url, out_url_cap, out_post_body,
                                    out_post_cap, out_is_post))
        return 2;
      return 0;
    }
    if (browser_forms_toggle_check(st, dom, nd->dom_node)) return 1;
    return browser_forms_set_focus(st, dom, nd->dom_node);
  }
  fm_sync_focused_to_dom(st, dom);
  browser_forms_reset(st);
  return 0;
}

int browser_forms_key_ex(struct browser_form_state *st,
                         struct capy_dom_doc *dom, const struct capy_dl *dl,
                         const char *base_url, uint32_t keycode, uint32_t mods,
                         const struct capy_file_pick_state *fp,
                         const char *origin, char *out_url, size_t out_url_cap,
                         char *out_post_body, size_t out_post_cap,
                         int *out_is_post) {
  int shift = (mods & CAPY_KEY_MOD_SHIFT) != 0u;
  int ctrl = (mods & CAPY_KEY_MOD_CTRL) != 0u;
  (void)dl;
  if (!st || st->focused_dom_node == CAPY_DOM_NONE) return 0;
  if (keycode == 0x1bu) {
    fm_sync_focused_to_dom(st, dom);
    browser_forms_reset(st);
    return 1;
  }
  if (st->focused_kind == BROWSER_CTRL_CHECKBOX ||
      st->focused_kind == BROWSER_CTRL_RADIO) {
    if (keycode == ' ' || keycode == '\r' || keycode == '\n')
      return browser_forms_toggle_check(st, dom, st->focused_dom_node);
    return 0;
  }
  if (st->focused_kind == BROWSER_CTRL_SELECT) {
    if (keycode == ' ' || keycode == KEY_DOWN || keycode == KEY_UP)
      return browser_forms_cycle_select(st, dom, st->focused_dom_node);
    if (keycode == '\r' || keycode == '\n') {
      if (browser_forms_submit_node(st, dom, st->focused_dom_node, base_url,
                                    fp, origin, out_url, out_url_cap,
                                    out_post_body, out_post_cap, out_is_post))
        return 2;
    }
    return 0;
  }
  if (ctrl && (keycode == 'a' || keycode == 'A')) {
    browser_forms_select_all(st);
    return 1;
  }
  if (keycode == 0x01u) {
    browser_forms_select_all(st);
    return 1;
  }
  if (keycode == '\r' || keycode == '\n') {
    if (st->focused_multiline && !ctrl) {
      return browser_forms_replace_selection(st, dom, "\n", 1u);
    }
    if (browser_forms_submit_node(st, dom, st->focused_dom_node, base_url, fp,
                                  origin, out_url, out_url_cap, out_post_body,
                                  out_post_cap, out_is_post))
      return 2;
    return 1;
  }
  if (keycode == KEY_LEFT || keycode == KEY_RIGHT ||
      keycode == KEY_HOME || keycode == KEY_END) {
    size_t next_pos = st->cursor;
    if (keycode == KEY_LEFT) next_pos = fm_utf8_prev(st->text, st->cursor);
    else if (keycode == KEY_RIGHT) next_pos = fm_utf8_next(st->text, st->len, st->cursor);
    else if (keycode == KEY_HOME) next_pos = 0u;
    else next_pos = st->len;
    if (shift) {
      if (!st->has_sel) st->sel_anchor = st->cursor;
      st->cursor = next_pos;
      st->sel_end = next_pos;
      st->has_sel = (st->sel_anchor != st->sel_end);
    } else {
      st->cursor = next_pos;
      fm_clear_sel(st);
    }
    return 1;
  }
  if (keycode == '\b' || keycode == 0x7fu) {
    if (st->has_sel) return browser_forms_replace_selection(st, dom, "", 0u);
    if (st->cursor > 0u) {
      size_t prev = fm_utf8_prev(st->text, st->cursor);
      size_t del = st->cursor - prev;
      size_t i;
      for (i = st->cursor; i <= st->len; ++i) st->text[i - del] = st->text[i];
      st->cursor = prev;
      st->len -= del;
      fm_clear_sel(st);
      fm_sync_focused_to_dom(st, dom);
    }
    return 1;
  }
  if (keycode == KEY_DELETE) {
    if (st->has_sel) return browser_forms_replace_selection(st, dom, "", 0u);
    if (st->cursor < st->len) {
      size_t next = fm_utf8_next(st->text, st->len, st->cursor);
      size_t del = next - st->cursor;
      size_t i;
      for (i = next; i <= st->len; ++i) st->text[i - del] = st->text[i];
      st->len -= del;
      fm_clear_sel(st);
      fm_sync_focused_to_dom(st, dom);
    }
    return 1;
  }
  if (!ctrl && keycode >= 0x20u && keycode <= 0x7eu) {
    char ch = (char)keycode;
    (void)browser_forms_replace_selection(st, dom, &ch, 1u);
    return 1;
  }
  return 0;
}

int browser_forms_key(struct browser_form_state *st, struct capy_dom_doc *dom,
                      const struct capy_dl *dl, const char *base_url,
                      uint32_t keycode, char *out_url, size_t out_url_cap,
                      char *out_post_body, size_t out_post_cap,
                      int *out_is_post) {
  return browser_forms_key_ex(st, dom, dl, base_url, keycode, 0u, NULL, NULL,
                              out_url, out_url_cap, out_post_body, out_post_cap,
                              out_is_post);
}

int browser_forms_insert_utf8(struct browser_form_state *st,
                              struct capy_dom_doc *dom,
                              const char *utf8, size_t len) {
  if (!st || !dom || !utf8 || len == 0u ||
      st->focused_dom_node == CAPY_DOM_NONE)
    return 0;
  return browser_forms_replace_selection(st, dom, utf8, len);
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
  *rx = x; *ry = y; *rw = w; *rh = h;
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
  (void)fm_append(out_url, out_url_cap, 0u, g_menu_items[row].url,
                  fm_cstr_len(g_menu_items[row].url));
  return 1;
}

/*
 * userland/bin/capybrowse/browser_render_pixel.c — CapyOS pixel render backend
 * for capy-browser-core display lists (TEXT with UTF-8 Latin-1 support, RECT,
 * IMAGE, LINK, VIDEO, INPUT, BUTTON, CANVAS 2D, HR).
 * Pure, allocation-free, deterministic, fail-closed, freestanding (<= 700 lines).
 */
#include "browser_render_pixel.h"

extern const uint8_t font8x8_basic[128][8];

static void px_set(uint32_t *out, uint32_t ow, uint32_t oh, int64_t x,
                   int64_t y, uint32_t argb) {
  if (x < 0 || y < 0 || (uint64_t)x >= ow || (uint64_t)y >= oh) return;
  out[(size_t)y * ow + (size_t)x] = argb;
}

static void px_fill(uint32_t *out, uint32_t ow, uint32_t oh, int64_t x,
                    int64_t y, int64_t w, int64_t h, uint32_t argb,
                    int *clipped) {
  int64_t x0, y0, x1, y1, xx, yy;
  if (w <= 0 || h <= 0) return;
  if (clipped && (x < 0 || y < 0 || x + w > (int64_t)ow || y + h > (int64_t)oh))
    *clipped = 1;
  x0 = x < 0 ? 0 : x;
  y0 = y < 0 ? 0 : y;
  x1 = x + w;
  y1 = y + h;
  if (x1 > (int64_t)ow) x1 = (int64_t)ow;
  if (y1 > (int64_t)oh) y1 = (int64_t)oh;
  for (yy = y0; yy < y1; ++yy) {
    uint32_t *line = out + (size_t)yy * ow;
    for (xx = x0; xx < x1; ++xx) line[xx] = argb;
  }
}

static void px_border(uint32_t *out, uint32_t ow, uint32_t oh, int64_t x,
                      int64_t y, int64_t w, int64_t h, int64_t thick,
                      uint32_t argb) {
  int ign = 0;
  if (w <= 0 || h <= 0 || thick <= 0) return;
  px_fill(out, ow, oh, x, y, w, thick, argb, &ign);
  px_fill(out, ow, oh, x, y + h - thick, w, thick, argb, &ign);
  px_fill(out, ow, oh, x, y, thick, h, argb, &ign);
  px_fill(out, ow, oh, x + w - thick, y, thick, h, argb, &ign);
}

static int px_glyph(uint32_t *out, uint32_t ow, uint32_t oh, int64_t px,
                    int64_t py, uint32_t cw, uint32_t ch, unsigned char c,
                    uint32_t argb) {
  const uint8_t *g = font8x8_basic[c & 0x7Fu];
  uint32_t gx, gy;
  int any = 0;
  for (gy = 0u; gy < ch; ++gy) {
    uint8_t bits = g[(gy * 8u) / ch];
    for (gx = 0u; gx < cw; ++gx) {
      uint32_t fcol = (gx * 8u) / cw;
      if (bits & (uint8_t)(0x80u >> fcol)) {
        px_set(out, ow, oh, px + (int64_t)gx, py + (int64_t)gy, argb);
        any = 1;
      }
    }
  }
  return any;
}

/* Decode one UTF-8 character at s[*pos..len) into a readable ASCII glyph so
 * PT-BR/European pages render cleanly on the 8x8 console font. Invalid raw
 * bytes still fall back to '?'. */
static unsigned char px_utf8_next_ascii(const char *s, size_t len,
                                        size_t *pos) {
  unsigned char b0 = (unsigned char)s[(*pos)++];
  if (b0 < 0x80u) return (b0 < 0x20u || b0 == 0x7Fu) ? '?' : b0;
  if (b0 == 0xC2u && *pos < len) {
    unsigned char b1 = (unsigned char)s[*pos];
    if ((b1 & 0xC0u) == 0x80u) {
      (*pos)++;
      if (b1 == 0xA0u) return ' ';
      if (b1 == 0xB7u) return '*';
      if (b1 == 0xABu || b1 == 0xBBu) return '"';
      return '.';
    }
  }
  if (b0 == 0xC3u && *pos < len) {
    unsigned char b1 = (unsigned char)s[*pos];
    if ((b1 & 0xC0u) == 0x80u) {
      (*pos)++;
      if (b1 >= 0x80u && b1 <= 0x85u) return 'A';
      if (b1 == 0x87u) return 'C';
      if (b1 >= 0x88u && b1 <= 0x8Bu) return 'E';
      if (b1 >= 0x8Cu && b1 <= 0x8Fu) return 'I';
      if (b1 == 0x91u) return 'N';
      if (b1 >= 0x92u && b1 <= 0x96u) return 'O';
      if (b1 >= 0x99u && b1 <= 0x9Cu) return 'U';
      if (b1 >= 0xA0u && b1 <= 0xA5u) return 'a';
      if (b1 == 0xA7u) return 'c';
      if (b1 >= 0xA8u && b1 <= 0xABu) return 'e';
      if (b1 >= 0xACu && b1 <= 0xAFu) return 'i';
      if (b1 == 0xB1u) return 'n';
      if (b1 >= 0xB2u && b1 <= 0xB6u) return 'o';
      if (b1 >= 0xB9u && b1 <= 0xBCu) return 'u';
      return '?';
    }
  }
  if (b0 == 0xE2u && *pos + 1u < len) {
    unsigned char b1 = (unsigned char)s[*pos];
    unsigned char b2 = (unsigned char)s[*pos + 1u];
    if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u) {
      (*pos) += 2u;
      if (b1 == 0x80u) {
        if (b2 == 0x93u || b2 == 0x94u) return '-';
        if (b2 == 0x98u || b2 == 0x99u) return '\'';
        if (b2 == 0x9Cu || b2 == 0x9Du) return '"';
        if (b2 == 0xA2u) return '*';
        if (b2 == 0xA6u) return '.';
      }
      return '-';
    }
  }
  return '?';
}

static void px_draw_text_run(uint32_t *out, uint32_t ow, uint32_t oh,
                             int64_t px, int64_t py, int64_t max_x,
                             uint32_t cw, uint32_t ch, const char *s,
                             size_t len, uint32_t color, int mask_password,
                             struct capyos_browser_pixel_stats *stats) {
  size_t pos = 0u;
  int64_t col = 0;
  if (!s) return;
  while (pos < len) {
    unsigned char c = px_utf8_next_ascii(s, len, &pos);
    int64_t gx = px + col * (int64_t)cw;
    if (mask_password) c = '*';
    if (gx >= max_x || gx >= (int64_t)ow) {
      if (stats) stats->clipped = 1;
      break;
    }
    if (px_glyph(out, ow, oh, gx, py, cw, ch, c, color) && stats)
      stats->glyphs_drawn++;
    col++;
  }
}

static void px_blit_scaled(uint32_t *out, uint32_t ow, uint32_t oh, int64_t dx,
                           int64_t dy, int64_t dw, int64_t dh,
                           const uint32_t *src, uint32_t sw, uint32_t sh,
                           int *clipped) {
  int64_t x, y;
  if (dw <= 0 || dh <= 0 || sw == 0u || sh == 0u || src == 0) return;
  if (clipped && (dx < 0 || dy < 0 || dx + dw > (int64_t)ow ||
                  dy + dh > (int64_t)oh))
    *clipped = 1;
  for (y = 0; y < dh; ++y) {
    int64_t oy = dy + y;
    uint32_t syc;
    if (oy < 0 || (uint64_t)oy >= oh) continue;
    syc = (uint32_t)((uint64_t)y * sh / (uint64_t)dh);
    if (syc >= sh) syc = sh - 1u;
    for (x = 0; x < dw; ++x) {
      int64_t ox = dx + x;
      uint32_t sxc;
      if (ox < 0 || (uint64_t)ox >= ow) continue;
      sxc = (uint32_t)((uint64_t)x * sw / (uint64_t)dw);
      if (sxc >= sw) sxc = sw - 1u;
      out[(size_t)oy * ow + (size_t)ox] = src[(size_t)syc * sw + sxc];
    }
  }
}

/* ---- CSS color parsing --------------------------------------------------- */

static int hexval(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static int name_eq(const char *s, size_t len, const char *name) {
  size_t i;
  for (i = 0u; i < len; ++i) {
    char a = s[i], b = name[i];
    if (b == '\0') return 0;
    if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
    if (a != b) return 0;
  }
  return name[len] == '\0';
}

struct named_color {
  const char *name;
  uint32_t argb;
};

static const struct named_color g_named[] = {
    {"black", 0xFF000000u},   {"white", 0xFFFFFFFFu},  {"red", 0xFFFF0000u},
    {"green", 0xFF008000u},   {"lime", 0xFF00FF00u},   {"blue", 0xFF0000FFu},
    {"navy", 0xFF000080u},    {"gray", 0xFF808080u},   {"grey", 0xFF808080u},
    {"silver", 0xFFC0C0C0u},  {"yellow", 0xFFFFFF00u}, {"orange", 0xFFFFA500u},
    {"purple", 0xFF800080u},  {"maroon", 0xFF800000u}, {"olive", 0xFF808000u},
    {"teal", 0xFF008080u},    {"aqua", 0xFF00FFFFu},   {"cyan", 0xFF00FFFFu},
    {"fuchsia", 0xFFFF00FFu}, {"magenta", 0xFFFF00FFu},
};

static int parse_color(const char *s, size_t len, uint32_t *argb) {
  size_t i;
  if (!s || len == 0u) return 0;
  if (s[0] == '#') {
    if (len == 4u) {
      int r = hexval(s[1]), g = hexval(s[2]), b = hexval(s[3]);
      if (r < 0 || g < 0 || b < 0) return 0;
      *argb = 0xFF000000u | ((uint32_t)(r * 17) << 16) |
              ((uint32_t)(g * 17) << 8) | (uint32_t)(b * 17);
      return 1;
    }
    if (len == 7u) {
      uint32_t v = 0u;
      for (i = 1u; i < 7u; ++i) {
        int h0 = hexval(s[i]);
        if (h0 < 0) return 0;
        v = (v << 4) | (uint32_t)h0;
      }
      *argb = 0xFF000000u | v;
      return 1;
    }
    return 0;
  }
  if (len >= 4u && (s[0] == 'r' || s[0] == 'R') &&
      (s[1] == 'g' || s[1] == 'G') && (s[2] == 'b' || s[2] == 'B')) {
    uint32_t comp[3] = {0u, 0u, 0u};
    int ci = 0, have = 0, cur = 0;
    for (i = 3u; i < len && ci < 3; ++i) {
      char c = s[i];
      if (c >= '0' && c <= '9') {
        cur = cur * 10 + (c - '0');
        if (cur > 255) cur = 255;
        have = 1;
      } else if (have) {
        comp[ci++] = (uint32_t)cur;
        cur = 0;
        have = 0;
      }
    }
    if (ci < 3 && have) comp[ci++] = (uint32_t)cur;
    if (ci < 3) return 0;
    *argb = 0xFF000000u | (comp[0] << 16) | (comp[1] << 8) | comp[2];
    return 1;
  }
  for (i = 0u; i < sizeof(g_named) / sizeof(g_named[0]); ++i) {
    if (name_eq(s, len, g_named[i].name)) {
      *argb = g_named[i].argb;
      return 1;
    }
  }
  return 0;
}

static const char *dl_slice(const struct capy_dl *dl, size_t off, size_t len) {
  if (len == 0u) return NULL;
  if (off > dl->string_len || len > dl->string_len - off) return NULL;
  return dl->strings + off;
}

int capyos_browser_render_pixels_ex(
    const struct capy_dl *dl, uint32_t *out, uint32_t out_w, uint32_t out_h,
    const struct capyos_browser_pixel_opts *opts,
    const struct capyos_browser_interactive_opts *iopts, int32_t scroll_x_arg,
    int32_t scroll_y_arg, struct capyos_browser_pixel_stats *stats) {
  struct capyos_browser_pixel_stats sink;
  uint32_t cw, ch, bg, fg, link;
  capyos_browser_image_resolver resolve_image = opts ? opts->resolve_image : 0;
  void *image_ctx = opts ? opts->image_ctx : 0;
  capyos_browser_video_resolver resolve_video = opts ? opts->resolve_video : 0;
  void *video_ctx = opts ? opts->video_ctx : 0;
  size_t n;
  int clipped_ignore = 0;

  if (stats == NULL) stats = &sink;
  stats->text_nodes = 0u;
  stats->rect_nodes = 0u;
  stats->image_nodes = 0u;
  stats->images_decoded = 0u;
  stats->link_nodes = 0u;
  stats->glyphs_drawn = 0u;
  stats->clipped = 0;
  stats->truncated = 0;
  stats->video_nodes = 0u;
  stats->videos_decoded = 0u;

  if (out == NULL || out_w == 0u || out_h == 0u || dl == NULL ||
      dl->version != CAPY_DL_VERSION) {
    stats->truncated = 1;
    return -1;
  }

  cw = (opts && opts->cell_w) ? opts->cell_w : CAPYOS_BROWSER_PX_DEFAULT_CELL_W;
  ch = (opts && opts->cell_h) ? opts->cell_h : CAPYOS_BROWSER_PX_DEFAULT_CELL_H;
  bg = (opts && opts->bg) ? opts->bg : CAPYOS_BROWSER_PX_BG;
  fg = (opts && opts->fg) ? opts->fg : CAPYOS_BROWSER_PX_FG;
  link = (opts && opts->link) ? opts->link : CAPYOS_BROWSER_PX_LINK;

  {
    int64_t scroll_x = (int64_t)scroll_x_arg;
    int64_t scroll_y = (int64_t)scroll_y_arg;
    px_fill(out, out_w, out_h, 0, 0, (int64_t)out_w, (int64_t)out_h, bg,
            &clipped_ignore);

    for (n = 0u; n < dl->node_count; ++n) {
      const struct capy_dl_node *nd = &dl->nodes[n];
      int64_t px = (int64_t)nd->x * (int64_t)cw - scroll_x;
      int64_t py = (int64_t)nd->y * (int64_t)ch - scroll_y;

      switch (nd->kind) {
      case CAPY_DL_RECT: {
        uint32_t color = bg;
        const char *cs = dl_slice(dl, nd->color_off, nd->color_len);
        stats->rect_nodes++;
        if (cs && parse_color(cs, nd->color_len, &color)) {
          px_fill(out, out_w, out_h, px, py, (int64_t)nd->width * (int64_t)cw,
                  (int64_t)nd->height * (int64_t)ch, color, &stats->clipped);
        }
        break;
      }
      case CAPY_DL_TEXT: {
        uint32_t color = fg;
        const char *cs = dl_slice(dl, nd->color_off, nd->color_len);
        const char *ts = dl_slice(dl, nd->text_off, nd->text_len);
        stats->text_nodes++;
        if (cs) (void)parse_color(cs, nd->color_len, &color);
        px_draw_text_run(out, out_w, out_h, px, py, (int64_t)out_w, cw, ch, ts,
                         nd->text_len, color, 0, stats);
        break;
      }
      case CAPY_DL_IMAGE: {
        int64_t w = (int64_t)(nd->width > 0 ? nd->width : 10) * (int64_t)cw;
        int64_t h = (int64_t)(nd->height > 0 ? nd->height : 3) * (int64_t)ch;
        const char *ls = dl_slice(dl, nd->label_off, nd->label_len);
        stats->image_nodes++;
        if (resolve_image != 0 && nd->url_len > 0u) {
          const char *src = dl_slice(dl, nd->url_off, nd->url_len);
          const uint32_t *ipx = 0;
          uint32_t iw = 0u, ih = 0u;
          if (src != 0 &&
              resolve_image(image_ctx, src, nd->url_len, &ipx, &iw, &ih) == 1 &&
              ipx != 0 && iw > 0u && ih > 0u) {
            px_blit_scaled(out, out_w, out_h, px, py, w, h, ipx, iw, ih,
                           &stats->clipped);
            stats->images_decoded++;
            break;
          }
        }
        px_fill(out, out_w, out_h, px, py, w, h, 0xFFE8E8E8u, &stats->clipped);
        px_border(out, out_w, out_h, px, py, w, h, 1, 0xFF888888u);
        if (ls) {
          px_draw_text_run(out, out_w, out_h, px + 2, py + 2, px + w, cw, ch,
                           ls, nd->label_len, 0xFF555555u, 0, stats);
        }
        break;
      }
      case CAPY_DL_LINK: {
        int64_t w = (int64_t)(nd->width > 0 ? nd->width : 1) * (int64_t)cw;
        int64_t uy =
            py + (int64_t)(nd->height > 0 ? nd->height : 1) * (int64_t)ch - 1;
        stats->link_nodes++;
        px_fill(out, out_w, out_h, px, uy, w, 1, link, &stats->clipped);
        break;
      }
      case CAPY_DL_VIDEO: {
        int64_t w = (int64_t)(nd->width > 0 ? nd->width : 32) * (int64_t)cw;
        int64_t h = (int64_t)(nd->height > 0 ? nd->height : 12) * (int64_t)ch;
        int drawn_frame = 0, playing = 0;
        uint32_t fidx = 0u, fcnt = 0u;
        int64_t bar_h = (h >= 28) ? 20 : 0;
        int64_t content_h = h - bar_h;
        stats->video_nodes++;
        if (resolve_video != 0 && nd->url_len > 0u) {
          const char *src = dl_slice(dl, nd->url_off, nd->url_len);
          const uint32_t *vpx = 0;
          uint32_t vw = 0u, vh = 0u;
          if (src != 0 &&
              resolve_video(video_ctx, src, nd->url_len, nd->dom_node,
                            nd->media_flags, &vpx, &vw, &vh, &playing, &fidx,
                            &fcnt) == 1 &&
              vpx != 0 && vw > 0u && vh > 0u) {
            px_blit_scaled(out, out_w, out_h, px, py, w, content_h, vpx, vw, vh,
                           &stats->clipped);
            stats->videos_decoded++;
            drawn_frame = 1;
          }
        }
        if (!drawn_frame && resolve_image != 0 && nd->poster_len > 0u) {
          const char *psrc = dl_slice(dl, nd->poster_off, nd->poster_len);
          const uint32_t *ipx = 0;
          uint32_t iw = 0u, ih = 0u;
          if (psrc != 0 &&
              resolve_image(image_ctx, psrc, nd->poster_len, &ipx, &iw, &ih) ==
                  1 &&
              ipx != 0 && iw > 0u && ih > 0u) {
            px_blit_scaled(out, out_w, out_h, px, py, w, content_h, ipx, iw, ih,
                           &stats->clipped);
            drawn_frame = 1;
          }
        }
        if (!drawn_frame) {
          px_fill(out, out_w, out_h, px, py, w, content_h, 0xFF1E2430u,
                  &stats->clipped);
          px_draw_text_run(out, out_w, out_h, px + 8, py + 6, px + w, cw, ch,
                           "VIDEO", 5u, 0xFFE2E8F0u, 0, stats);
        }
        px_border(out, out_w, out_h, px, py, w, h, 1, 0xFF475569u);
        if (bar_h > 0 && ((nd->media_flags & CAPY_DL_MEDIA_CONTROLS) != 0u ||
                          !drawn_frame || fcnt > 0u)) {
          int64_t by = py + content_h;
          const char *lbl = playing ? "PAUSE" : "PLAY";
          uint32_t pill = playing ? 0xFF16A34Au : 0xFF0F8A73u;
          int64_t track_x = px + 60;
          int64_t track_w = w - 68;
          px_fill(out, out_w, out_h, px + 1, by, w - 2, bar_h - 1, 0xFF0F172Au,
                  &clipped_ignore);
          px_fill(out, out_w, out_h, px + 4, by + 3, 50, bar_h - 6, pill,
                  &clipped_ignore);
          px_draw_text_run(out, out_w, out_h, px + 8, by + 5, px + 54, 8u, 10u,
                           lbl, playing ? 5u : 4u, 0xFFFFFFFFu, 0, stats);
          if (track_w > 8) {
            int64_t prog = 0;
            px_fill(out, out_w, out_h, track_x, by + 8, track_w, 4, 0xFF334155u,
                    &clipped_ignore);
            if (fcnt > 1u)
              prog = (track_w * (int64_t)((fidx % fcnt) + 1u)) / (int64_t)fcnt;
            else if (fcnt == 1u)
              prog = track_w;
            if (prog > 0)
              px_fill(out, out_w, out_h, track_x, by + 8, prog, 4, 0xFF38BDF8u,
                      &clipped_ignore);
          }
        }
        break;
      }
      case CAPY_DL_INPUT: {
        if ((nd->media_flags & CAPY_DL_INPUT_HIDDEN) != 0u) break;
        {
          int64_t w = (int64_t)(nd->width > 0 ? nd->width : 28) * (int64_t)cw;
          int64_t h = (int64_t)(nd->height > 0 ? nd->height : 2) * (int64_t)ch;
          int focused = (iopts != NULL &&
                         iopts->focused_input_dom_node == nd->dom_node &&
                         nd->dom_node != CAPY_DOM_NONE);
          int is_pw = (nd->media_flags & CAPY_DL_INPUT_PASSWORD) != 0u;
          const char *txt = NULL;
          size_t tlen = 0u;
          uint32_t tcol = 0xFF0F172Au;
          if (h < 22) h = 22;
          px_fill(out, out_w, out_h, px, py, w, h, 0xFFFFFFFFu, &stats->clipped);
          px_border(out, out_w, out_h, px, py, w, h, focused ? 2 : 1,
                    focused ? 0xFF0F8A73u : 0xFF94A3B8u);
          if (focused && iopts->focused_input_text) {
            txt = iopts->focused_input_text;
            tlen = iopts->focused_input_len;
          } else if (nd->text_len > 0u) {
            txt = dl_slice(dl, nd->text_off, nd->text_len);
            tlen = nd->text_len;
          } else if (nd->label_len > 0u) {
            txt = dl_slice(dl, nd->label_off, nd->label_len);
            tlen = nd->label_len;
            tcol = 0xFF64748Bu;
            is_pw = 0;
          }
          if (txt && tlen > 0u) {
            px_draw_text_run(out, out_w, out_h, px + 6, py + (h - (int64_t)ch) / 2,
                             px + w - 6, cw, ch, txt, tlen, tcol, is_pw, stats);
          }
          if (focused) {
            int64_t caret_x =
                px + 6 + (int64_t)iopts->focused_input_cursor * (int64_t)cw;
            if (caret_x < px + w - 4)
              px_fill(out, out_w, out_h, caret_x, py + 4, 2, h - 8, 0xFF0F8A73u,
                      &clipped_ignore);
          }
        }
        break;
      }
      case CAPY_DL_BUTTON: {
        int64_t w = (int64_t)(nd->width > 0 ? nd->width : 12) * (int64_t)cw;
        int64_t h = (int64_t)(nd->height > 0 ? nd->height : 2) * (int64_t)ch;
        const char *lbl = dl_slice(dl, nd->text_off, nd->text_len);
        size_t llen = nd->text_len;
        if (!lbl || llen == 0u) {
          lbl = dl_slice(dl, nd->label_off, nd->label_len);
          llen = nd->label_len;
        }
        if (!lbl || llen == 0u) {
          lbl = "Enviar";
          llen = 6u;
        }
        if (h < 22) h = 22;
        px_fill(out, out_w, out_h, px, py, w, h, 0xFF0F8A73u, &stats->clipped);
        px_border(out, out_w, out_h, px, py, w, h, 1, 0xFF0B6B59u);
        px_draw_text_run(out, out_w, out_h, px + 8, py + (h - (int64_t)ch) / 2,
                         px + w - 4, cw, ch, lbl, llen, 0xFFFFFFFFu, 0, stats);
        break;
      }
      case CAPY_DL_CANVAS: {
        int64_t w = (int64_t)(nd->width > 0 ? nd->width : 40) * (int64_t)cw;
        int64_t h = (int64_t)(nd->height > 0 ? nd->height : 15) * (int64_t)ch;
        int drew = 0;
        if (iopts && iopts->resolve_canvas) {
          const uint32_t *cpx = 0;
          uint32_t cw_px = 0u, ch_px = 0u;
          if (iopts->resolve_canvas(iopts->canvas_ctx, nd->dom_node, &cpx,
                                    &cw_px, &ch_px) == 1 &&
              cpx != 0 && cw_px > 0u && ch_px > 0u) {
            px_blit_scaled(out, out_w, out_h, px, py, w, h, cpx, cw_px, ch_px,
                           &stats->clipped);
            drew = 1;
          }
        }
        if (!drew) {
          px_fill(out, out_w, out_h, px, py, w, h, 0xFF0F172Au, &stats->clipped);
        }
        px_border(out, out_w, out_h, px, py, w, h, 1, 0xFF334155u);
        break;
      }
      case CAPY_DL_HR: {
        int64_t w = (int64_t)(nd->width > 0 ? nd->width : 40) * (int64_t)cw;
        px_fill(out, out_w, out_h, px, py + (int64_t)(ch / 2u), w, 1,
                0xFFCBD5E1u, &stats->clipped);
        break;
      }
      default:
        break;
      }
    }
  }

  if (dl->truncated) stats->truncated = 1;
  return 0;
}

int capyos_browser_render_pixels_scrolled(
    const struct capy_dl *dl, uint32_t *out, uint32_t out_w, uint32_t out_h,
    const struct capyos_browser_pixel_opts *opts, int32_t scroll_x,
    int32_t scroll_y, struct capyos_browser_pixel_stats *stats) {
  return capyos_browser_render_pixels_ex(dl, out, out_w, out_h, opts, NULL,
                                         scroll_x, scroll_y, stats);
}

int capyos_browser_render_pixels(const struct capy_dl *dl, uint32_t *out,
                                 uint32_t out_w, uint32_t out_h,
                                 const struct capyos_browser_pixel_opts *opts,
                                 struct capyos_browser_pixel_stats *stats) {
  return capyos_browser_render_pixels_ex(dl, out, out_w, out_h, opts, NULL, 0,
                                         0, stats);
}

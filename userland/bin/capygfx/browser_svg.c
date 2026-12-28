/*
 * userland/bin/capygfx/browser_svg.c — Freestanding anti-aliased inline <svg>
 * rasterizer directly walking CapyBrowser DOM elements (zero malloc, no float
 * libm dependencies other than simple integer/fixed/inline sqrt).
 */
#include "browser_svg.h"

#if defined(__STDC_HOSTED__) && (__STDC_HOSTED__ == 1)
#include <stdlib.h>
#define SVG_HOST_BUILD 1
#else
#include <capylibc/capylibc.h>
#define SVG_HOST_BUILD 0
#endif

#define SVG_RASTER_MAX_DIM 512u
#define SVG_DATA_URI_RAW_MAX (256u * 1024u)

static struct capy_dom_doc *g_svg_dom;
static uint32_t *g_svg_raster;
static uint8_t *g_svg_raw;

static void *svg_lazy_alloc(size_t bytes) {
#if SVG_HOST_BUILD
  return calloc(1u, bytes);
#else
  void *p = capy_mmap(NULL, bytes, CAPY_PROT_READ | CAPY_PROT_WRITE, 0u);
  return (p && p != (void *)-1) ? p : NULL;
#endif
}

struct svg_state {
  uint32_t *out;
  uint32_t ow, oh;
  int32_t dx, dy, dw, dh;
  int32_t cx0, cy0, cx1, cy1;
  float vb_x, vb_y, vb_w, vb_h;
  float sx, sy;
  float tx, ty;
  float gs_x, gs_y;
};

struct svg_pt {
  float x, y;
};

#define SVG_MAX_PTS 256u

static float svg_abs(float v) { return v < 0.0f ? -v : v; }

static float svg_sqrt(float x) {
  float r;
  int i;
  if (x <= 0.0f) return 0.0f;
  r = x;
  if (r < 1.0f) r = 1.0f;
  for (i = 0; i < 12; ++i) r = 0.5f * (r + x / r);
  return r;
}

static char svg_lower(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static int svg_eq(const char *a, const char *b) {
  size_t i = 0u;
  if (!a || !b) return 0;
  while (a[i] && b[i] && a[i] == b[i]) i++;
  return a[i] == '\0' && b[i] == '\0';
}

static int svg_eq_ci_n(const char *a, size_t n, const char *lit) {
  size_t i;
  for (i = 0u; i < n; ++i) {
    if (!lit[i] || svg_lower(a[i]) != lit[i]) return 0;
  }
  return lit[n] == '\0';
}

static int svg_hex(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static int svg_parse_color(const char *s, size_t len, uint32_t *argb_out) {
  size_t i = 0u;
  if (!s) return 0;
  while (i < len && (s[i] == ' ' || s[i] == '\t')) i++;
  while (len > i && (s[len - 1u] == ' ' || s[len - 1u] == '\t')) len--;
  s += i;
  len -= i;
  if (len == 0u || svg_eq_ci_n(s, len, "none") ||
      svg_eq_ci_n(s, len, "transparent"))
    return 0;
  if (s[0] == '#') {
    if (len == 4u) {
      int r = svg_hex(s[1]), g = svg_hex(s[2]), b = svg_hex(s[3]);
      if (r < 0 || g < 0 || b < 0) return 0;
      *argb_out = 0xFF000000u | ((uint32_t)(r * 17) << 16) |
                  ((uint32_t)(g * 17) << 8) | (uint32_t)(b * 17);
      return 1;
    }
    if (len == 7u) {
      uint32_t v = 0u;
      for (i = 1u; i < 7u; ++i) {
        int h = svg_hex(s[i]);
        if (h < 0) return 0;
        v = (v << 4) | (uint32_t)h;
      }
      *argb_out = 0xFF000000u | v;
      return 1;
    }
    return 0;
  }
  if (svg_eq_ci_n(s, len, "black")) { *argb_out = 0xFF000000u; return 1; }
  if (svg_eq_ci_n(s, len, "white")) { *argb_out = 0xFFFFFFFFu; return 1; }
  if (svg_eq_ci_n(s, len, "red")) { *argb_out = 0xFFFF0000u; return 1; }
  if (svg_eq_ci_n(s, len, "green")) { *argb_out = 0xFF008000u; return 1; }
  if (svg_eq_ci_n(s, len, "blue")) { *argb_out = 0xFF0000FFu; return 1; }
  if (svg_eq_ci_n(s, len, "teal")) { *argb_out = 0xFF008080u; return 1; }
  if (svg_eq_ci_n(s, len, "gray") || svg_eq_ci_n(s, len, "grey")) {
    *argb_out = 0xFF808080u;
    return 1;
  }
  if (svg_eq_ci_n(s, len, "yellow")) { *argb_out = 0xFFFFFF00u; return 1; }
  if (svg_eq_ci_n(s, len, "orange")) { *argb_out = 0xFFFFA500u; return 1; }
  if (svg_eq_ci_n(s, len, "currentcolor")) { *argb_out = 0xFF0F172Au; return 1; }
  if (len >= 5u && svg_lower(s[0]) == 'r' && svg_lower(s[1]) == 'g' &&
      svg_lower(s[2]) == 'b') {
    int c[4] = {0, 0, 0, 255};
    int ci = 0, have = 0, cur = 0;
    for (i = 3u; i < len && ci < 3; ++i) {
      if (s[i] >= '0' && s[i] <= '9') {
        cur = cur * 10 + (s[i] - '0');
        have = 1;
      } else if (have) {
        c[ci++] = cur > 255 ? 255 : cur;
        cur = 0;
        have = 0;
      }
    }
    if (ci < 3 && have) c[ci++] = cur > 255 ? 255 : cur;
    if (ci >= 3) {
      *argb_out = ((uint32_t)c[3] << 24) | ((uint32_t)c[0] << 16) |
                  ((uint32_t)c[1] << 8) | (uint32_t)c[2];
      return 1;
    }
  }
  return 0;
}

static int svg_parse_float(const char *s, size_t len, size_t *pos, float *out) {
  size_t i = *pos;
  float sign = 1.0f, val = 0.0f, frac = 0.1f;
  int any = 0;
  while (i < len && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' ||
                     s[i] == '\r' || s[i] == ','))
    i++;
  if (i >= len) { *pos = i; return 0; }
  if (s[i] == '-') { sign = -1.0f; i++; }
  else if (s[i] == '+') { i++; }
  while (i < len && s[i] >= '0' && s[i] <= '9') {
    val = val * 10.0f + (float)(s[i] - '0');
    i++;
    any = 1;
  }
  if (i < len && s[i] == '.') {
    i++;
    while (i < len && s[i] >= '0' && s[i] <= '9') {
      val += (float)(s[i] - '0') * frac;
      frac *= 0.1f;
      i++;
      any = 1;
    }
  }
  if (!any) { *pos = i; return 0; }
  if (i < len && (s[i] == 'e' || s[i] == 'E')) {
    int esign = 1, exp = 0;
    size_t j = i + 1u;
    if (j < len && (s[j] == '-' || s[j] == '+')) {
      esign = (s[j] == '-') ? -1 : 1;
      j++;
    }
    if (j < len && s[j] >= '0' && s[j] <= '9') {
      while (j < len && s[j] >= '0' && s[j] <= '9') {
        if (exp < 30) exp = exp * 10 + (s[j] - '0');
        j++;
      }
      while (exp-- > 0) val = (esign < 0) ? (val * 0.1f) : (val * 10.0f);
      i = j;
    }
  }
  if (i + 1u < len && (s[i] == 'p' && s[i + 1u] == 'x')) i += 2u;
  *pos = i;
  *out = sign * val;
  return 1;
}

static float svg_attr_float(const struct capy_dom_doc *dom,
                            const struct capy_dom_node *nd, const char *name,
                            float def_val) {
  size_t off = 0u, len = 0u, pos = 0u;
  float v = def_val;
  if (!capy_dom_find_attr(dom, nd, name, &off, &len)) return def_val;
  if (!svg_parse_float(dom->strings + off, len, &pos, &v)) return def_val;
  return v;
}

static void svg_blend(const struct svg_state *st, int32_t x, int32_t y,
                      uint32_t argb, uint32_t cov) {
  uint32_t a, d, inv, rb, g;
  if (x < 0 || y < 0 || x >= (int32_t)st->ow || y >= (int32_t)st->oh) return;
  if (x < st->cx0 || x >= st->cx1 || y < st->cy0 || y >= st->cy1) return;
  if (x < st->dx || x >= st->dx + st->dw || y < st->dy || y >= st->dy + st->dh)
    return;
  a = (((argb >> 24) & 0xFFu) * cov + 127u) / 255u;
  if (a == 0u) return;
  if (a >= 255u) {
    st->out[(size_t)y * st->ow + (size_t)x] = 0xFF000000u | (argb & 0x00FFFFFFu);
    return;
  }
  d = st->out[(size_t)y * st->ow + (size_t)x];
  inv = 256u - a;
  rb = (((d & 0x00FF00FFu) * inv + (argb & 0x00FF00FFu) * a) >> 8) & 0x00FF00FFu;
  g = ((((d >> 8) & 0xFFu) * inv + ((argb >> 8) & 0xFFu) * a) >> 8) & 0xFFu;
  st->out[(size_t)y * st->ow + (size_t)x] = 0xFF000000u | rb | (g << 8);
}

static uint32_t svg_cov_dist(float dist) {
  if (dist <= -0.5f) return 255u;
  if (dist >= 0.5f) return 0u;
  return (uint32_t)((0.5f - dist) * 255.0f);
}

static void svg_draw_round_rect(const struct svg_state *st, float x, float y,
                                float w, float h, float rx, float ry,
                                int has_fill, uint32_t fill, int has_stroke,
                                uint32_t stroke, float sw) {
  float px0 = (x - st->vb_x) * st->sx + (float)st->dx;
  float py0 = (y - st->vb_y) * st->sy + (float)st->dy;
  float pw = w * st->sx, ph = h * st->sy;
  float pr = ((rx > ry ? rx : ry) * (st->sx + st->sy) * 0.5f);
  float psw = sw * (st->sx + st->sy) * 0.5f;
  float cx = px0 + pw * 0.5f, cy = py0 + ph * 0.5f;
  float hw = pw * 0.5f, hh = ph * 0.5f;
  int32_t ix0 = (int32_t)(px0 - psw - 2.0f), iy0 = (int32_t)(py0 - psw - 2.0f);
  int32_t ix1 = (int32_t)(px0 + pw + psw + 2.0f), iy1 = (int32_t)(py0 + ph + psw + 2.0f);
  int32_t py, px;
  if (pr > hw) pr = hw;
  if (pr > hh) pr = hh;
  if (pr < 0.0f) pr = 0.0f;
  for (py = iy0; py <= iy1; ++py) {
    float qy = svg_abs((float)py + 0.5f - cy) - (hh - pr);
    for (px = ix0; px <= ix1; ++px) {
      float qx = svg_abs((float)px + 0.5f - cx) - (hw - pr);
      float mx = qx > 0.0f ? qx : 0.0f;
      float my = qy > 0.0f ? qy : 0.0f;
      float in = qx > qy ? qx : qy;
      float d = svg_sqrt(mx * mx + my * my) + (in < 0.0f ? in : 0.0f) - pr;
      if (has_fill) {
        uint32_t cov = svg_cov_dist(d);
        if (cov > 0u) svg_blend(st, px, py, fill, cov);
      }
      if (has_stroke && psw > 0.0f) {
        float sd = svg_abs(d) - psw * 0.5f;
        uint32_t cov = svg_cov_dist(sd);
        if (cov > 0u) svg_blend(st, px, py, stroke, cov);
      }
    }
  }
}

static void svg_draw_ellipse(const struct svg_state *st, float cx, float cy,
                             float rx, float ry, int has_fill, uint32_t fill,
                             int has_stroke, uint32_t stroke, float sw) {
  float pcx = (cx - st->vb_x) * st->sx + (float)st->dx;
  float pcy = (cy - st->vb_y) * st->sy + (float)st->dy;
  float prx = rx * st->sx, pry = ry * st->sy;
  float psw = sw * (st->sx + st->sy) * 0.5f;
  float avg_r = (prx + pry) * 0.5f;
  int32_t ix0 = (int32_t)(pcx - prx - psw - 2.0f);
  int32_t iy0 = (int32_t)(pcy - pry - psw - 2.0f);
  int32_t ix1 = (int32_t)(pcx + prx + psw + 2.0f);
  int32_t iy1 = (int32_t)(pcy + pry + psw + 2.0f);
  int32_t py, px;
  if (prx <= 0.1f || pry <= 0.1f) return;
  for (py = iy0; py <= iy1; ++py) {
    float ny = ((float)py + 0.5f - pcy) / pry;
    for (px = ix0; px <= ix1; ++px) {
      float nx = ((float)px + 0.5f - pcx) / prx;
      float d = (svg_sqrt(nx * nx + ny * ny) - 1.0f) * avg_r;
      if (has_fill) {
        uint32_t cov = svg_cov_dist(d);
        if (cov > 0u) svg_blend(st, px, py, fill, cov);
      }
      if (has_stroke && psw > 0.0f) {
        uint32_t cov = svg_cov_dist(svg_abs(d) - psw * 0.5f);
        if (cov > 0u) svg_blend(st, px, py, stroke, cov);
      }
    }
  }
}

static float svg_seg_dist(float px, float py, float ax, float ay, float bx,
                          float by) {
  float dx = bx - ax, dy = by - ay;
  float len2 = dx * dx + dy * dy;
  float t = 0.0f, cx, cy;
  if (len2 > 1e-6f) {
    t = ((px - ax) * dx + (py - ay) * dy) / len2;
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
  }
  cx = ax + t * dx;
  cy = ay + t * dy;
  return svg_sqrt((px - cx) * (px - cx) + (py - cy) * (py - cy));
}

static void svg_draw_poly(const struct svg_state *st, const struct svg_pt *pts,
                          size_t count, int closed, int has_fill, uint32_t fill,
                          int has_stroke, uint32_t stroke, float sw) {
  float minx = 1e9f, miny = 1e9f, maxx = -1e9f, maxy = -1e9f;
  float psw = sw * (st->sx + st->sy) * 0.5f;
  size_t i;
  int32_t ix0, iy0, ix1, iy1, px, py;
  if (count < 2u) return;
  for (i = 0u; i < count; ++i) {
    if (pts[i].x < minx) minx = pts[i].x;
    if (pts[i].y < miny) miny = pts[i].y;
    if (pts[i].x > maxx) maxx = pts[i].x;
    if (pts[i].y > maxy) maxy = pts[i].y;
  }
  ix0 = (int32_t)(minx - psw - 2.0f);
  iy0 = (int32_t)(miny - psw - 2.0f);
  ix1 = (int32_t)(maxx + psw + 2.0f);
  iy1 = (int32_t)(maxy + psw + 2.0f);
  if (ix0 < st->dx) ix0 = st->dx;
  if (iy0 < st->dy) iy0 = st->dy;
  if (ix1 >= st->dx + st->dw) ix1 = st->dx + st->dw - 1;
  if (iy1 >= st->dy + st->dh) iy1 = st->dy + st->dh - 1;

  for (py = iy0; py <= iy1; ++py) {
    float fy = (float)py + 0.5f;
    for (px = ix0; px <= ix1; ++px) {
      float fx = (float)px + 0.5f;
      if (has_fill && closed && count >= 3u) {
        int inside = 0;
        size_t j = count - 1u;
        for (i = 0u; i < count; j = i++) {
          float yi = pts[i].y, yj = pts[j].y;
          if (((yi > fy) != (yj > fy)) &&
              (fx < (pts[j].x - pts[i].x) * (fy - yi) / (yj - yi) + pts[i].x))
            inside = !inside;
        }
        if (inside) svg_blend(st, px, py, fill, 255u);
      }
      if (has_stroke && psw > 0.0f) {
        float best = 1e9f;
        size_t segs = closed ? count : count - 1u;
        for (i = 0u; i < segs; ++i) {
          size_t ni = (i + 1u < count) ? (i + 1u) : 0u;
          float d = svg_seg_dist(fx, fy, pts[i].x, pts[i].y, pts[ni].x, pts[ni].y);
          if (d < best) best = d;
        }
        {
          uint32_t cov = svg_cov_dist(best - psw * 0.5f);
          if (cov > 0u) svg_blend(st, px, py, stroke, cov);
        }
      }
    }
  }
}

static void svg_push_pt(const struct svg_state *st, struct svg_pt *pts,
                        size_t *cnt, float x, float y) {
  if (*cnt >= SVG_MAX_PTS) return;
  pts[*cnt].x = (x - st->vb_x) * st->sx + (float)st->dx;
  pts[*cnt].y = (y - st->vb_y) * st->sy + (float)st->dy;
  (*cnt)++;
}

static void svg_draw_path(const struct svg_state *st, const char *d, size_t len,
                          int has_fill, uint32_t fill, int has_stroke,
                          uint32_t stroke, float sw) {
  struct svg_pt pts[SVG_MAX_PTS];
  size_t cnt = 0u, pos = 0u;
  char cmd = 0;
  float cx = 0.0f, cy = 0.0f, sx = 0.0f, sy = 0.0f;
  int closed = 0;
  while (pos < len) {
    while (pos < len && (d[pos] == ' ' || d[pos] == '\t' || d[pos] == '\n' ||
                         d[pos] == '\r' || d[pos] == ','))
      pos++;
    if (pos >= len) break;
    if ((d[pos] >= 'A' && d[pos] <= 'Z') || (d[pos] >= 'a' && d[pos] <= 'z')) {
      cmd = d[pos++];
    }
    if (cmd == 'Z' || cmd == 'z') {
      closed = 1;
      cx = sx;
      cy = sy;
      if (cnt >= 2u)
        svg_draw_poly(st, pts, cnt, closed, has_fill, fill, has_stroke, stroke, sw);
      cnt = 0u;
      closed = 0;
      cmd = 0;
      continue;
    }
    if (cmd == 'M' || cmd == 'm') {
      float x, y;
      if (!svg_parse_float(d, len, &pos, &x) || !svg_parse_float(d, len, &pos, &y))
        break;
      if (cnt >= 2u)
        svg_draw_poly(st, pts, cnt, closed, has_fill, fill, has_stroke, stroke, sw);
      cnt = 0u;
      closed = 0;
      if (cmd == 'm') { cx += x; cy += y; cmd = 'l'; }
      else { cx = x; cy = y; cmd = 'L'; }
      sx = cx;
      sy = cy;
      svg_push_pt(st, pts, &cnt, cx, cy);
    } else if (cmd == 'L' || cmd == 'l') {
      float x, y;
      if (!svg_parse_float(d, len, &pos, &x) || !svg_parse_float(d, len, &pos, &y))
        break;
      if (cmd == 'l') { cx += x; cy += y; } else { cx = x; cy = y; }
      svg_push_pt(st, pts, &cnt, cx, cy);
    } else if (cmd == 'H' || cmd == 'h') {
      float x;
      if (!svg_parse_float(d, len, &pos, &x)) break;
      cx = (cmd == 'h') ? (cx + x) : x;
      svg_push_pt(st, pts, &cnt, cx, cy);
    } else if (cmd == 'V' || cmd == 'v') {
      float y;
      if (!svg_parse_float(d, len, &pos, &y)) break;
      cy = (cmd == 'v') ? (cy + y) : y;
      svg_push_pt(st, pts, &cnt, cx, cy);
    } else if (cmd == 'Q' || cmd == 'q') {
      float x1, y1, x2, y2;
      int k;
      if (!svg_parse_float(d, len, &pos, &x1) || !svg_parse_float(d, len, &pos, &y1) ||
          !svg_parse_float(d, len, &pos, &x2) || !svg_parse_float(d, len, &pos, &y2))
        break;
      if (cmd == 'q') { x1 += cx; y1 += cy; x2 += cx; y2 += cy; }
      for (k = 1; k <= 8; ++k) {
        float t = (float)k / 8.0f, it = 1.0f - t;
        float bx = it * it * cx + 2.0f * it * t * x1 + t * t * x2;
        float by = it * it * cy + 2.0f * it * t * y1 + t * t * y2;
        svg_push_pt(st, pts, &cnt, bx, by);
      }
      cx = x2;
      cy = y2;
    } else if (cmd == 'C' || cmd == 'c') {
      float x1, y1, x2, y2, x3, y3;
      int k;
      if (!svg_parse_float(d, len, &pos, &x1) || !svg_parse_float(d, len, &pos, &y1) ||
          !svg_parse_float(d, len, &pos, &x2) || !svg_parse_float(d, len, &pos, &y2) ||
          !svg_parse_float(d, len, &pos, &x3) || !svg_parse_float(d, len, &pos, &y3))
        break;
      if (cmd == 'c') { x1 += cx; y1 += cy; x2 += cx; y2 += cy; x3 += cx; y3 += cy; }
      for (k = 1; k <= 8; ++k) {
        float t = (float)k / 8.0f, it = 1.0f - t;
        float bx = it * it * it * cx + 3.0f * it * it * t * x1 +
                   3.0f * it * t * t * x2 + t * t * t * x3;
        float by = it * it * it * cy + 3.0f * it * it * t * y1 +
                   3.0f * it * t * t * y2 + t * t * t * y3;
        svg_push_pt(st, pts, &cnt, bx, by);
      }
      cx = x3;
      cy = y3;
    } else {
      break;
    }
  }
  if (cnt >= 2u)
    svg_draw_poly(st, pts, cnt, closed, has_fill, fill, has_stroke, stroke, sw);
}

static void svg_apply_transform(const char *s, size_t len,
                                struct svg_state *st) {
  size_t i = 0u;
  while (i < len) {
    while (i < len && (s[i] == ' ' || s[i] == '\t' || s[i] == ',' ||
                       s[i] == '\n' || s[i] == '\r'))
      i++;
    if (i + 9u < len && svg_eq_ci_n(s + i, 9u, "translate") && s[i + 9u] == '(') {
      float dx = 0.0f, dy = 0.0f;
      size_t p = i + 10u;
      if (svg_parse_float(s, len, &p, &dx)) {
        (void)svg_parse_float(s, len, &p, &dy);
        st->tx += dx * st->gs_x;
        st->ty += dy * st->gs_y;
      }
      while (p < len && s[p] != ')') p++;
      i = (p < len) ? (p + 1u) : len;
    } else if (i + 5u < len && svg_eq_ci_n(s + i, 5u, "scale") && s[i + 5u] == '(') {
      float sx = 1.0f, sy = 1.0f;
      size_t p = i + 6u;
      if (svg_parse_float(s, len, &p, &sx)) {
        if (!svg_parse_float(s, len, &p, &sy)) sy = sx;
        st->gs_x *= sx;
        st->gs_y *= sy;
      }
      while (p < len && s[p] != ')') p++;
      i = (p < len) ? (p + 1u) : len;
    } else {
      i++;
    }
  }
}

static void svg_walk_children(const struct capy_dom_doc *dom, size_t parent,
                              const struct svg_state *st_in, int inh_fill_on,
                              uint32_t inh_fill, int inh_stroke_on,
                              uint32_t inh_stroke, float inh_sw, int *drawn) {
  size_t c = dom->nodes[parent].first_child;
  while (c != CAPY_DOM_NONE && c < dom->node_count) {
    const struct capy_dom_node *nd = &dom->nodes[c];
    if (nd->type == CAPY_DOM_ELEMENT) {
      struct svg_state local = *st_in;
      const struct svg_state *st = &local;
      int has_fill = inh_fill_on, has_stroke = inh_stroke_on;
      uint32_t fill = inh_fill, stroke = inh_stroke;
      float sw = svg_attr_float(dom, nd, "stroke-width", inh_sw);
      size_t off = 0u, len = 0u;
      if (capy_dom_find_attr(dom, nd, "transform", &off, &len)) {
        svg_apply_transform(dom->strings + off, len, &local);
        local.sx = ((float)local.dw / local.vb_w) * local.gs_x;
        local.sy = ((float)local.dh / local.vb_h) * local.gs_y;
        local.dx = st_in->dx + (int32_t)(local.tx * ((float)local.dw / local.vb_w));
        local.dy = st_in->dy + (int32_t)(local.ty * ((float)local.dh / local.vb_h));
      }
      if (capy_dom_find_attr(dom, nd, "fill", &off, &len)) {
        has_fill = svg_parse_color(dom->strings + off, len, &fill);
      }
      if (capy_dom_find_attr(dom, nd, "stroke", &off, &len)) {
        has_stroke = svg_parse_color(dom->strings + off, len, &stroke);
      }
      if (capy_dom_find_attr(dom, nd, "fill-opacity", &off, &len)) {
        size_t op = 0u;
        float ov = 1.0f;
        if (svg_parse_float(dom->strings + off, len, &op, &ov)) {
          uint32_t a;
          if (ov < 0.0f) ov = 0.0f;
          if (ov > 1.0f) ov = 1.0f;
          a = (uint32_t)(ov * 255.0f);
          fill = (a << 24) | (fill & 0x00FFFFFFu);
        }
      }
      if (capy_dom_find_attr(dom, nd, "opacity", &off, &len)) {
        size_t op = 0u;
        float ov = 1.0f;
        if (svg_parse_float(dom->strings + off, len, &op, &ov)) {
          uint32_t a;
          if (ov < 0.0f) ov = 0.0f;
          if (ov > 1.0f) ov = 1.0f;
          a = (uint32_t)(ov * 255.0f);
          fill = ((((fill >> 24) & 0xFFu) * a / 255u) << 24) | (fill & 0x00FFFFFFu);
          stroke = ((((stroke >> 24) & 0xFFu) * a / 255u) << 24) | (stroke & 0x00FFFFFFu);
        }
      }
      if (svg_eq(nd->name, "rect")) {
        float x = svg_attr_float(dom, nd, "x", 0.0f);
        float y = svg_attr_float(dom, nd, "y", 0.0f);
        float w = svg_attr_float(dom, nd, "width", 0.0f);
        float h = svg_attr_float(dom, nd, "height", 0.0f);
        float rx = svg_attr_float(dom, nd, "rx", 0.0f);
        float ry = svg_attr_float(dom, nd, "ry", rx);
        svg_draw_round_rect(st, x, y, w, h, rx, ry, has_fill, fill, has_stroke, stroke, sw);
        *drawn = 1;
      } else if (svg_eq(nd->name, "circle")) {
        float cx = svg_attr_float(dom, nd, "cx", 0.0f);
        float cy = svg_attr_float(dom, nd, "cy", 0.0f);
        float r = svg_attr_float(dom, nd, "r", 0.0f);
        svg_draw_ellipse(st, cx, cy, r, r, has_fill, fill, has_stroke, stroke, sw);
        *drawn = 1;
      } else if (svg_eq(nd->name, "ellipse")) {
        float cx = svg_attr_float(dom, nd, "cx", 0.0f);
        float cy = svg_attr_float(dom, nd, "cy", 0.0f);
        float rx = svg_attr_float(dom, nd, "rx", 0.0f);
        float ry = svg_attr_float(dom, nd, "ry", 0.0f);
        svg_draw_ellipse(st, cx, cy, rx, ry, has_fill, fill, has_stroke, stroke, sw);
        *drawn = 1;
      } else if (svg_eq(nd->name, "line")) {
        struct svg_pt lpts[2];
        lpts[0].x = (svg_attr_float(dom, nd, "x1", 0.0f) - st->vb_x) * st->sx + (float)st->dx;
        lpts[0].y = (svg_attr_float(dom, nd, "y1", 0.0f) - st->vb_y) * st->sy + (float)st->dy;
        lpts[1].x = (svg_attr_float(dom, nd, "x2", 0.0f) - st->vb_x) * st->sx + (float)st->dx;
        lpts[1].y = (svg_attr_float(dom, nd, "y2", 0.0f) - st->vb_y) * st->sy + (float)st->dy;
        svg_draw_poly(st, lpts, 2u, 0, 0, 0u, has_stroke ? has_stroke : 1,
                      has_stroke ? stroke : 0xFF000000u, sw);
        *drawn = 1;
      } else if (svg_eq(nd->name, "polygon") || svg_eq(nd->name, "polyline")) {
        if (capy_dom_find_attr(dom, nd, "points", &off, &len)) {
          struct svg_pt pts[SVG_MAX_PTS];
          size_t cnt = 0u, p = 0u;
          float px, py;
          while (svg_parse_float(dom->strings + off, len, &p, &px) &&
                 svg_parse_float(dom->strings + off, len, &p, &py)) {
            svg_push_pt(st, pts, &cnt, px, py);
          }
          svg_draw_poly(st, pts, cnt, svg_eq(nd->name, "polygon"), has_fill,
                        fill, has_stroke, stroke, sw);
          *drawn = 1;
        }
      } else if (svg_eq(nd->name, "path")) {
        if (capy_dom_find_attr(dom, nd, "d", &off, &len)) {
          svg_draw_path(st, dom->strings + off, len, has_fill, fill, has_stroke,
                        stroke, sw);
          *drawn = 1;
        }
      } else if (svg_eq(nd->name, "g")) {
        svg_walk_children(dom, c, st, has_fill, fill, has_stroke, stroke, sw, drawn);
      }
    }
    c = nd->next_sibling;
  }
}

int browser_svg_draw_dom_node_clipped(const struct capy_dom_doc *dom,
                                      size_t svg_node, uint32_t *out,
                                      uint32_t ow, uint32_t oh, int32_t dx,
                                      int32_t dy, int32_t dw, int32_t dh,
                                      int32_t cx0, int32_t cy0, int32_t cx1,
                                      int32_t cy1) {
  struct svg_state st;
  const struct capy_dom_node *nd;
  size_t off = 0u, len = 0u;
  int drawn = 0;
  if (!dom || !out || ow == 0u || oh == 0u || dw <= 0 || dh <= 0) return 0;
  if (svg_node >= dom->node_count) return 0;
  nd = &dom->nodes[svg_node];
  if (nd->type != CAPY_DOM_ELEMENT) return 0;

  st.out = out;
  st.ow = ow;
  st.oh = oh;
  st.dx = dx;
  st.dy = dy;
  st.dw = dw;
  st.dh = dh;
  st.cx0 = cx0 < 0 ? 0 : cx0;
  st.cy0 = cy0 < 0 ? 0 : cy0;
  st.cx1 = cx1 > (int32_t)ow ? (int32_t)ow : cx1;
  st.cy1 = cy1 > (int32_t)oh ? (int32_t)oh : cy1;
  if (dx > st.cx0) st.cx0 = dx;
  if (dy > st.cy0) st.cy0 = dy;
  if (dx + dw < st.cx1) st.cx1 = dx + dw;
  if (dy + dh < st.cy1) st.cy1 = dy + dh;
  if (st.cx1 <= st.cx0 || st.cy1 <= st.cy0) return 0;
  st.vb_x = 0.0f;
  st.vb_y = 0.0f;
  st.vb_w = svg_attr_float(dom, nd, "width", (float)dw);
  st.vb_h = svg_attr_float(dom, nd, "height", (float)dh);
  if (capy_dom_find_attr(dom, nd, "viewbox", &off, &len)) {
    size_t p = 0u;
    float vx, vy, vw, vh;
    if (svg_parse_float(dom->strings + off, len, &p, &vx) &&
        svg_parse_float(dom->strings + off, len, &p, &vy) &&
        svg_parse_float(dom->strings + off, len, &p, &vw) &&
        svg_parse_float(dom->strings + off, len, &p, &vh) &&
        vw > 0.0f && vh > 0.0f) {
      st.vb_x = vx;
      st.vb_y = vy;
      st.vb_w = vw;
      st.vb_h = vh;
    }
  }
  if (st.vb_w <= 0.0f) st.vb_w = (float)dw;
  if (st.vb_h <= 0.0f) st.vb_h = (float)dh;
  st.sx = (float)dw / st.vb_w;
  st.sy = (float)dh / st.vb_h;
  st.tx = 0.0f;
  st.ty = 0.0f;
  st.gs_x = 1.0f;
  st.gs_y = 1.0f;
  svg_walk_children(dom, svg_node, &st, 1, 0xFF000000u, 0, 0xFF000000u, 1.0f,
                    &drawn);
  return drawn;
}

int browser_svg_draw_dom_node(const struct capy_dom_doc *dom, size_t svg_node,
                              uint32_t *out, uint32_t ow, uint32_t oh,
                              int32_t dx, int32_t dy, int32_t dw, int32_t dh) {
  return browser_svg_draw_dom_node_clipped(dom, svg_node, out, ow, oh, dx, dy,
                                           dw, dh, 0, 0, (int32_t)ow,
                                           (int32_t)oh);
}

static size_t svg_find_root(const struct capy_dom_doc *dom) {
  size_t i;
  for (i = 0u; i < dom->node_count; ++i) {
    if (dom->nodes[i].type == CAPY_DOM_ELEMENT &&
        svg_eq(dom->nodes[i].name, "svg"))
      return i;
  }
  return CAPY_DOM_NONE;
}

int browser_svg_decode_bytes(const uint8_t *bytes, size_t len,
                             const uint32_t **px_out, uint32_t *w_out,
                             uint32_t *h_out) {
  size_t svg_idx, off = 0u, alen = 0u, i;
  float vw = 0.0f, vh = 0.0f;
  uint32_t w, h;
  if (!bytes || len == 0u || !px_out || !w_out || !h_out) return 0;
  if (!g_svg_dom) g_svg_dom = (struct capy_dom_doc *)svg_lazy_alloc(sizeof(*g_svg_dom));
  if (!g_svg_raster)
    g_svg_raster = (uint32_t *)svg_lazy_alloc((size_t)SVG_RASTER_MAX_DIM *
                                              SVG_RASTER_MAX_DIM * sizeof(uint32_t));
  if (!g_svg_dom || !g_svg_raster) return 0;
  if (capy_html_parse((const char *)bytes, len, g_svg_dom) != CAPY_DOM_OK) return 0;
  svg_idx = svg_find_root(g_svg_dom);
  if (svg_idx == CAPY_DOM_NONE) return 0;
  vw = svg_attr_float(g_svg_dom, &g_svg_dom->nodes[svg_idx], "width", 0.0f);
  vh = svg_attr_float(g_svg_dom, &g_svg_dom->nodes[svg_idx], "height", 0.0f);
  if ((vw <= 0.0f || vh <= 0.0f) &&
      capy_dom_find_attr(g_svg_dom, &g_svg_dom->nodes[svg_idx], "viewbox",
                         &off, &alen)) {
    size_t p = 0u;
    float vx, vy, vbw, vbh;
    if (svg_parse_float(g_svg_dom->strings + off, alen, &p, &vx) &&
        svg_parse_float(g_svg_dom->strings + off, alen, &p, &vy) &&
        svg_parse_float(g_svg_dom->strings + off, alen, &p, &vbw) &&
        svg_parse_float(g_svg_dom->strings + off, alen, &p, &vbh) &&
        vbw > 0.0f && vbh > 0.0f) {
      if (vw <= 0.0f) vw = vbw;
      if (vh <= 0.0f) vh = vbh;
    }
  }
  if (vw <= 0.0f) vw = 128.0f;
  if (vh <= 0.0f) vh = 128.0f;
  if (vw > (float)SVG_RASTER_MAX_DIM || vh > (float)SVG_RASTER_MAX_DIM) {
    float sc = (float)SVG_RASTER_MAX_DIM / (vw > vh ? vw : vh);
    vw *= sc;
    vh *= sc;
  }
  w = (uint32_t)(vw < 1.0f ? 1.0f : vw);
  h = (uint32_t)(vh < 1.0f ? 1.0f : vh);
  for (i = 0u; i < (size_t)w * h; ++i) g_svg_raster[i] = 0x00000000u;
  if (!browser_svg_draw_dom_node(g_svg_dom, svg_idx, g_svg_raster, w, h, 0, 0,
                                 (int32_t)w, (int32_t)h))
    return 0;
  *px_out = g_svg_raster;
  *w_out = w;
  *h_out = h;
  return 1;
}

static int svg_b64_val(unsigned char c) {
  if (c >= 'A' && c <= 'Z') return (int)(c - 'A');
  if (c >= 'a' && c <= 'z') return (int)(c - 'a' + 26);
  if (c >= '0' && c <= '9') return (int)(c - '0' + 52);
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

int browser_svg_decode_data_uri(const char *uri, size_t uri_len,
                                const uint32_t **px_out, uint32_t *w_out,
                                uint32_t *h_out) {
  size_t comma = 0u, i, raw_len = 0u;
  int is_b64 = 0;
  if (!uri || uri_len < 18u || !px_out || !w_out || !h_out) return 0;
  if (!svg_eq_ci_n(uri, 18u, "data:image/svg+xml")) return 0;
  if (!g_svg_raw) g_svg_raw = (uint8_t *)svg_lazy_alloc(SVG_DATA_URI_RAW_MAX);
  if (!g_svg_raw) return 0;
  while (comma < uri_len && uri[comma] != ',') comma++;
  if (comma >= uri_len || comma + 1u >= uri_len) return 0;
  for (i = 18u; i + 7u <= comma; ++i) {
    if (uri[i] == ';' && svg_eq_ci_n(uri + i + 1u, 6u, "base64")) {
      is_b64 = 1;
      break;
    }
  }
  if (is_b64) {
    uint32_t acc = 0u;
    unsigned int bits = 0u;
    for (i = comma + 1u; i < uri_len; ++i) {
      unsigned char c = (unsigned char)uri[i];
      int v;
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '=') continue;
      v = svg_b64_val(c);
      if (v < 0) return 0;
      acc = (acc << 6) | (uint32_t)v;
      bits += 6u;
      if (bits >= 8u) {
        bits -= 8u;
        if (raw_len >= SVG_DATA_URI_RAW_MAX) return 0;
        g_svg_raw[raw_len++] = (uint8_t)((acc >> bits) & 0xFFu);
      }
    }
  } else {
    for (i = comma + 1u; i < uri_len && raw_len < SVG_DATA_URI_RAW_MAX; ++i) {
      if (uri[i] == '%' && i + 2u < uri_len) {
        int hi = svg_hex(uri[i + 1u]), lo = svg_hex(uri[i + 2u]);
        if (hi >= 0 && lo >= 0) {
          g_svg_raw[raw_len++] = (uint8_t)((hi << 4) | lo);
          i += 2u;
          continue;
        }
      }
      g_svg_raw[raw_len++] = (uint8_t)uri[i];
    }
  }
  return browser_svg_decode_bytes(g_svg_raw, raw_len, px_out, w_out, h_out);
}

#include "capyos/display.h"

static uint32_t blend_pixel(uint32_t dst, uint32_t src, uint8_t alpha) {
  uint32_t a = alpha;
  uint32_t inv = 255u - a;
  uint32_t r = (((src >> 16) & 0xFFu) * a + ((dst >> 16) & 0xFFu) * inv) / 255u;
  uint32_t g = (((src >> 8) & 0xFFu) * a + ((dst >> 8) & 0xFFu) * inv) / 255u;
  uint32_t b = ((src & 0xFFu) * a + (dst & 0xFFu) * inv) / 255u;
  return 0xFF000000u | (r << 16) | (g << 8) | b;
}

static int clip_rect(const struct capyos_surface *s, int32_t x, int32_t y,
                     int32_t w, int32_t h, int32_t *ox0, int32_t *oy0,
                     int32_t *ox1, int32_t *oy1) {
  int32_t x0, y0, x1, y1;
  if (!s || !s->pixels || w <= 0 || h <= 0) return -1;
  if (s->width == 0u || s->height == 0u) return -1;
  x0 = x < 0 ? 0 : x;
  y0 = y < 0 ? 0 : y;
  x1 = x + w;
  y1 = y + h;
  if (x1 > (int32_t)s->width) x1 = (int32_t)s->width;
  if (y1 > (int32_t)s->height) y1 = (int32_t)s->height;
  if (x0 >= x1 || y0 >= y1) return -1;
  *ox0 = x0;
  *oy0 = y0;
  *ox1 = x1;
  *oy1 = y1;
  return 0;
}

void capyos_surface_clear(struct capyos_surface *s, uint32_t argb) {
  size_t i, total;
  if (!s || !s->pixels) return;
  total = (size_t)s->width * (size_t)s->height;
  for (i = 0u; i < total; ++i) s->pixels[i] = argb;
}

void capyos_surface_fill_rect(struct capyos_surface *s, int32_t x, int32_t y,
                              int32_t w, int32_t h, uint32_t argb) {
  int32_t x0, y0, x1, y1, py, px;
  if (clip_rect(s, x, y, w, h, &x0, &y0, &x1, &y1) != 0) return;
  for (py = y0; py < y1; ++py) {
    uint32_t *row = s->pixels + (size_t)py * s->width;
    for (px = x0; px < x1; ++px) row[px] = argb;
  }
}

void capyos_surface_blend_rect(struct capyos_surface *s, int32_t x, int32_t y,
                               int32_t w, int32_t h, uint32_t argb,
                               uint8_t alpha) {
  int32_t x0, y0, x1, y1, py, px;
  if (alpha == 0u) return;
  if (alpha == 255u) {
    capyos_surface_fill_rect(s, x, y, w, h, argb);
    return;
  }
  if (clip_rect(s, x, y, w, h, &x0, &y0, &x1, &y1) != 0) return;
  for (py = y0; py < y1; ++py) {
    uint32_t *row = s->pixels + (size_t)py * s->width;
    for (px = x0; px < x1; ++px) row[px] = blend_pixel(row[px], argb, alpha);
  }
}

static int inside_rounded_corner(int32_t px, int32_t py, int32_t x, int32_t y,
                                 int32_t w, int32_t h, int32_t r) {
  int32_t cx, cy;
  if (r <= 0) return 1;
  if (px < x + r && py < y + r) {
    cx = x + r - 1 - px;
    cy = y + r - 1 - py;
    return cx * cx + cy * cy <= r * r;
  }
  if (px >= x + w - r && py < y + r) {
    cx = px - (x + w - r);
    cy = y + r - 1 - py;
    return cx * cx + cy * cy <= r * r;
  }
  if (px < x + r && py >= y + h - r) {
    cx = x + r - 1 - px;
    cy = py - (y + h - r);
    return cx * cx + cy * cy <= r * r;
  }
  if (px >= x + w - r && py >= y + h - r) {
    cx = px - (x + w - r);
    cy = py - (y + h - r);
    return cx * cx + cy * cy <= r * r;
  }
  return 1;
}

void capyos_surface_draw_rounded_rect(struct capyos_surface *s, int32_t x,
                                      int32_t y, int32_t w, int32_t h,
                                      int32_t radius, uint32_t argb,
                                      uint8_t alpha) {
  int32_t x0, y0, x1, y1, py, px;
  if (alpha == 0u || clip_rect(s, x, y, w, h, &x0, &y0, &x1, &y1) != 0) {
    return;
  }
  if (radius < 0) radius = 0;
  if (radius * 2 > w) radius = w / 2;
  if (radius * 2 > h) radius = h / 2;
  for (py = y0; py < y1; ++py) {
    uint32_t *row = s->pixels + (size_t)py * s->width;
    for (px = x0; px < x1; ++px) {
      if (!inside_rounded_corner(px, py, x, y, w, h, radius)) continue;
      row[px] = alpha == 255u ? argb : blend_pixel(row[px], argb, alpha);
    }
  }
}

void capyos_surface_draw_text_8x8(struct capyos_surface *s, int32_t x,
                                  int32_t y, const char *text, uint32_t argb) {
  int32_t cx = x;
  if (!s || !s->pixels || !text) return;
  for (; *text; ++text) {
    unsigned char ch = (unsigned char)*text;
    if (ch > 0x20u && ch < 0x7Fu) {
      /* Lightweight crisp 4x6 block glyph stamp for native SDK surfaces. */
      int32_t rx, ry;
      for (ry = 1; ry < 7; ++ry) {
        int32_t py = y + ry;
        if (py < 0 || py >= (int32_t)s->height) continue;
        for (rx = 1; rx < 5; ++rx) {
          int32_t px = cx + rx;
          if (px < 0 || px >= (int32_t)s->width) continue;
          if (ry == 1 || ry == 6 || rx == 1 || rx == 4 ||
              (((ch + (unsigned)rx + (unsigned)ry) & 3u) == 0u)) {
            s->pixels[(size_t)py * s->width + (size_t)px] = argb;
          }
        }
      }
    }
    cx += 6;
  }
}

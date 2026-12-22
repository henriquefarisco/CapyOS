#include "gui/core/internal/compositor_v2_internal.h"
#ifndef UNIT_TEST
#include <stdint.h>
#endif

#define CPYV_HEADER_BYTES 12u
#define CPYV_DIR_ENTRY_BYTES 8u
#define CPYV_OP_END 0u
#define CPYV_OP_POLYLINE 1u
#define CPYV_OP_DOT 2u

#define ICONS_V1_HEADER_BYTES 8u
#define ICONS_V1_20_BYTES 200u
#define ICONS_V1_24_BYTES 288u
#define ICONS_V1_ENTRY_BYTES (ICONS_V1_20_BYTES + ICONS_V1_24_BYTES)

#define ICON_CACHE_SLOTS 64u
#define ICON_CACHE_MAX_DIM 64u
#define ICON_CACHE_SLOT_BYTES (ICON_CACHE_MAX_DIM * ICON_CACHE_MAX_DIM)
#define ICON_SCRATCH_MAX_DIM 128u

#define PLAQUE_CACHE_SLOTS 32u
#define PLAQUE_CACHE_MAX_DIM 68u

#define CURSORS_HEADER_BYTES 12u
#define CURSORS_PIXELS 1024u
#define CURSORS_V1_ENTRY_BYTES (4u + CURSORS_PIXELS)
#define CURSORS_V2_ENTRY_BYTES (4u + CURSORS_PIXELS * 2u)

struct icon_cache_slot {
  uint16_t icon_id;
  uint16_t size_px;
  uint64_t last_use;
  uint8_t valid;
};

struct plaque_cache_slot {
  uint8_t plaque_id;
  uint16_t size_px;
  uint64_t last_use;
  uint8_t valid;
};

static struct icon_cache_slot g_icon_slots[ICON_CACHE_SLOTS];
static uint8_t g_icon_cache_pool[ICON_CACHE_SLOTS][ICON_CACHE_SLOT_BYTES];
static uint8_t g_icon_scratch_large[ICON_SCRATCH_MAX_DIM * ICON_SCRATCH_MAX_DIM];
static uint64_t g_icon_lru_tick = 1u;

static struct plaque_cache_slot g_plaque_slots[PLAQUE_CACHE_SLOTS];
static uint32_t g_plaque_pool[PLAQUE_CACHE_SLOTS]
                             [PLAQUE_CACHE_MAX_DIM * PLAQUE_CACHE_MAX_DIM];
static uint64_t g_plaque_lru_tick = 1u;

struct app_plaque_spec {
  uint32_t bg_rgb;
  uint32_t glyph_rgb;
  uint16_t icon_id;
};

static const struct app_plaque_spec k_app_plaques[CAPY_PLAQUE_COUNT] = {
    [CAPY_PLAQUE_FILES]      = {0x001084D6u, 0x00FFFFFFu, CAPY_ICON_FOLDER},
    [CAPY_PLAQUE_BROWSER]    = {0x0009778Cu, 0x00FFFFFFu, CAPY_ICON_GLOBE},
    [CAPY_PLAQUE_EDITOR]     = {0x00F2BF50u, 0x00102F31u, CAPY_ICON_FILE_TEXT},
    [CAPY_PLAQUE_CAPYAI]     = {0x007D4FD4u, 0x00FFFFFFu, CAPY_ICON_AI_CHAT},
    [CAPY_PLAQUE_MEDIA]      = {0x00DA2F5Cu, 0x00FFFFFFu, CAPY_ICON_MUSIC},
    [CAPY_PLAQUE_TERMINAL]   = {0x001B2D38u, 0x00E8FFFAu, CAPY_ICON_TERMINAL},
    [CAPY_PLAQUE_SOFTWARE]   = {0x007E46CEu, 0x00FFFFFFu, CAPY_ICON_PACKAGE},
    [CAPY_PLAQUE_TASKS]      = {0x000B885Eu, 0x00FFFFFFu, CAPY_ICON_CHART_LINE},
    [CAPY_PLAQUE_SETTINGS]   = {0x00546778u, 0x00FFFFFFu, CAPY_ICON_SETTINGS},
    [CAPY_PLAQUE_CALCULATOR] = {0x003B485Eu, 0x00FFFFFFu, CAPY_ICON_CALCULATOR},
};

static uint16_t rd_le16(const uint8_t *p) {
  return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static int16_t rd_le_i16(const uint8_t *p) {
  return (int16_t)rd_le16(p);
}

static uint32_t rd_le32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}

static uint32_t icon_isqrt_u32(uint32_t n) {
  uint32_t x = n;
  uint32_t c = 0u;
  uint32_t d = 1u << 30;
  while (d > n) d >>= 2;
  while (d != 0u) {
    if (x >= c + d) {
      x -= c + d;
      c = (c >> 1) + d;
    } else {
      c >>= 1;
    }
    d >>= 2;
  }
  return c;
}

static size_t icons_pack_size(void) {
  if (!capyos_icons_pack_start || !capyos_icons_pack_end) return 0u;
  if ((uintptr_t)capyos_icons_pack_end <= (uintptr_t)capyos_icons_pack_start)
    return 0u;
  return (size_t)((uintptr_t)capyos_icons_pack_end -
                  (uintptr_t)capyos_icons_pack_start);
}

static size_t cursors_pack_size(void) {
  if (!capyos_cursors_pack_start || !capyos_cursors_pack_end) return 0u;
  if ((uintptr_t)capyos_cursors_pack_end <= (uintptr_t)capyos_cursors_pack_start)
    return 0u;
  return (size_t)((uintptr_t)capyos_cursors_pack_end -
                  (uintptr_t)capyos_cursors_pack_start);
}

void comp2_assets_init(void) {
  /* Asset blobs live in read-only .rodata; vector cache populates on demand. */
}

void comp2_assets_shutdown(void) {
  for (uint32_t i = 0u; i < ICON_CACHE_SLOTS; ++i) {
    g_icon_slots[i].valid = 0u;
    g_icon_slots[i].last_use = 0u;
  }
  g_icon_lru_tick = 1u;
  for (uint32_t i = 0u; i < PLAQUE_CACHE_SLOTS; ++i) {
    g_plaque_slots[i].valid = 0u;
    g_plaque_slots[i].last_use = 0u;
  }
  g_plaque_lru_tick = 1u;
}

static void raster_capsule_sdf(uint8_t *buf, uint32_t dim, int32_t ax_q8,
                               int32_t ay_q8, int32_t bx_q8, int32_t by_q8,
                               int32_t r_q8) {
  int32_t r_out = r_q8 + 128;
  int32_t r_in = (r_q8 > 128) ? (r_q8 - 128) : 0;
  int64_t r_out2 = (int64_t)r_out * (int64_t)r_out;
  int64_t r_in2 = (int64_t)r_in * (int64_t)r_in;
  int32_t aa_span = r_out - r_in;
  if (aa_span <= 0) aa_span = 1;

  int32_t minx_q8 = (ax_q8 < bx_q8 ? ax_q8 : bx_q8) - r_out - 128;
  int32_t maxx_q8 = (ax_q8 > bx_q8 ? ax_q8 : bx_q8) + r_out + 128;
  int32_t miny_q8 = (ay_q8 < by_q8 ? ay_q8 : by_q8) - r_out - 128;
  int32_t maxy_q8 = (ay_q8 > by_q8 ? ay_q8 : by_q8) + r_out + 128;

  int32_t px0 = minx_q8 >> 8;
  int32_t py0 = miny_q8 >> 8;
  int32_t px1 = (maxx_q8 + 255) >> 8;
  int32_t py1 = (maxy_q8 + 255) >> 8;
  if (px0 < 0) px0 = 0;
  if (py0 < 0) py0 = 0;
  if (px1 > (int32_t)dim - 1) px1 = (int32_t)dim - 1;
  if (py1 > (int32_t)dim - 1) py1 = (int32_t)dim - 1;

  int64_t vx = (int64_t)bx_q8 - (int64_t)ax_q8;
  int64_t vy = (int64_t)by_q8 - (int64_t)ay_q8;
  int64_t len2 = vx * vx + vy * vy;

  for (int32_t py = py0; py <= py1; ++py) {
    int32_t cy_q8 = py * 256 + 128;
    uint8_t *row = buf + (size_t)py * dim;
    for (int32_t px = px0; px <= px1; ++px) {
      int32_t cx_q8 = px * 256 + 128;
      int32_t qx = ax_q8;
      int32_t qy = ay_q8;
      if (len2 > 16) {
        int64_t wx = (int64_t)cx_q8 - (int64_t)ax_q8;
        int64_t wy = (int64_t)cy_q8 - (int64_t)ay_q8;
        int64_t dot = wx * vx + wy * vy;
        if (dot >= len2) {
          qx = bx_q8;
          qy = by_q8;
        } else if (dot > 0) {
          qx = ax_q8 + (int32_t)((dot * vx) / len2);
          qy = ay_q8 + (int32_t)((dot * vy) / len2);
        }
      }
      int64_t dx = (int64_t)cx_q8 - (int64_t)qx;
      int64_t dy = (int64_t)cy_q8 - (int64_t)qy;
      int64_t dist2 = dx * dx + dy * dy;
      if (dist2 >= r_out2) continue;

      uint8_t cov;
      if (r_in > 0 && dist2 <= r_in2) {
        cov = 255u;
      } else {
        uint32_t d_q8 = icon_isqrt_u32((uint32_t)dist2);
        if ((int32_t)d_q8 >= r_out) continue;
        int32_t cval = ((r_out - (int32_t)d_q8) * 255) / aa_span;
        if (cval < 0) cval = 0;
        if (cval > 255) cval = 255;
        cov = (uint8_t)cval;
      }
      if (cov > row[px]) row[px] = cov;
    }
  }
}

static int rasterize_cpyv_icon(const uint8_t *stream, size_t stream_len,
                               uint16_t view_box_q8, uint32_t size_px,
                               uint8_t *out_buf) {
  if (!stream || stream_len == 0u || view_box_q8 == 0u || size_px == 0u)
    return 0;
  size_t total_px = (size_t)size_px * (size_t)size_px;
  for (size_t i = 0u; i < total_px; ++i) out_buf[i] = 0u;

  size_t pos = 0u;
  while (pos < stream_len) {
    uint8_t op = stream[pos++];
    if (op == CPYV_OP_END) break;
    if (op == CPYV_OP_DOT) {
      if (pos + 7u > stream_len) break;
      uint16_t r_src_q8 = rd_le16(stream + pos + 1u);
      int16_t x_src_q8 = rd_le_i16(stream + pos + 3u);
      int16_t y_src_q8 = rd_le_i16(stream + pos + 5u);
      pos += 7u;
      int64_t sz_q8 = (int64_t)size_px << 8;
      int32_t cx_q8 = (int32_t)(((int64_t)x_src_q8 * sz_q8 +
                                 (int64_t)(view_box_q8 / 2u)) /
                                (int64_t)view_box_q8);
      int32_t cy_q8 = (int32_t)(((int64_t)y_src_q8 * sz_q8 +
                                 (int64_t)(view_box_q8 / 2u)) /
                                (int64_t)view_box_q8);
      int32_t dr_q8 = (int32_t)(((int64_t)r_src_q8 * sz_q8 +
                                 (int64_t)(view_box_q8 / 2u)) /
                                (int64_t)view_box_q8);
      if (dr_q8 < 144) dr_q8 = 144;
      raster_capsule_sdf(out_buf, size_px, cx_q8, cy_q8, cx_q8, cy_q8, dr_q8);
    } else if (op == CPYV_OP_POLYLINE) {
      if (pos + 3u > stream_len) break;
      uint8_t npts = stream[pos];
      uint16_t sw_q8 = rd_le16(stream + pos + 1u);
      pos += 3u;
      if (npts == 0u || pos + (size_t)npts * 4u > stream_len) break;
      int64_t sz_q8 = (int64_t)size_px << 8;
      int32_t r_q8 = (int32_t)(((int64_t)sw_q8 * sz_q8 +
                                (int64_t)view_box_q8) /
                               ((int64_t)view_box_q8 * 2));
      if (r_q8 < 128) r_q8 = 128;
      int32_t prev_x = 0, prev_y = 0;
      for (uint8_t i = 0u; i < npts; ++i) {
        int16_t sx = rd_le_i16(stream + pos + (size_t)i * 4u);
        int16_t sy = rd_le_i16(stream + pos + (size_t)i * 4u + 2u);
        int32_t px_q8 = (int32_t)(((int64_t)sx * sz_q8 +
                                   (int64_t)(view_box_q8 / 2u)) /
                                  (int64_t)view_box_q8);
        int32_t py_q8 = (int32_t)(((int64_t)sy * sz_q8 +
                                   (int64_t)(view_box_q8 / 2u)) /
                                  (int64_t)view_box_q8);
        if (i > 0u) {
          raster_capsule_sdf(out_buf, size_px, prev_x, prev_y, px_q8, py_q8,
                             r_q8);
        } else if (npts == 1u) {
          raster_capsule_sdf(out_buf, size_px, px_q8, py_q8, px_q8, py_q8,
                             r_q8);
        }
        prev_x = px_q8;
        prev_y = py_q8;
      }
      pos += (size_t)npts * 4u;
    } else {
      break;
    }
  }
  return 1;
}

static const uint8_t *get_vector_icon_alpha(uint16_t icon_id, uint32_t size_px) {
  size_t total = icons_pack_size();
  if (total < CPYV_HEADER_BYTES || size_px == 0u) return NULL;
  const uint8_t *pack = capyos_icons_pack_start;
  if (pack[0] != 'C' || pack[1] != 'P' || pack[2] != 'Y' || pack[3] != 'V')
    return NULL;
  uint16_t ver = rd_le16(pack + 4);
  uint16_t count = rd_le16(pack + 6);
  uint16_t vb_q8 = rd_le16(pack + 8);
  if (ver < 2u || icon_id >= count) return NULL;

  if (size_px <= ICON_CACHE_MAX_DIM) {
    uint32_t victim = 0u;
    uint64_t oldest = UINT64_MAX;
    for (uint32_t i = 0u; i < ICON_CACHE_SLOTS; ++i) {
      if (g_icon_slots[i].valid && g_icon_slots[i].icon_id == icon_id &&
          g_icon_slots[i].size_px == (uint16_t)size_px) {
        g_icon_slots[i].last_use = g_icon_lru_tick++;
        return g_icon_cache_pool[i];
      }
      if (!g_icon_slots[i].valid) {
        victim = i;
        oldest = 0u;
        break;
      }
      if (g_icon_slots[i].last_use < oldest) {
        oldest = g_icon_slots[i].last_use;
        victim = i;
      }
    }
    size_t dir_off = CPYV_HEADER_BYTES + (size_t)icon_id * CPYV_DIR_ENTRY_BYTES;
    if (dir_off + CPYV_DIR_ENTRY_BYTES > total) return NULL;
    uint32_t off = rd_le32(pack + dir_off);
    uint32_t len = rd_le32(pack + dir_off + 4u);
    if ((size_t)off + (size_t)len > total) return NULL;
    if (!rasterize_cpyv_icon(pack + off, len, vb_q8, size_px,
                             g_icon_cache_pool[victim]))
      return NULL;
    g_icon_slots[victim].icon_id = icon_id;
    g_icon_slots[victim].size_px = (uint16_t)size_px;
    g_icon_slots[victim].last_use = g_icon_lru_tick++;
    g_icon_slots[victim].valid = 1u;
    return g_icon_cache_pool[victim];
  }

  if (size_px > ICON_SCRATCH_MAX_DIM) size_px = ICON_SCRATCH_MAX_DIM;
  size_t dir_off = CPYV_HEADER_BYTES + (size_t)icon_id * CPYV_DIR_ENTRY_BYTES;
  if (dir_off + CPYV_DIR_ENTRY_BYTES > total) return NULL;
  uint32_t off = rd_le32(pack + dir_off);
  uint32_t len = rd_le32(pack + dir_off + 4u);
  if ((size_t)off + (size_t)len > total) return NULL;
  if (!rasterize_cpyv_icon(pack + off, len, vb_q8, size_px,
                           g_icon_scratch_large))
    return NULL;
  return g_icon_scratch_large;
}

static void draw_legacy_icon_v1(struct gui_surface *dst,
                                const struct gui_rect *clip, int32_t x,
                                int32_t y, uint32_t size_px, uint16_t icon_id,
                                uint32_t color_rgb, uint8_t alpha) {
  size_t total = icons_pack_size();
  if (total < ICONS_V1_HEADER_BYTES) return;
  const uint8_t *pack = capyos_icons_pack_start;
  uint16_t count = rd_le16(pack + 6);
  if (icon_id >= count) return;
  size_t entry_off =
      ICONS_V1_HEADER_BYTES + (size_t)icon_id * ICONS_V1_ENTRY_BYTES;
  if (entry_off + ICONS_V1_ENTRY_BYTES > total) return;

  uint32_t src_sz = (size_px <= 21u) ? 20u : 24u;
  const uint8_t *src =
      pack + entry_off + ((src_sz == 20u) ? 0u : ICONS_V1_20_BYTES);
  struct gui_rect raw = {x, y, size_px, size_px};
  struct gui_rect area;
  if (!comp2_surface_clip(dst, clip, &raw, &area)) return;
  uint32_t pitch_px = dst->pitch / 4u;

  for (uint32_t row = 0u; row < area.height; ++row) {
    int32_t gy = area.y + (int32_t)row;
    uint32_t sy =
        (uint32_t)(((uint64_t)(gy - y) * src_sz + size_px / 2u) / size_px);
    if (sy >= src_sz) sy = src_sz - 1u;
    uint32_t *line = dst->pixels + (size_t)gy * pitch_px;
    for (uint32_t col = 0u; col < area.width; ++col) {
      int32_t gx = area.x + (int32_t)col;
      uint32_t sx =
          (uint32_t)(((uint64_t)(gx - x) * src_sz + size_px / 2u) / size_px);
      if (sx >= src_sz) sx = src_sz - 1u;
      uint32_t pidx = sy * src_sz + sx;
      uint8_t byte = src[pidx / 2u];
      uint8_t a4 = (pidx & 1u) ? (byte & 0x0Fu) : (uint8_t)(byte >> 4);
      if (a4 == 0u) continue;
      line[gx] = comp2_blend_over_cov(line[gx], color_rgb, alpha,
                                      (uint8_t)(a4 * 17u));
    }
  }
}

void comp2_draw_icon(struct gui_surface *dst, const struct gui_rect *clip,
                     int32_t x, int32_t y, uint32_t size_px, uint16_t icon_id,
                     uint32_t color_rgb, uint8_t alpha) {
  if (!dst || !dst->pixels || alpha == 0u || size_px == 0u) return;
  size_t total = icons_pack_size();
  if (total < 8u) return;
  const uint8_t *pack = capyos_icons_pack_start;
  if (pack[0] == 'C' && pack[1] == 'P' && pack[2] == 'Y' && pack[3] == 'I') {
    draw_legacy_icon_v1(dst, clip, x, y, size_px, icon_id, color_rgb, alpha);
    return;
  }
  uint32_t rsz = (size_px > ICON_SCRATCH_MAX_DIM) ? ICON_SCRATCH_MAX_DIM : size_px;
  const uint8_t *cov_buf = get_vector_icon_alpha(icon_id, rsz);
  if (!cov_buf) return;

  struct gui_rect raw = {x, y, rsz, rsz};
  struct gui_rect area;
  if (!comp2_surface_clip(dst, clip, &raw, &area)) return;
  uint32_t pitch_px = dst->pitch / 4u;

  uint32_t c_rb = color_rgb & 0x00FF00FFu;
  uint32_t c_g = (color_rgb >> 8) & 0xFFu;
  for (uint32_t row = 0u; row < area.height; ++row) {
    int32_t gy = area.y + (int32_t)row;
    uint32_t sy = (uint32_t)(gy - y);
    uint32_t *line = dst->pixels + (size_t)gy * pitch_px;
    const uint8_t *crow = cov_buf + (size_t)sy * rsz;
    for (uint32_t col = 0u; col < area.width; ++col) {
      int32_t gx = area.x + (int32_t)col;
      uint8_t cov = crow[(uint32_t)(gx - x)];
      if (cov == 0u) continue;
      uint32_t a =
          (alpha == 255u) ? cov : (((uint32_t)alpha * (uint32_t)cov + 127u) / 255u);
      if (a == 0u) continue;
      if (a >= 255u) {
        line[gx] = color_rgb & 0x00FFFFFFu;
      } else {
        uint32_t d = line[gx];
        uint32_t inv = 256u - a;
        uint32_t rb = (((d & 0x00FF00FFu) * inv + c_rb * a) >> 8) & 0x00FF00FFu;
        uint32_t g = ((((d >> 8) & 0xFFu) * inv + c_g * a) >> 8) & 0xFFu;
        line[gx] = rb | (g << 8);
      }
    }
  }
}

static uint8_t plaque_corner_cov(int32_t lx, int32_t ly, int32_t sz, int32_t r) {
  int32_t dx = 0, dy = 0, in_x = 0, in_y = 0;
  if (lx < r) { dx = r - lx - 1; in_x = 1; }
  else if (lx >= sz - r) { dx = lx - (sz - r); in_x = 1; }
  if (ly < r) { dy = r - ly - 1; in_y = 1; }
  else if (ly >= sz - r) { dy = ly - (sz - r); in_y = 1; }
  if (!in_x || !in_y) return 255u;
  int32_t r8 = r * 8, r8_sq = r8 * r8, hits = 0;
  for (int32_t sy = 0; sy < 4; ++sy) {
    int32_t spy = dy * 8 + (sy * 2 + 1);
    int32_t py2 = spy * spy;
    for (int32_t sx = 0; sx < 4; ++sx) {
      int32_t spx = dx * 8 + (sx * 2 + 1);
      if (spx * spx + py2 <= r8_sq) hits++;
    }
  }
  return (uint8_t)((hits * 255 + 8) / 16);
}

static const uint32_t *get_cached_plaque(uint8_t plaque_id, uint32_t size_px) {
  uint32_t victim = 0u;
  uint64_t oldest = UINT64_MAX;
  for (uint32_t i = 0u; i < PLAQUE_CACHE_SLOTS; ++i) {
    if (g_plaque_slots[i].valid && g_plaque_slots[i].plaque_id == plaque_id &&
        g_plaque_slots[i].size_px == (uint16_t)size_px) {
      g_plaque_slots[i].last_use = g_plaque_lru_tick++;
      return g_plaque_pool[i];
    }
    if (!g_plaque_slots[i].valid) {
      victim = i;
      oldest = 0u;
      break;
    }
    if (g_plaque_slots[i].last_use < oldest) {
      oldest = g_plaque_slots[i].last_use;
      victim = i;
    }
  }
  const struct app_plaque_spec *spec =
      (plaque_id < CAPY_PLAQUE_COUNT) ? &k_app_plaques[plaque_id]
                                      : &k_app_plaques[CAPY_PLAQUE_FILES];
  uint32_t *buf = g_plaque_pool[victim];
  uint32_t top_rgb = comp2_adjust_brightness(spec->bg_rgb, 118u);
  uint32_t bot_rgb = comp2_adjust_brightness(spec->bg_rgb, 80u);
  uint32_t top_r = (top_rgb >> 16) & 0xFFu, top_g = (top_rgb >> 8) & 0xFFu, top_b = top_rgb & 0xFFu;
  uint32_t bot_r = (bot_rgb >> 16) & 0xFFu, bot_g = (bot_rgb >> 8) & 0xFFu, bot_b = bot_rgb & 0xFFu;
  int32_t r = (int32_t)((size_px * 25u + 50u) / 100u);
  uint32_t max_y = size_px > 1u ? (size_px - 1u) : 1u;

  for (uint32_t y = 0u; y < size_px; ++y) {
    uint32_t t = (y * 255u) / max_y;
    uint32_t inv_t = 255u - t;
    uint32_t br = (top_r * inv_t + bot_r * t + 127u) / 255u;
    uint32_t bg = (top_g * inv_t + bot_g * t + 127u) / 255u;
    uint32_t bb = (top_b * inv_t + bot_b * t + 127u) / 255u;
    if (size_px >= 22u && y >= 1u && y <= size_px / 3u) {
      uint32_t sh = (uint32_t)(38u - ((y - 1u) * 28u) / (size_px / 3u + 1u));
      br = (br * (256u - sh) + 255u * sh) >> 8;
      bg = (bg * (256u - sh) + 255u * sh) >> 8;
      bb = (bb * (256u - sh) + 255u * sh) >> 8;
    }
    uint32_t row_rgb = (br << 16) | (bg << 8) | bb;
    for (uint32_t x = 0u; x < size_px; ++x) {
      uint8_t cov = plaque_corner_cov((int32_t)x, (int32_t)y, (int32_t)size_px, r);
      uint32_t px_rgb = row_rgb;
      if (cov > 0u && size_px >= 22u &&
          (x == 0u || x == size_px - 1u || y == 0u || y == size_px - 1u ||
           cov < 240u)) {
        uint32_t rim_w = (y <= size_px / 2u) ? 74u : 36u;
        uint32_t rim_inv = 256u - rim_w;
        uint32_t rr = (((px_rgb >> 16) & 0xFFu) * rim_inv + 255u * rim_w) >> 8;
        uint32_t rg = (((px_rgb >> 8) & 0xFFu) * rim_inv + 255u * rim_w) >> 8;
        uint32_t rb = ((px_rgb & 0xFFu) * rim_inv + 255u * rim_w) >> 8;
        px_rgb = (rr << 16) | (rg << 8) | rb;
      }
      buf[(size_t)y * size_px + x] = ((uint32_t)cov << 24) | px_rgb;
    }
  }

  uint32_t icon_sz = (size_px * 58u) / 100u;
  if (icon_sz < 12u) icon_sz = 12u;
  struct gui_surface slot_surf = {buf, size_px, size_px, size_px * 4u};
  int32_t ix = (int32_t)((size_px - icon_sz) / 2u);
  int32_t iy = (int32_t)((size_px - icon_sz) / 2u);
  const uint8_t *icov = get_vector_icon_alpha(spec->icon_id, icon_sz);
  if (icov) {
    uint32_t grb = spec->glyph_rgb & 0x00FF00FFu;
    uint32_t gg = (spec->glyph_rgb >> 8) & 0xFFu;
    for (uint32_t ir = 0u; ir < icon_sz; ++ir) {
      uint32_t dy = (uint32_t)(iy + (int32_t)ir);
      if (dy >= size_px) continue;
      for (uint32_t ic = 0u; ic < icon_sz; ++ic) {
        uint32_t dx = (uint32_t)(ix + (int32_t)ic);
        if (dx >= size_px) continue;
        uint8_t c = icov[ir * icon_sz + ic];
        if (c == 0u) continue;
        uint32_t *dstp = &slot_surf.pixels[dy * size_px + dx];
        uint32_t sa = *dstp >> 24;
        uint32_t d = *dstp & 0x00FFFFFFu;
        uint32_t inv = 256u - (uint32_t)c;
        uint32_t orb = (((d & 0x00FF00FFu) * inv + grb * c) >> 8) & 0x00FF00FFu;
        uint32_t og = ((((d >> 8) & 0xFFu) * inv + gg * c) >> 8) & 0xFFu;
        *dstp = (sa << 24) | orb | (og << 8);
      }
    }
  }
  g_plaque_slots[victim].plaque_id = plaque_id;
  g_plaque_slots[victim].size_px = (uint16_t)size_px;
  g_plaque_slots[victim].last_use = g_plaque_lru_tick++;
  g_plaque_slots[victim].valid = 1u;
  return buf;
}

void comp2_draw_app_plaque(struct gui_surface *dst, const struct gui_rect *clip,
                           int32_t x, int32_t y, uint32_t size_px,
                           uint8_t plaque_id, uint8_t alpha) {
  if (!dst || !dst->pixels || alpha == 0u || size_px < 12u) return;
  if (size_px <= PLAQUE_CACHE_MAX_DIM &&
      capyos_icons_pack_start[0] == 'C' && capyos_icons_pack_start[1] == 'P' &&
      capyos_icons_pack_start[3] == 'V') {
    const uint32_t *src = get_cached_plaque(plaque_id, size_px);
    struct gui_rect raw = {x, y, size_px, size_px};
    struct gui_rect area;
    if (!src || !comp2_surface_clip(dst, clip, &raw, &area)) return;
    uint32_t pitch_px = dst->pitch / 4u;
    for (uint32_t row = 0u; row < area.height; ++row) {
      int32_t gy = area.y + (int32_t)row;
      uint32_t sy = (uint32_t)(gy - y);
      uint32_t *dline = dst->pixels + (size_t)gy * pitch_px;
      const uint32_t *srow = src + (size_t)sy * size_px;
      for (uint32_t col = 0u; col < area.width; ++col) {
        int32_t gx = area.x + (int32_t)col;
        uint32_t px = srow[(uint32_t)(gx - x)];
        uint32_t sa = px >> 24;
        if (sa == 0u) continue;
        uint32_t ea = (alpha == 255u) ? sa : ((sa * (uint32_t)alpha + 127u) / 255u);
        if (ea >= 255u) {
          dline[gx] = px & 0x00FFFFFFu;
        } else if (ea > 0u) {
          uint32_t d = dline[gx];
          uint32_t inv = 256u - ea;
          uint32_t rb = (((d & 0x00FF00FFu) * inv + (px & 0x00FF00FFu) * ea) >> 8) &
                        0x00FF00FFu;
          uint32_t g = ((((d >> 8) & 0xFFu) * inv + ((px >> 8) & 0xFFu) * ea) >> 8) &
                       0xFFu;
          dline[gx] = rb | (g << 8);
        }
      }
    }
    return;
  }

  const struct app_plaque_spec *spec =
      (plaque_id < CAPY_PLAQUE_COUNT) ? &k_app_plaques[plaque_id]
                                      : &k_app_plaques[CAPY_PLAQUE_FILES];

  uint32_t radius = (size_px * 25u + 50u) / 100u;
  struct gui_rect plate = {x, y, size_px, size_px};

  if (size_px >= 28u) {
    comp2_draw_shadow(dst, clip, &plate, radius, 2, 5u, 0x00041418u,
                      (uint8_t)(((uint32_t)alpha * 56u) / 255u));
  }

  uint32_t top_rgb = comp2_adjust_brightness(spec->bg_rgb, 114u);
  uint32_t bot_rgb = comp2_adjust_brightness(spec->bg_rgb, 84u);
  comp2_fill_rounded_rect_vgrad(dst, clip, &plate, radius, top_rgb, bot_rgb,
                                alpha);

  if (size_px >= 24u) {
    struct gui_rect top_sheen = {x + 2, y + 1, size_px - 4u, size_px / 3u};
    uint8_t gloss_a = (uint8_t)(((uint32_t)alpha * 28u) / 255u);
    if (gloss_a > 0u) {
      comp2_fill_rounded_rect(dst, clip, &top_sheen,
                              radius > 2u ? radius - 2u : radius,
                              0x00FFFFFFu, gloss_a);
    }
    comp2_stroke_rounded_rect(dst, clip, &plate, radius, 1u, 0x00FFFFFFu,
                              (uint8_t)(((uint32_t)alpha * 56u) / 255u));
  }

  uint32_t icon_sz = (size_px * 58u) / 100u;
  if (icon_sz < 12u) icon_sz = 12u;
  int32_t ix = x + (int32_t)((size_px - icon_sz) / 2u);
  int32_t iy = y + (int32_t)((size_px - icon_sz) / 2u);
  comp2_draw_icon(dst, clip, ix, iy, icon_sz, spec->icon_id, spec->glyph_rgb,
                  alpha);
}

static uint8_t map_cursor_kind_to_pack_id(enum comp_cursor_kind kind) {
  switch (kind) {
    case COMP_CURSOR_TEXT:        return CAPY_CURSOR_PACK_TEXT;
    case COMP_CURSOR_RESIZE_H:    return CAPY_CURSOR_PACK_RESIZE_H;
    case COMP_CURSOR_RESIZE_V:    return CAPY_CURSOR_PACK_RESIZE_V;
    case COMP_CURSOR_RESIZE_DIAG: return CAPY_CURSOR_PACK_RESIZE_NWSE;
    case COMP_CURSOR_LOADING:     return CAPY_CURSOR_PACK_LOADING;
    case COMP_CURSOR_HAND:        return CAPY_CURSOR_PACK_HAND;
    case COMP_CURSOR_MOVE:        return CAPY_CURSOR_PACK_MOVE;
    case COMP_CURSOR_RESIZE_NESW: return CAPY_CURSOR_PACK_RESIZE_NESW;
    case COMP_CURSOR_CROSSHAIR:   return CAPY_CURSOR_PACK_MOVE;
    case COMP_CURSOR_NOT_ALLOWED: return CAPY_CURSOR_PACK_NOT_ALLOWED;
    case COMP_CURSOR_GRAB:        return CAPY_CURSOR_PACK_GRAB;
    case COMP_CURSOR_GRABBING:    return CAPY_CURSOR_PACK_GRABBING;
    case COMP_CURSOR_HELP:        return CAPY_CURSOR_PACK_HELP;
    case COMP_CURSOR_BUSY_ARROW:  return CAPY_CURSOR_PACK_BUSY_ARROW;
    case COMP_CURSOR_ZOOM_IN:     return CAPY_CURSOR_PACK_ZOOM_IN;
    case COMP_CURSOR_ZOOM_OUT:    return CAPY_CURSOR_PACK_ZOOM_OUT;
    case COMP_CURSOR_ARROW:
    default:
      return CAPY_CURSOR_PACK_ARROW;
  }
}

int comp2_cursor_sample_ex(enum comp_cursor_kind kind, uint32_t *out_w,
                           uint32_t *out_h, int32_t *out_hx, int32_t *out_hy,
                           const uint8_t **out_pixels, uint8_t *out_bpp) {
  size_t total = cursors_pack_size();
  if (total < CURSORS_HEADER_BYTES) return 0;
  const uint8_t *pack = capyos_cursors_pack_start;
  if (pack[0] != 'C' || pack[1] != 'P' || pack[2] != 'Y' || pack[3] != 'C')
    return 0;
  uint16_t ver = rd_le16(pack + 4);
  uint16_t count = rd_le16(pack + 6);
  uint16_t w = rd_le16(pack + 8);
  uint16_t h = rd_le16(pack + 10);
  if (w != 32u || h != 32u) return 0;

  uint8_t bpp = (ver >= 2u) ? 2u : 1u;
  size_t entry_bytes =
      (ver >= 2u) ? CURSORS_V2_ENTRY_BYTES : CURSORS_V1_ENTRY_BYTES;
  uint8_t idx = map_cursor_kind_to_pack_id(kind);
  if (idx >= count) idx = CAPY_CURSOR_PACK_ARROW;
  if (idx >= count) return 0;

  size_t entry_off = CURSORS_HEADER_BYTES + (size_t)idx * entry_bytes;
  if (entry_off + entry_bytes > total) return 0;
  const uint8_t *entry = pack + entry_off;
  if (out_w) *out_w = w;
  if (out_h) *out_h = h;
  if (out_hx) *out_hx = (int32_t)entry[0];
  if (out_hy) *out_hy = (int32_t)entry[1];
  if (out_pixels) *out_pixels = entry + 4;
  if (out_bpp) *out_bpp = bpp;
  return 1;
}

int comp2_cursor_sample(enum comp_cursor_kind kind, uint32_t *out_w,
                        uint32_t *out_h, int32_t *out_hx, int32_t *out_hy,
                        const uint8_t **out_pixels) {
  return comp2_cursor_sample_ex(kind, out_w, out_h, out_hx, out_hy, out_pixels,
                                NULL);
}

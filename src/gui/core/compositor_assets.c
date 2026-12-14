#include "gui/core/internal/compositor_v2_internal.h"

#define ICONS_HEADER_BYTES 8u
#define ICONS_20_BYTES 200u
#define ICONS_24_BYTES 288u
#define ICONS_ENTRY_BYTES (ICONS_20_BYTES + ICONS_24_BYTES)

#define CURSORS_HEADER_BYTES 12u
#define CURSORS_PIXELS 1024u
#define CURSORS_ENTRY_BYTES (4u + CURSORS_PIXELS)

struct app_plaque_spec {
  uint32_t bg_rgb;
  uint32_t glyph_rgb;
  uint16_t icon_id;
};

static const struct app_plaque_spec k_app_plaques[CAPY_PLAQUE_COUNT] = {
    [CAPY_PLAQUE_FILES]      = {0x000876BDu, 0x00FFFFFFu, CAPY_ICON_FOLDER},
    [CAPY_PLAQUE_BROWSER]    = {0x00006678u, 0x00FFFFFFu, CAPY_ICON_GLOBE},
    [CAPY_PLAQUE_EDITOR]     = {0x00F7C761u, 0x00102F31u, CAPY_ICON_FILE_TEXT},
    [CAPY_PLAQUE_CAPYAI]     = {0x006C49BFu, 0x00FFFFFFu, CAPY_ICON_AI_CHAT},
    [CAPY_PLAQUE_MEDIA]      = {0x00C72B50u, 0x00FFFFFFu, CAPY_ICON_MUSIC},
    [CAPY_PLAQUE_TERMINAL]   = {0x0024323Bu, 0x00FFFFFFu, CAPY_ICON_TERMINAL},
    [CAPY_PLAQUE_SOFTWARE]   = {0x007742BCu, 0x00FFFFFFu, CAPY_ICON_PACKAGE},
    [CAPY_PLAQUE_TASKS]      = {0x0006734Fu, 0x00FFFFFFu, CAPY_ICON_CHART_LINE},
    [CAPY_PLAQUE_SETTINGS]   = {0x00536472u, 0x00FFFFFFu, CAPY_ICON_SETTINGS},
    [CAPY_PLAQUE_CALCULATOR] = {0x00394457u, 0x00FFFFFFu, CAPY_ICON_CALCULATOR},
};

static uint16_t rd_le16(const uint8_t *p) {
  return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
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
  /* Asset blobs live in read-only .rodata; bounds are verified per lookup. */
}

void comp2_draw_icon(struct gui_surface *dst, const struct gui_rect *clip,
                     int32_t x, int32_t y, uint32_t size_px, uint16_t icon_id,
                     uint32_t color_rgb, uint8_t alpha) {
  if (!dst || !dst->pixels || alpha == 0u || size_px == 0u) return;
  size_t total = icons_pack_size();
  if (total < ICONS_HEADER_BYTES) return;
  const uint8_t *pack = capyos_icons_pack_start;
  if (pack[0] != 'C' || pack[1] != 'P' || pack[2] != 'Y' || pack[3] != 'I')
    return;
  uint16_t count = rd_le16(pack + 6);
  if (icon_id >= count) return;
  size_t entry_off = ICONS_HEADER_BYTES + (size_t)icon_id * ICONS_ENTRY_BYTES;
  if (entry_off + ICONS_ENTRY_BYTES > total) return;

  uint32_t src_sz = (size_px <= 21u) ? 20u : 24u;
  const uint8_t *src =
      pack + entry_off + ((src_sz == 20u) ? 0u : ICONS_20_BYTES);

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
      uint8_t cov = (uint8_t)(a4 * 17u);
      line[gx] = comp2_blend_over_cov(line[gx], color_rgb, alpha, cov);
    }
  }
}

void comp2_draw_app_plaque(struct gui_surface *dst, const struct gui_rect *clip,
                           int32_t x, int32_t y, uint32_t size_px,
                           uint8_t plaque_id, uint8_t alpha) {
  if (!dst || !dst->pixels || alpha == 0u || size_px < 12u) return;
  const struct app_plaque_spec *spec =
      (plaque_id < CAPY_PLAQUE_COUNT) ? &k_app_plaques[plaque_id]
                                      : &k_app_plaques[CAPY_PLAQUE_FILES];

  uint32_t radius = (size_px * 25u + 50u) / 100u;
  struct gui_rect plate = {x, y, size_px, size_px};

  /* Soft base fill */
  comp2_fill_rounded_rect(dst, clip, &plate, radius, spec->bg_rgb, alpha);

  /* Subtle 8% top river-gloss highlight band inside the squircle */
  if (size_px >= 24u) {
    struct gui_rect top_sheen = {x + 1, y + 1, size_px - 2u,
                                 size_px / 2u};
    uint8_t gloss_a = (uint8_t)(((uint32_t)alpha * 20u) / 255u);
    if (gloss_a > 0u) {
      comp2_fill_rounded_rect(dst, clip, &top_sheen,
                              radius > 1u ? radius - 1u : radius,
                              0x00FFFFFFu, gloss_a);
    }
    comp2_stroke_rounded_rect(dst, clip, &plate, radius, 1u, 0x00FFFFFFu,
                              (uint8_t)(((uint32_t)alpha * 38u) / 255u));
  }

  /* Centered CC0 Line 01 glyph scaled to ~62% of plaque size */
  uint32_t icon_sz = (size_px * 62u) / 100u;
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

int comp2_cursor_sample(enum comp_cursor_kind kind, uint32_t *out_w,
                        uint32_t *out_h, int32_t *out_hx, int32_t *out_hy,
                        const uint8_t **out_pixels) {
  size_t total = cursors_pack_size();
  if (total < CURSORS_HEADER_BYTES) return 0;
  const uint8_t *pack = capyos_cursors_pack_start;
  if (pack[0] != 'C' || pack[1] != 'P' || pack[2] != 'Y' || pack[3] != 'C')
    return 0;
  uint16_t count = rd_le16(pack + 6);
  uint16_t w = rd_le16(pack + 8);
  uint16_t h = rd_le16(pack + 10);
  if (w != 32u || h != 32u) return 0;

  uint8_t idx = map_cursor_kind_to_pack_id(kind);
  if (idx >= count) idx = CAPY_CURSOR_PACK_ARROW;
  if (idx >= count) return 0;

  size_t entry_off =
      CURSORS_HEADER_BYTES + (size_t)idx * CURSORS_ENTRY_BYTES;
  if (entry_off + CURSORS_ENTRY_BYTES > total) return 0;
  const uint8_t *entry = pack + entry_off;
  if (out_w) *out_w = w;
  if (out_h) *out_h = h;
  if (out_hx) *out_hx = (int32_t)entry[0];
  if (out_hy) *out_hy = (int32_t)entry[1];
  if (out_pixels) *out_pixels = entry + 4;
  return 1;
}

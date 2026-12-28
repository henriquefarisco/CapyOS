#include "browser_font_ttf.h"

#define TTF_CACHE_SLOTS 64u
#define TTF_MAX_DIM     64u
#define TTF_MAX_PTS     384u
#define TTF_MAX_EDGES   1024u
#define TTF_MAX_ENDS    48u
#define TTF_MAX_SUBPX   4
#define TTF_COMP_DEPTH  4u
#define TTF_COMP_MAX    16u

static struct capy_ttf_face g_faces[CAPY_FONT_MAX_FACES];

struct ttf_glyph_cache_entry {
  uint8_t valid;
  uint8_t face_slot;
  uint8_t w;
  uint8_t h;
  int8_t bx;
  int8_t by;
  uint16_t gid;
  uint32_t size_q6;
  uint8_t alpha[TTF_MAX_DIM * TTF_MAX_DIM];
};

struct ttf_pt {
  int32_t x; /* 26.6 px relative to origin */
  int32_t y; /* 26.6 px, Y-up */
  uint8_t on_curve;
};

struct ttf_edge {
  int32_t x0, y0, x1, y1;
};

struct ttf_comp_ref {
  uint16_t gid;
  int32_t tx, ty;   /* font units */
  int32_t a, b, c, d; /* F2Dot14 (16384 = 1.0) */
};

/* Kept in BSS so ring-3 stack usage stays well under 64 KiB. */
static struct ttf_glyph_cache_entry g_cache[TTF_CACHE_SLOTS];
static uint32_t g_cache_next = 0u;
static struct ttf_pt g_pts[TTF_MAX_PTS];
static uint8_t g_flags[TTF_MAX_PTS];
static uint16_t g_ends[TTF_MAX_ENDS];
static struct ttf_edge g_edges[TTF_MAX_EDGES];
static int16_t g_hits[64];
static struct ttf_comp_ref g_comps[TTF_COMP_DEPTH][TTF_COMP_MAX];

static uint16_t rd_u16(const uint8_t *p) {
  return ((uint16_t)p[0] << 8) | (uint16_t)p[1];
}

static int16_t rd_s16(const uint8_t *p) {
  return (int16_t)rd_u16(p);
}

static uint32_t rd_u32(const uint8_t *p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
         ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static int tag_eq(const uint8_t *p, const char *tag) {
  return p[0] == (uint8_t)tag[0] && p[1] == (uint8_t)tag[1] &&
         p[2] == (uint8_t)tag[2] && p[3] == (uint8_t)tag[3];
}

static char ascii_low(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static int str_eq_ci(const char *a, const char *b) {
  size_t i = 0u;
  if (!a || !b) return 0;
  while (a[i] && b[i]) {
    if (ascii_low(a[i]) != ascii_low(b[i])) return 0;
    i++;
  }
  return a[i] == b[i];
}

static int find_table(const uint8_t *data, size_t size, uint16_t num_tables,
                      const char *tag, uint32_t *out_off, uint32_t *out_len) {
  uint16_t i;
  for (i = 0u; i < num_tables; ++i) {
    size_t rec = 12u + (size_t)i * 16u;
    if (rec + 16u > size) return 0;
    if (tag_eq(data + rec, tag)) {
      uint32_t off = rd_u32(data + rec + 8u);
      uint32_t len = rd_u32(data + rec + 12u);
      if ((uint64_t)off + (uint64_t)len > (uint64_t)size) return 0;
      *out_off = off;
      *out_len = len;
      return 1;
    }
  }
  return 0;
}

int browser_font_ttf_parse(const uint8_t *data, size_t size,
                           struct capy_ttf_face *out) {
  uint32_t sfnt, head_off = 0u, head_len = 0u;
  uint32_t maxp_off = 0u, maxp_len = 0u;
  uint32_t hhea_off = 0u, hhea_len = 0u;
  uint16_t num_tables;
  if (!data || !out || size < 12u) return CAPY_FONT_ERR_TRUNC;
  sfnt = rd_u32(data);
  if (sfnt == 0x774F4632u) return CAPY_FONT_ERR_WOFF2_UNSUP; /* 'wOF2' */
  if (sfnt == 0x774F4646u) return CAPY_FONT_ERR_FORMAT;      /* 'wOFF' */
  if (sfnt != 0x00010000u && sfnt != 0x74727565u) return CAPY_FONT_ERR_FORMAT;
  num_tables = rd_u16(data + 4u);
  if (num_tables == 0u || num_tables > 64u) return CAPY_FONT_ERR_FORMAT;
  if (12u + (size_t)num_tables * 16u > size) return CAPY_FONT_ERR_TRUNC;

  for (size_t i = 0u; i < sizeof(*out); ++i) ((uint8_t *)out)[i] = 0u;
  out->data = data;
  out->size = size;

  if (!find_table(data, size, num_tables, "head", &head_off, &head_len) ||
      head_len < 54u) {
    return CAPY_FONT_ERR_TRUNC;
  }
  if (!find_table(data, size, num_tables, "maxp", &maxp_off, &maxp_len) ||
      maxp_len < 6u) {
    return CAPY_FONT_ERR_TRUNC;
  }
  if (!find_table(data, size, num_tables, "hhea", &hhea_off, &hhea_len) ||
      hhea_len < 36u) {
    return CAPY_FONT_ERR_TRUNC;
  }
  if (!find_table(data, size, num_tables, "cmap", &out->cmap_off, &out->cmap_len) ||
      out->cmap_len < 4u) {
    return CAPY_FONT_ERR_TRUNC;
  }
  if (!find_table(data, size, num_tables, "hmtx", &out->hmtx_off, &out->hmtx_len) ||
      out->hmtx_len < 4u) {
    return CAPY_FONT_ERR_TRUNC;
  }
  if (!find_table(data, size, num_tables, "loca", &out->loca_off, &out->loca_len) ||
      out->loca_len < 4u) {
    return CAPY_FONT_ERR_TRUNC;
  }
  if (!find_table(data, size, num_tables, "glyf", &out->glyf_off, &out->glyf_len)) {
    return CAPY_FONT_ERR_TRUNC;
  }

  out->units_per_em = rd_u16(data + head_off + 18u);
  out->index_to_loc_fmt = (uint8_t)(rd_s16(data + head_off + 50u) != 0);
  out->num_glyphs = rd_u16(data + maxp_off + 4u);
  out->ascender = rd_s16(data + hhea_off + 4u);
  out->descender = rd_s16(data + hhea_off + 6u);
  out->line_gap = rd_s16(data + hhea_off + 8u);
  out->num_hmetrics = rd_u16(data + hhea_off + 34u);

  if (out->units_per_em == 0u || out->num_glyphs == 0u || out->num_hmetrics == 0u) {
    return CAPY_FONT_ERR_FORMAT;
  }
  if ((uint64_t)out->num_hmetrics * 4u > (uint64_t)out->hmtx_len) {
    return CAPY_FONT_ERR_TRUNC;
  }
  {
    uint64_t need_loca = (uint64_t)(out->num_glyphs + 1u) *
                         (out->index_to_loc_fmt ? 4u : 2u);
    if (need_loca > (uint64_t)out->loca_len) return CAPY_FONT_ERR_TRUNC;
  }
  out->active = 1u;
  return CAPY_FONT_OK;
}

void browser_font_ttf_cache_clear(void) {
  for (size_t i = 0u; i < TTF_CACHE_SLOTS; ++i) g_cache[i].valid = 0u;
  g_cache_next = 0u;
}

void browser_font_ttf_clear(void) {
  for (size_t i = 0u; i < CAPY_FONT_MAX_FACES; ++i) g_faces[i].active = 0u;
  browser_font_ttf_cache_clear();
}

int browser_font_ttf_register(const char *family, uint16_t weight,
                              uint8_t italic, const uint8_t *data, size_t size) {
  struct capy_ttf_face parsed;
  int rc = browser_font_ttf_parse(data, size, &parsed);
  int slot = -1;
  size_t i;
  if (rc != CAPY_FONT_OK) return rc;
  parsed.weight = weight ? weight : 400u;
  parsed.italic = italic ? 1u : 0u;
  if (family) {
    for (i = 0u; family[i] && i + 1u < sizeof(parsed.family); ++i) {
      parsed.family[i] = family[i];
    }
    parsed.family[i] = '\0';
  }
  for (i = 0u; i < CAPY_FONT_MAX_FACES; ++i) {
    if (g_faces[i].active && str_eq_ci(g_faces[i].family, parsed.family) &&
        g_faces[i].weight == parsed.weight &&
        g_faces[i].italic == parsed.italic) {
      slot = (int)i;
      break;
    }
    if (slot < 0 && !g_faces[i].active) slot = (int)i;
  }
  if (slot < 0) return CAPY_FONT_ERR_FULL;
  g_faces[slot] = parsed;
  browser_font_ttf_cache_clear();
  return slot;
}

const struct capy_ttf_face *browser_font_ttf_get_face(int slot) {
  if (slot < 0 || (size_t)slot >= CAPY_FONT_MAX_FACES) return NULL;
  return g_faces[slot].active ? &g_faces[slot] : NULL;
}

static uint16_t cmap_lookup_fmt4(const uint8_t *tbl, uint32_t tbl_len,
                                 uint32_t cp) {
  uint16_t seg_cnt2, seg_cnt, i;
  uint32_t end_off, start_off, delta_off, range_off;
  if (cp > 0xFFFFu || tbl_len < 16u) return 0u;
  seg_cnt2 = rd_u16(tbl + 6u);
  if ((seg_cnt2 & 1u) != 0u || seg_cnt2 == 0u) return 0u;
  seg_cnt = (uint16_t)(seg_cnt2 / 2u);
  end_off = 14u;
  start_off = end_off + seg_cnt2 + 2u;
  delta_off = start_off + seg_cnt2;
  range_off = delta_off + seg_cnt2;
  if (range_off + seg_cnt2 > tbl_len) return 0u;
  for (i = 0u; i < seg_cnt; ++i) {
    uint16_t end_c = rd_u16(tbl + end_off + (uint32_t)i * 2u);
    uint16_t start_c = rd_u16(tbl + start_off + (uint32_t)i * 2u);
    if (cp < start_c) return 0u;
    if (cp <= end_c) {
      int16_t delta = rd_s16(tbl + delta_off + (uint32_t)i * 2u);
      uint32_t ro_pos = range_off + (uint32_t)i * 2u;
      uint16_t ro = rd_u16(tbl + ro_pos);
      if (ro == 0u) return (uint16_t)((cp + (uint32_t)delta) & 0xFFFFu);
      {
        uint32_t g_pos = ro_pos + ro + (cp - start_c) * 2u;
        uint16_t gid;
        if (g_pos + 2u > tbl_len) return 0u;
        gid = rd_u16(tbl + g_pos);
        return gid ? (uint16_t)((gid + (uint32_t)delta) & 0xFFFFu) : 0u;
      }
    }
  }
  return 0u;
}

static uint16_t cmap_lookup_fmt12(const uint8_t *tbl, uint32_t tbl_len,
                                  uint32_t cp) {
  uint32_t num_groups, i;
  if (tbl_len < 16u) return 0u;
  num_groups = rd_u32(tbl + 12u);
  if (16u + (uint64_t)num_groups * 12u > (uint64_t)tbl_len) return 0u;
  for (i = 0u; i < num_groups; ++i) {
    uint32_t off = 16u + i * 12u;
    uint32_t sc = rd_u32(tbl + off);
    uint32_t ec = rd_u32(tbl + off + 4u);
    uint32_t sg = rd_u32(tbl + off + 8u);
    if (cp < sc) return 0u;
    if (cp <= ec) return (uint16_t)(sg + (cp - sc));
  }
  return 0u;
}

uint16_t browser_font_ttf_glyph_id(const struct capy_ttf_face *face,
                                   uint32_t cp) {
  const uint8_t *cmap;
  uint16_t num_sub, i;
  uint32_t fmt4_off = 0u, fmt12_off = 0u;
  if (!face || !face->active || face->cmap_len < 4u) return 0u;
  cmap = face->data + face->cmap_off;
  num_sub = rd_u16(cmap + 2u);
  if (4u + (uint64_t)num_sub * 8u > (uint64_t)face->cmap_len) return 0u;
  for (i = 0u; i < num_sub; ++i) {
    uint32_t rec = 4u + (uint32_t)i * 8u;
    uint16_t pid = rd_u16(cmap + rec);
    uint16_t eid = rd_u16(cmap + rec + 2u);
    uint32_t soff = rd_u32(cmap + rec + 4u);
    if (soff + 2u > face->cmap_len) continue;
    if (pid == 0u || (pid == 3u && (eid == 1u || eid == 10u))) {
      uint16_t fmt = rd_u16(cmap + soff);
      if (fmt == 12u && !fmt12_off) fmt12_off = soff;
      else if (fmt == 4u && !fmt4_off) fmt4_off = soff;
    }
  }
  if (fmt12_off) {
    return cmap_lookup_fmt12(cmap + fmt12_off, face->cmap_len - fmt12_off, cp);
  }
  if (fmt4_off) {
    return cmap_lookup_fmt4(cmap + fmt4_off, face->cmap_len - fmt4_off, cp);
  }
  return 0u;
}

int browser_font_ttf_find_face(const char *family, uint16_t weight,
                               uint8_t italic, uint32_t cp) {
  int best = -1;
  int best_score = -1;
  size_t i;
  for (i = 0u; i < CAPY_FONT_MAX_FACES; ++i) {
    int score = 0;
    if (!g_faces[i].active) continue;
    if (cp != 0u && browser_font_ttf_glyph_id(&g_faces[i], cp) == 0u) continue;
    if (family && family[0] && str_eq_ci(g_faces[i].family, family)) score += 100;
    if ((g_faces[i].italic != 0u) == (italic != 0u)) score += 20;
    if (weight >= 600u && g_faces[i].weight >= 600u) score += 10;
    if (weight < 600u && g_faces[i].weight < 600u) score += 10;
    if (score > best_score) {
      best_score = score;
      best = (int)i;
    }
  }
  return best;
}

static int32_t scale_units_q6(int32_t val, uint32_t size_q6, uint16_t upem) {
  return (int32_t)(((int64_t)val * (int64_t)size_q6) / (int64_t)upem);
}

int32_t browser_font_ttf_advance_q6(const struct capy_ttf_face *face,
                                    uint16_t gid, uint32_t size_q6) {
  uint16_t idx;
  uint16_t adv_u;
  if (!face || !face->active || face->units_per_em == 0u) return 0;
  idx = (gid < face->num_hmetrics) ? gid : (uint16_t)(face->num_hmetrics - 1u);
  adv_u = rd_u16(face->data + face->hmtx_off + (uint32_t)idx * 4u);
  return scale_units_q6((int32_t)adv_u, size_q6, face->units_per_em);
}

void browser_font_ttf_metrics_q6(const struct capy_ttf_face *face,
                                 uint32_t size_q6, int32_t *ascent_q6,
                                 int32_t *descent_q6, int32_t *lh_q6) {
  int32_t asc, desc, gap;
  if (!face || !face->active || face->units_per_em == 0u) return;
  asc = scale_units_q6(face->ascender, size_q6, face->units_per_em);
  desc = scale_units_q6(-face->descender, size_q6, face->units_per_em);
  gap = scale_units_q6(face->line_gap, size_q6, face->units_per_em);
  if (ascent_q6) *ascent_q6 = asc;
  if (descent_q6) *descent_q6 = desc;
  if (lh_q6) *lh_q6 = asc + desc + (gap > 0 ? gap : 0);
}

static int glyph_range(const struct capy_ttf_face *face, uint16_t gid,
                       uint32_t *out_off, uint32_t *out_len) {
  uint32_t a, b;
  if (gid >= face->num_glyphs) return 0;
  if (face->index_to_loc_fmt) {
    a = rd_u32(face->data + face->loca_off + (uint32_t)gid * 4u);
    b = rd_u32(face->data + face->loca_off + (uint32_t)(gid + 1u) * 4u);
  } else {
    a = (uint32_t)rd_u16(face->data + face->loca_off + (uint32_t)gid * 2u) * 2u;
    b = (uint32_t)rd_u16(face->data + face->loca_off + (uint32_t)(gid + 1u) * 2u) * 2u;
  }
  if (b < a || b > face->glyf_len) return 0;
  *out_off = face->glyf_off + a;
  *out_len = b - a;
  return 1;
}

static void push_edge(int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                      uint32_t *edge_cnt) {
  if (y0 == y1 || *edge_cnt >= TTF_MAX_EDGES) return;
  g_edges[*edge_cnt].x0 = x0;
  g_edges[*edge_cnt].y0 = y0;
  g_edges[*edge_cnt].x1 = x1;
  g_edges[*edge_cnt].y1 = y1;
  (*edge_cnt)++;
}

static void flatten_quad(int32_t x0, int32_t y0, int32_t cx, int32_t cy,
                         int32_t x1, int32_t y1, uint32_t *edge_cnt) {
  int32_t px = x0, py = y0;
  int step;
  for (step = 1; step <= 4; ++step) {
    int32_t t = step * 16; /* 0..64 */
    int32_t it = 64 - t;
    int32_t nx = (int32_t)(((int64_t)it * it * x0 + 2LL * it * t * cx +
                            (int64_t)t * t * x1) >> 12);
    int32_t ny = (int32_t)(((int64_t)it * it * y0 + 2LL * it * t * cy +
                            (int64_t)t * t * y1) >> 12);
    push_edge(px, py, nx, ny, edge_cnt);
    px = nx;
    py = ny;
  }
}

static void ttf_xform_pt(const struct ttf_comp_ref *xf, int32_t ix, int32_t iy,
                         uint32_t size_q6, uint16_t upem,
                         int32_t *ox, int32_t *oy) {
  int32_t rx = ix, ry = iy;
  if (xf) {
    rx = (int32_t)(((int64_t)xf->a * ix + (int64_t)xf->c * iy) >> 14) + xf->tx;
    ry = (int32_t)(((int64_t)xf->b * ix + (int64_t)xf->d * iy) >> 14) + xf->ty;
  }
  *ox = scale_units_q6(rx, size_q6, upem);
  *oy = scale_units_q6(ry, size_q6, upem);
}

static int decode_simple_glyph_xf(const struct capy_ttf_face *face, uint16_t gid,
                                  uint32_t size_q6,
                                  const struct ttf_comp_ref *xf,
                                  uint32_t *edge_cnt,
                                  int32_t *min_x, int32_t *min_y,
                                  int32_t *max_x, int32_t *max_y) {
  uint32_t goff = 0u, glen = 0u;
  const uint8_t *g;
  int16_t n_cont;
  uint16_t n_pts, instr_len, i;
  uint32_t pos;
  int32_t cur;
  if (!glyph_range(face, gid, &goff, &glen) || glen < 10u) return 0;
  g = face->data + goff;
  n_cont = rd_s16(g);
  if (n_cont <= 0 || (uint32_t)n_cont > TTF_MAX_ENDS) return 0;
  pos = 10u;
  if (pos + (uint32_t)n_cont * 2u + 2u > glen) return 0;
  for (i = 0u; i < (uint16_t)n_cont; ++i) {
    g_ends[i] = rd_u16(g + pos);
    pos += 2u;
  }
  n_pts = (uint16_t)(g_ends[n_cont - 1u] + 1u);
  if (n_pts == 0u || n_pts > TTF_MAX_PTS) return 0;
  instr_len = rd_u16(g + pos);
  pos += 2u;
  if (pos + instr_len > glen) return 0;
  pos += instr_len;

  for (i = 0u; i < n_pts; ) {
    uint8_t fl, rep = 0u;
    if (pos >= glen) return 0;
    fl = g[pos++];
    g_flags[i++] = fl;
    if (fl & 0x08u) {
      if (pos >= glen) return 0;
      rep = g[pos++];
      while (rep-- > 0u && i < n_pts) g_flags[i++] = fl;
    }
  }
  cur = 0;
  for (i = 0u; i < n_pts; ++i) {
    uint8_t fl = g_flags[i];
    if (fl & 0x02u) {
      int32_t d;
      if (pos >= glen) return 0;
      d = (int32_t)g[pos++];
      cur += (fl & 0x10u) ? d : -d;
    } else if (!(fl & 0x10u)) {
      if (pos + 2u > glen) return 0;
      cur += rd_s16(g + pos);
      pos += 2u;
    }
    g_pts[i].x = cur;
    g_pts[i].on_curve = (uint8_t)(fl & 0x01u);
  }
  cur = 0;
  for (i = 0u; i < n_pts; ++i) {
    uint8_t fl = g_flags[i];
    if (fl & 0x04u) {
      int32_t d;
      if (pos >= glen) return 0;
      d = (int32_t)g[pos++];
      cur += (fl & 0x20u) ? d : -d;
    } else if (!(fl & 0x20u)) {
      if (pos + 2u > glen) return 0;
      cur += rd_s16(g + pos);
      pos += 2u;
    }
    g_pts[i].y = cur;
  }

  for (i = 0u; i < n_pts; ++i) {
    int32_t tx, ty;
    ttf_xform_pt(xf, g_pts[i].x, g_pts[i].y, size_q6, face->units_per_em,
                 &tx, &ty);
    g_pts[i].x = tx;
    g_pts[i].y = ty;
    if (tx < *min_x) *min_x = tx;
    if (tx > *max_x) *max_x = tx;
    if (ty < *min_y) *min_y = ty;
    if (ty > *max_y) *max_y = ty;
  }

  {
    uint16_t start = 0u;
    int16_t c;
    for (c = 0; c < n_cont; ++c) {
      uint16_t end = g_ends[c];
      uint16_t cnt = (uint16_t)(end - start + 1u);
      int32_t sx, sy;
      uint16_t k;
      if (end >= n_pts || end < start || cnt < 2u) return 0;
      if (g_pts[start].on_curve) {
        sx = g_pts[start].x;
        sy = g_pts[start].y;
      } else if (g_pts[end].on_curve) {
        sx = g_pts[end].x;
        sy = g_pts[end].y;
      } else {
        sx = (g_pts[start].x + g_pts[end].x) / 2;
        sy = (g_pts[start].y + g_pts[end].y) / 2;
      }
      {
        int32_t lx = sx, ly = sy;
        for (k = 0u; k < cnt; ++k) {
          struct ttf_pt p = g_pts[start + k];
          if (p.on_curve) {
            if (k > 0u || !g_pts[start].on_curve) push_edge(lx, ly, p.x, p.y, edge_cnt);
            lx = p.x; ly = p.y;
          } else {
            struct ttf_pt np = g_pts[start + ((k + 1u) % cnt)];
            int32_t ex = np.on_curve ? np.x : (p.x + np.x) / 2;
            int32_t ey = np.on_curve ? np.y : (p.y + np.y) / 2;
            flatten_quad(lx, ly, p.x, p.y, ex, ey, edge_cnt);
            lx = ex; ly = ey;
            if (np.on_curve && k + 1u < cnt) k++;
          }
        }
        push_edge(lx, ly, sx, sy, edge_cnt);
      }
      start = (uint16_t)(end + 1u);
    }
  }
  return 1;
}

static int decode_glyph_rec(const struct capy_ttf_face *face, uint16_t gid,
                            uint32_t size_q6, const struct ttf_comp_ref *parent_xf,
                            uint32_t depth, uint32_t *edge_cnt,
                            int32_t *min_x, int32_t *min_y,
                            int32_t *max_x, int32_t *max_y) {
  uint32_t goff = 0u, glen = 0u, pos = 10u, nc = 0u;
  const uint8_t *g;
  int16_t n_cont;
  int any = 0;
  if (depth >= TTF_COMP_DEPTH || !glyph_range(face, gid, &goff, &glen) || glen < 10u)
    return 0;
  g = face->data + goff;
  n_cont = rd_s16(g);
  if (n_cont > 0) {
    return decode_simple_glyph_xf(face, gid, size_q6, parent_xf, edge_cnt,
                                  min_x, min_y, max_x, max_y);
  }
  if (n_cont == 0) return 0;
  while (nc < TTF_COMP_MAX && pos + 4u <= glen) {
    uint16_t fl = rd_u16(g + pos);
    struct ttf_comp_ref cr;
    int32_t arg1 = 0, arg2 = 0;
    cr.gid = rd_u16(g + pos + 2u);
    pos += 4u;
    cr.a = 16384; cr.b = 0; cr.c = 0; cr.d = 16384; cr.tx = 0; cr.ty = 0;
    if (fl & 0x0001u) {
      if (pos + 4u > glen) break;
      arg1 = rd_s16(g + pos); arg2 = rd_s16(g + pos + 2u); pos += 4u;
    } else {
      if (pos + 2u > glen) break;
      arg1 = (int8_t)g[pos]; arg2 = (int8_t)g[pos + 1u]; pos += 2u;
    }
    if (fl & 0x0002u) { cr.tx = arg1; cr.ty = arg2; }
    if (fl & 0x0008u) {
      if (pos + 2u > glen) break;
      cr.a = cr.d = rd_s16(g + pos); pos += 2u;
    } else if (fl & 0x0040u) {
      if (pos + 4u > glen) break;
      cr.a = rd_s16(g + pos); cr.d = rd_s16(g + pos + 2u); pos += 4u;
    } else if (fl & 0x0080u) {
      if (pos + 8u > glen) break;
      cr.a = rd_s16(g + pos); cr.b = rd_s16(g + pos + 2u);
      cr.c = rd_s16(g + pos + 4u); cr.d = rd_s16(g + pos + 6u);
      pos += 8u;
    }
    if (parent_xf) {
      struct ttf_comp_ref m;
      m.gid = cr.gid;
      m.a = (int32_t)(((int64_t)parent_xf->a * cr.a + (int64_t)parent_xf->c * cr.b) >> 14);
      m.b = (int32_t)(((int64_t)parent_xf->b * cr.a + (int64_t)parent_xf->d * cr.b) >> 14);
      m.c = (int32_t)(((int64_t)parent_xf->a * cr.c + (int64_t)parent_xf->c * cr.d) >> 14);
      m.d = (int32_t)(((int64_t)parent_xf->b * cr.c + (int64_t)parent_xf->d * cr.d) >> 14);
      m.tx = (int32_t)(((int64_t)parent_xf->a * cr.tx + (int64_t)parent_xf->c * cr.ty) >> 14) + parent_xf->tx;
      m.ty = (int32_t)(((int64_t)parent_xf->b * cr.tx + (int64_t)parent_xf->d * cr.ty) >> 14) + parent_xf->ty;
      cr = m;
    }
    g_comps[depth][nc++] = cr;
    if (!(fl & 0x0020u)) break;
  }
  for (uint32_t i = 0u; i < nc; ++i) {
    if (decode_glyph_rec(face, g_comps[depth][i].gid, size_q6,
                         &g_comps[depth][i], depth + 1u, edge_cnt,
                         min_x, min_y, max_x, max_y))
      any = 1;
  }
  return any;
}

static struct ttf_glyph_cache_entry *rasterize_cached(
    int face_slot, const struct capy_ttf_face *face, uint16_t gid,
    uint32_t size_q6) {
  size_t i;
  for (i = 0u; i < TTF_CACHE_SLOTS; ++i) {
    if (g_cache[i].valid && g_cache[i].face_slot == (uint8_t)face_slot &&
        g_cache[i].gid == gid && g_cache[i].size_q6 == size_q6) {
      return &g_cache[i];
    }
  }
  {
    uint32_t edge_cnt = 0u;
    int32_t min_x = 1 << 20, min_y = 1 << 20, max_x = -(1 << 20), max_y = -(1 << 20);
    int32_t ix0, iy0, ix1, iy1, w, h;
    struct ttf_glyph_cache_entry *e;
    if (!decode_glyph_rec(face, gid, size_q6, NULL, 0u, &edge_cnt,
                          &min_x, &min_y, &max_x, &max_y) ||
        edge_cnt == 0u || max_x < min_x || max_y < min_y) {
      return NULL;
    }
    ix0 = (min_x >> 6) - 1;
    ix1 = ((max_x + 63) >> 6) + 1;
    iy0 = (min_y >> 6) - 1;
    iy1 = ((max_y + 63) >> 6) + 1;
    w = ix1 - ix0;
    h = iy1 - iy0;
    if (w <= 0 || h <= 0) return NULL;
    if (w > (int32_t)TTF_MAX_DIM) w = (int32_t)TTF_MAX_DIM;
    if (h > (int32_t)TTF_MAX_DIM) h = (int32_t)TTF_MAX_DIM;

    e = &g_cache[g_cache_next % TTF_CACHE_SLOTS];
    g_cache_next++;
    e->valid = 1u;
    e->face_slot = (uint8_t)face_slot;
    e->gid = gid;
    e->size_q6 = size_q6;
    e->w = (uint8_t)w;
    e->h = (uint8_t)h;
    e->bx = (int8_t)ix0;
    e->by = (int8_t)iy1; /* top offset above baseline in px (Y-up -> -by) */
    for (i = 0u; i < (size_t)w * (size_t)h; ++i) e->alpha[i] = 0u;

    for (int32_t py = 0; py < h; ++py) {
      for (int sy = 0; sy < TTF_MAX_SUBPX; ++sy) {
        int32_t y_q6 = (iy1 - py) * 64 - (sy * 16 + 8);
        size_t nh = 0u;
        for (uint32_t ei = 0u; ei < edge_cnt && nh < 64u; ++ei) {
          struct ttf_edge ed = g_edges[ei];
          int32_t ya = ed.y0 < ed.y1 ? ed.y0 : ed.y1;
          int32_t yb = ed.y0 < ed.y1 ? ed.y1 : ed.y0;
          if (y_q6 >= ya && y_q6 < yb) {
            int32_t x_q6 = ed.x0 + (int32_t)(((int64_t)(ed.x1 - ed.x0) *
                                              (y_q6 - ed.y0)) /
                                             (ed.y1 - ed.y0));
            g_hits[nh++] = (int16_t)(x_q6 - ix0 * 64);
          }
        }
        /* Sort crossings ascending (insertion sort for tiny nh). */
        for (size_t a = 1u; a < nh; ++a) {
          int16_t v = g_hits[a];
          size_t b = a;
          while (b > 0u && g_hits[b - 1u] > v) {
            g_hits[b] = g_hits[b - 1u];
            b--;
          }
          g_hits[b] = v;
        }
        for (size_t k = 0u; k + 1u < nh; k += 2u) {
          int32_t sx0 = g_hits[k] >> 6;
          int32_t sx1 = (g_hits[k + 1u] + 63) >> 6;
          if (sx0 < 0) sx0 = 0;
          if (sx1 > w) sx1 = w;
          for (int32_t px = sx0; px < sx1; ++px) {
            uint32_t v = (uint32_t)e->alpha[(size_t)py * (size_t)w + (size_t)px] + 64u;
            e->alpha[(size_t)py * (size_t)w + (size_t)px] = v > 255u ? 255u : (uint8_t)v;
          }
        }
      }
    }
    return e;
  }
}

static void blend_px(uint32_t *line, int32_t px, uint32_t argb, uint32_t a) {
  if (a == 0u) return;
  if (a >= 255u) {
    line[px] = 0xFF000000u | (argb & 0x00FFFFFFu);
  } else {
    uint32_t d = line[px];
    uint32_t inv = 256u - a;
    uint32_t rb = (((d & 0x00FF00FFu) * inv + (argb & 0x00FF00FFu) * a) >> 8) & 0x00FF00FFu;
    uint32_t g = ((((d >> 8) & 0xFFu) * inv + ((argb >> 8) & 0xFFu) * a) >> 8) & 0xFFu;
    line[px] = 0xFF000000u | rb | (g << 8);
  }
}

int browser_font_ttf_draw_glyph(const struct capy_ttf_face *face, uint16_t gid,
                                uint32_t size_q6, int synth_italic,
                                uint32_t *out, uint32_t ow, uint32_t oh,
                                int32_t pen_x, int32_t baseline_y,
                                int32_t cx0, int32_t cy0,
                                int32_t cx1, int32_t cy1,
                                uint32_t argb, uint8_t alpha) {
  int slot = -1;
  struct ttf_glyph_cache_entry *e;
  if (!face || !face->active || !out || alpha == 0u) return 0;
  for (size_t i = 0u; i < CAPY_FONT_MAX_FACES; ++i) {
    if (&g_faces[i] == face) { slot = (int)i; break; }
  }
  if (slot < 0) return 0;
  e = rasterize_cached(slot, face, gid, size_q6);
  if (!e) return 0;
  for (uint32_t ry = 0u; ry < e->h; ++ry) {
    int32_t py = baseline_y - (int32_t)e->by + (int32_t)ry;
    int32_t shear = synth_italic ? (((int32_t)e->by - (int32_t)ry) / 4) : 0;
    uint32_t *line;
    if (py < cy0 || py >= cy1 || py < 0 || py >= (int32_t)oh) continue;
    line = out + (size_t)py * ow;
    for (uint32_t rx = 0u; rx < e->w; ++rx) {
      uint8_t cov = e->alpha[(size_t)ry * (size_t)e->w + (size_t)rx];
      int32_t px = pen_x + (int32_t)e->bx + (int32_t)rx + shear;
      if (cov == 0u || px < cx0 || px >= cx1 || px < 0 || px >= (int32_t)ow) continue;
      blend_px(line, px, argb, (alpha == 255u) ? cov : (((uint32_t)alpha * cov + 127u) / 255u));
    }
  }
  return 1;
}

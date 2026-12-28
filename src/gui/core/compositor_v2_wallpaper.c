#include "gui/core/internal/compositor_v2_internal.h"
#ifndef UNIT_TEST
#include "memory/kmem.h"
#include "memory/pmm.h"
#include "fs/vfs.h"
#else
#include <stdlib.h>
#endif

#if defined(CAPYOS_HAVE_KERNEL_CAPYCODECS_IMAGE)
#include "capy_image.h"
#ifndef UNIT_TEST
#include "tinf.h"
#endif
#endif

struct wp_cache {
  uint32_t *pixels;
  size_t pages;
  uint32_t w;
  uint32_t h;
  uint8_t wp_id;
  int ready;
};

static struct wp_cache g_wp_cache[CAPY_WALLPAPER_COUNT];
static uint8_t g_active_wp_id = CAPY_WALLPAPER_IGARAPE;
static char g_custom_wp_path[128];
static uint32_t g_last_wp_w = 0u;
static uint32_t g_last_wp_h = 0u;
static uint8_t g_bright_lut[256];
static uint8_t g_bright_lut_pct = 255u;

uint32_t comp2_wallpaper_solid_color(uint8_t wallpaper_id) {
  switch (wallpaper_id) {
    case CAPY_WALLPAPER_VAZANTE: return 0x000B183Bu;
    case CAPY_WALLPAPER_BURITI:  return 0x00743C52u;
    case CAPY_WALLPAPER_IGARAPE:
    default:                     return 0x0007565Bu;
  }
}

uint8_t comp2_wallpaper_active_id(void) {
  return g_active_wp_id;
}

static void free_pmm_buf(uint32_t *ptr, size_t pages) {
  if (!ptr) return;
#ifdef UNIT_TEST
  (void)pages;
  free(ptr);
#else
  if (pages > 0u) pmm_free_pages((uint64_t)(uintptr_t)ptr, pages);
#endif
}

#if defined(CAPYOS_HAVE_KERNEL_CAPYCODECS_IMAGE)
static uint32_t *alloc_pmm_buf(size_t bytes, size_t *out_pages) {
  if (bytes == 0u) return NULL;
#ifdef UNIT_TEST
  uint32_t *p = (uint32_t *)malloc(bytes);
  if (p && out_pages) *out_pages = (bytes + 4095u) / 4096u;
  return p;
#else
  size_t pages = (bytes + PMM_PAGE_SIZE - 1u) / PMM_PAGE_SIZE;
  if (!pmm_tier_has_headroom(PMM_TIER_DESKTOP_INTERACTIVE, pages)) return NULL;
  uint64_t phys = pmm_alloc_pages(pages);
  if (!phys) return NULL;
  if (out_pages) *out_pages = pages;
  return (uint32_t *)(uintptr_t)phys;
#endif
}
#endif

#if defined(CAPYOS_HAVE_KERNEL_CAPYCODECS_IMAGE)
static void *wp_codec_alloc(size_t size, void *user_data) {
  (void)user_data;
  if (size == 0u || size > 16u * 1024u * 1024u) return NULL;
#ifdef UNIT_TEST
  return malloc(size);
#else
  size_t total = size + 16u;
  size_t pages = (total + PMM_PAGE_SIZE - 1u) / PMM_PAGE_SIZE;
  if (!pmm_tier_has_headroom(PMM_TIER_DESKTOP_INTERACTIVE, pages)) return NULL;
  uint64_t phys = pmm_alloc_pages(pages);
  if (!phys) return NULL;
  uint64_t *hdr = (uint64_t *)(uintptr_t)phys;
  hdr[0] = (uint64_t)pages;
  hdr[1] = 0x5750414Cu;
  return (void *)(uintptr_t)(phys + 16u);
#endif
}

static void wp_codec_free(void *ptr, void *user_data) {
  (void)user_data;
  if (!ptr) return;
#ifdef UNIT_TEST
  free(ptr);
#else
  uint64_t *hdr = (uint64_t *)((uintptr_t)ptr - 16u);
  if (hdr[1] == 0x5750414Cu && hdr[0] > 0u && hdr[0] <= 8192u) {
    size_t pages = (size_t)hdr[0];
    hdr[1] = 0u;
    pmm_free_pages((uint64_t)(uintptr_t)hdr, pages);
  }
#endif
}

static void embedded_wallpaper_blob(uint8_t wp_id, const uint8_t **out_data,
                                    size_t *out_len) {
  const uint8_t *s = NULL;
  const uint8_t *e = NULL;
  if (wp_id == CAPY_WALLPAPER_VAZANTE) {
    s = capyos_wp_vazante_start;
    e = capyos_wp_vazante_end;
  } else if (wp_id == CAPY_WALLPAPER_BURITI) {
    s = capyos_wp_buriti_start;
    e = capyos_wp_buriti_end;
  } else {
    s = capyos_wp_igarape_start;
    e = capyos_wp_igarape_end;
  }
  if (!s || !e || (uintptr_t)e <= (uintptr_t)s) {
    *out_data = NULL;
    *out_len = 0u;
    return;
  }
  *out_data = s;
  *out_len = (size_t)((uintptr_t)e - (uintptr_t)s);
}

static void focal_point_pct(uint8_t wp_id, uint32_t *fx, uint32_t *fy) {
  if (wp_id == CAPY_WALLPAPER_VAZANTE) {
    *fx = 70u; *fy = 48u;
  } else if (wp_id == CAPY_WALLPAPER_BURITI) {
    *fx = 72u; *fy = 50u;
  } else {
    *fx = 68u; *fy = 45u;
  }
}

static void scale_cover_focal(const uint32_t *src, uint32_t sw, uint32_t sh,
                              uint32_t *dst, uint32_t dw, uint32_t dh,
                              uint8_t wp_id) {
  if (!src || !dst || sw == 0u || sh == 0u || dw == 0u || dh == 0u) return;
  uint32_t fx_pct = 50u, fy_pct = 50u;
  focal_point_pct(wp_id, &fx_pct, &fy_pct);

  /* Cover-fit: choose uniform scale matching the larger ratio sw/dw vs sh/dh */
  uint64_t cw = sw;
  uint64_t ch = sh;
  if ((uint64_t)sw * dh > (uint64_t)sh * dw) {
    cw = ((uint64_t)sh * dw) / dh;
    if (cw == 0u) cw = 1u;
  } else {
    ch = ((uint64_t)sw * dh) / dw;
    if (ch == 0u) ch = 1u;
  }
  uint32_t off_x = (uint32_t)(((sw - cw) * fx_pct) / 100u);
  uint32_t off_y = (uint32_t)(((sh - ch) * fy_pct) / 100u);

  for (uint32_t y = 0u; y < dh; ++y) {
    uint32_t sy = off_y + (uint32_t)(((uint64_t)y * ch) / dh);
    if (sy >= sh) sy = sh - 1u;
    const uint32_t *srow = src + (size_t)sy * sw;
    uint32_t *drow = dst + (size_t)y * dw;
    for (uint32_t x = 0u; x < dw; ++x) {
      uint32_t sx = off_x + (uint32_t)(((uint64_t)x * cw) / dw);
      if (sx >= sw) sx = sw - 1u;
      drow[x] = srow[sx] & 0x00FFFFFFu;
    }
  }
}
#endif

#if defined(CAPYOS_HAVE_KERNEL_CAPYCODECS_IMAGE) && !defined(UNIT_TEST)
static int wp_png_inflate(uint8_t *dest, size_t *dest_len, const uint8_t *src,
                          size_t src_len, void *user_data);
#endif

static int wp_path_valid(const char *p) {
  size_t len = 0u;
  if (!p || p[0] != '/') return 0;
  while (p[len]) {
    unsigned char c = (unsigned char)p[len];
    if (c < 0x20u || c == 0x7Fu || c == '\\') return 0;
    if (p[len] == '.' && p[len + 1u] == '.' &&
        (len == 0u || p[len - 1u] == '/') &&
        (p[len + 2u] == '\0' || p[len + 2u] == '/')) return 0;
    if (++len >= sizeof(g_custom_wp_path)) return 0;
  }
  return len > 1u;
}

static void wp_copy_path(char *dst, size_t cap, const char *src) {
  size_t i = 0u;
  if (!dst || cap == 0u) return;
  if (!src) { dst[0] = '\0'; return; }
  while (src[i] && i + 1u < cap) { dst[i] = src[i]; i++; }
  dst[i] = '\0';
}

const char *comp2_wallpaper_custom_path(void) {
  return g_custom_wp_path;
}

static int wp_decode_custom_to_slot(const uint8_t *file_bytes, size_t file_size,
                                    uint32_t w, uint32_t h) {
#if defined(CAPYOS_HAVE_KERNEL_CAPYCODECS_IMAGE)
  struct capy_image_allocator alloc = {wp_codec_alloc, wp_codec_free, NULL};
  struct capy_image_limits lim;
  struct capy_image_rgba32 img;
  int rc = CAPY_IMAGE_ERR_UNSUPPORTED_FORMAT;
  if (!file_bytes || file_size < 4u || file_size > 4u * 1024u * 1024u) return -1;
  if (w == 0u || h == 0u) { w = 1280u; h = 800u; }
  capy_image_default_limits(&lim);
  lim.max_width = 1920u;
  lim.max_height = 1200u;
  lim.max_output_bytes = 12u * 1024u * 1024u;
  lim.max_temporary_bytes = 6u * 1024u * 1024u;
  img.pixels = NULL; img.width = 0u; img.height = 0u;
  if (file_bytes[0] == 0xFFu && file_bytes[1] == 0xD8u) {
    rc = capy_jpeg_decode_memory_limited(file_bytes, file_size, &alloc, &lim, &img);
  }
#ifndef UNIT_TEST
  else if (file_bytes[0] == 'B' && file_bytes[1] == 'M') {
    rc = capy_bmp_decode_memory_limited(file_bytes, file_size, &alloc, &lim, &img);
  } else if (file_size >= 8u && file_bytes[0] == 0x89u &&
             file_bytes[1] == 'P' && file_bytes[2] == 'N' &&
             file_bytes[3] == 'G') {
    struct capy_image_inflater inf = {wp_png_inflate, NULL};
    rc = capy_png_decode_memory_limited(file_bytes, file_size, &alloc, &inf, &lim, &img);
  }
#else
  else if (file_bytes[0] == 'B' && file_bytes[1] == 'M') {
    rc = capy_bmp_decode_memory_limited(file_bytes, file_size, &alloc, &lim, &img);
  }
#endif
  if (rc != CAPY_IMAGE_OK || !img.pixels || img.width == 0u || img.height == 0u) {
    if (img.pixels) wp_codec_free(img.pixels, NULL);
    return -1;
  }
  size_t need_bytes = (size_t)w * (size_t)h * sizeof(uint32_t);
  size_t pages = 0u;
  uint32_t *scaled = alloc_pmm_buf(need_bytes, &pages);
  if (!scaled) { wp_codec_free(img.pixels, NULL); return -1; }
  scale_cover_focal(img.pixels, img.width, img.height, scaled, w, h,
                    CAPY_WALLPAPER_CUSTOM);
  wp_codec_free(img.pixels, NULL);
  struct wp_cache *slot = &g_wp_cache[CAPY_WALLPAPER_CUSTOM];
  if (slot->pixels) free_pmm_buf(slot->pixels, slot->pages);
  slot->pixels = scaled; slot->pages = pages;
  slot->w = w; slot->h = h; slot->wp_id = CAPY_WALLPAPER_CUSTOM; slot->ready = 1;
  return 0;
#else
  (void)file_bytes; (void)file_size; (void)w; (void)h;
  return -1;
#endif
}

int comp2_wallpaper_set_custom_memory(const uint8_t *file_bytes,
                                      size_t file_size, uint32_t width,
                                      uint32_t height) {
  if (wp_decode_custom_to_slot(file_bytes, file_size, width, height) != 0) return -1;
  g_active_wp_id = CAPY_WALLPAPER_CUSTOM;
  g_theme_v2.wallpaper_id = CAPY_WALLPAPER_CUSTOM;
  comp2_blur_cache_invalidate_all();
  comp2_scene_generation_bump();
  return 0;
}

static int wp_load_custom_from_vfs(const char *vfs_path, uint32_t w, uint32_t h) {
#if defined(CAPYOS_HAVE_KERNEL_CAPYCODECS_IMAGE) && !defined(UNIT_TEST)
  if (!wp_path_valid(vfs_path)) return -1;
  struct file *f = vfs_open(vfs_path, VFS_OPEN_READ);
  if (!f) return -1;
  size_t max_bytes = 4u * 1024u * 1024u;
  size_t buf_pages = (max_bytes + PMM_PAGE_SIZE - 1u) / PMM_PAGE_SIZE;
  if (!pmm_tier_has_headroom(PMM_TIER_DESKTOP_INTERACTIVE, buf_pages)) {
    vfs_close(f);
    return -1;
  }
  uint64_t phys = pmm_alloc_pages(buf_pages);
  if (!phys) { vfs_close(f); return -1; }
  uint8_t *buf = (uint8_t *)(uintptr_t)phys;
  size_t total = 0u;
  while (total < max_bytes) {
    long n = vfs_read(f, buf + total, max_bytes - total);
    if (n <= 0) break;
    total += (size_t)n;
  }
  uint8_t probe = 0u;
  long extra = (total == max_bytes) ? vfs_read(f, &probe, 1u) : 0;
  vfs_close(f);
  int rc = (total >= 4u && extra <= 0) ? wp_decode_custom_to_slot(buf, total, w, h) : -1;
  pmm_free_pages(phys, buf_pages);
  return rc;
#else
  (void)vfs_path; (void)w; (void)h;
  return -1;
#endif
}

int comp2_wallpaper_set_custom_file(const char *vfs_path) {
  if (!wp_path_valid(vfs_path)) return -1;
  uint32_t w = g_last_wp_w ? g_last_wp_w : 1280u;
  uint32_t h = g_last_wp_h ? g_last_wp_h : 800u;
  if (wp_load_custom_from_vfs(vfs_path, w, h) != 0) return -1;
  wp_copy_path(g_custom_wp_path, sizeof(g_custom_wp_path), vfs_path);
  g_active_wp_id = CAPY_WALLPAPER_CUSTOM;
  g_theme_v2.wallpaper_id = CAPY_WALLPAPER_CUSTOM;
  comp2_blur_cache_invalidate_all();
  comp2_scene_generation_bump();
  return 0;
}

static void ensure_wallpaper_slot(uint8_t wp_id, uint32_t w, uint32_t h) {
  if (w == 0u || h == 0u) return;
  g_last_wp_w = w; g_last_wp_h = h;
  if (wp_id >= CAPY_WALLPAPER_COUNT) wp_id = CAPY_WALLPAPER_IGARAPE;
  struct wp_cache *slot = &g_wp_cache[wp_id];
  if (slot->ready && slot->pixels && slot->w == w && slot->h == h) return;
  if (wp_id == CAPY_WALLPAPER_CUSTOM) {
    if (g_custom_wp_path[0] && wp_load_custom_from_vfs(g_custom_wp_path, w, h) == 0) return;
    if (slot->ready && slot->pixels) return;
    wp_id = CAPY_WALLPAPER_IGARAPE;
    slot = &g_wp_cache[wp_id];
    if (slot->ready && slot->pixels && slot->w == w && slot->h == h) return;
  }

  if (slot->pixels) {
    free_pmm_buf(slot->pixels, slot->pages);
    slot->pixels = NULL;
    slot->pages = 0u;
    slot->ready = 0;
  }

#if defined(CAPYOS_HAVE_KERNEL_CAPYCODECS_IMAGE)
  const uint8_t *blob = NULL;
  size_t blob_len = 0u;
  embedded_wallpaper_blob(wp_id, &blob, &blob_len);
  if (blob && blob_len > 0u) {
    struct capy_image_allocator alloc = {wp_codec_alloc, wp_codec_free, NULL};
    struct capy_image_limits lim;
    capy_image_default_limits(&lim);
    lim.max_width = 1920u;
    lim.max_height = 1200u;
    lim.max_output_bytes = 12u * 1024u * 1024u;
    lim.max_temporary_bytes = 6u * 1024u * 1024u;

    struct capy_image_rgba32 img;
    if (capy_jpeg_decode_memory_limited(blob, blob_len, &alloc, &lim, &img) ==
            CAPY_IMAGE_OK &&
        img.pixels) {
      size_t need_bytes = (size_t)w * (size_t)h * sizeof(uint32_t);
      size_t pages = 0u;
      uint32_t *scaled = alloc_pmm_buf(need_bytes, &pages);
      if (scaled) {
        scale_cover_focal(img.pixels, img.width, img.height, scaled, w, h,
                          wp_id);
        slot->pixels = scaled;
        slot->pages = pages;
        slot->w = w;
        slot->h = h;
        slot->wp_id = wp_id;
        slot->ready = 1;
      }
      wp_codec_free(img.pixels, NULL);
    }
  }
#endif
}

void comp2_wallpaper_set_active(uint8_t wallpaper_id) {
  if (wallpaper_id >= CAPY_WALLPAPER_COUNT) wallpaper_id = CAPY_WALLPAPER_IGARAPE;
  if (g_active_wp_id != wallpaper_id) {
    g_active_wp_id = wallpaper_id;
    comp2_blur_cache_invalidate_all();
    comp2_scene_generation_bump();
  }
}

void comp2_wallpaper_warm(uint32_t width, uint32_t height) {
  if (width < 640u || height < 480u) return;
  ensure_wallpaper_slot(g_active_wp_id, width, height);
#ifndef UNIT_TEST
  size_t per_wp_pages =
      ((size_t)width * (size_t)height * sizeof(uint32_t) + PMM_PAGE_SIZE - 1u) /
      PMM_PAGE_SIZE;
  if (pmm_tier_has_headroom(PMM_TIER_DESKTOP_INTERACTIVE, per_wp_pages * 4u)) {
    for (uint8_t id = 0u; id < CAPY_WALLPAPER_COUNT; ++id) {
      if (id != g_active_wp_id) ensure_wallpaper_slot(id, width, height);
    }
  }
#endif
}

void comp2_wallpaper_release_all(void) {
  for (uint8_t id = 0u; id < CAPY_WALLPAPER_COUNT; ++id) {
    if (g_wp_cache[id].pixels) {
      free_pmm_buf(g_wp_cache[id].pixels, g_wp_cache[id].pages);
      g_wp_cache[id].pixels = NULL;
      g_wp_cache[id].pages = 0u;
    }
    g_wp_cache[id].ready = 0;
  }
}

static void ensure_bright_lut(uint8_t bright) {
  if (g_bright_lut_pct == bright) return;
  for (uint32_t i = 0u; i < 256u; ++i) {
    g_bright_lut[i] =
        (uint8_t)((comp2_apply_brightness(i << 16, bright) >> 16) & 0xFFu);
  }
  g_bright_lut_pct = bright;
}

void comp2_wallpaper_blit(struct gui_surface *dst, const struct gui_rect *rect) {
  struct gui_rect area;
  if (!comp2_surface_clip(dst, NULL, rect, &area)) return;

  ensure_wallpaper_slot(g_active_wp_id, dst->width, dst->height);
  uint32_t pitch_px = dst->pitch / 4u;
  uint8_t bright = g_theme_v2.brightness_pct;
  const struct wp_cache *slot = &g_wp_cache[g_active_wp_id];

  if (slot->ready && slot->pixels && slot->w == dst->width &&
      slot->h == dst->height) {
    if (bright >= 100u && pitch_px == slot->w) {
      comp2_tiles_compose_solid_or_copy(dst->pixels, slot->pixels, pitch_px,
                                        &area, 0u, 1);
      return;
    }
    if (bright < 100u) ensure_bright_lut(bright);
    for (uint32_t row = 0u; row < area.height; ++row) {
      int32_t gy = area.y + (int32_t)row;
      const uint32_t *src =
          slot->pixels + (size_t)gy * slot->w + (size_t)area.x;
      uint32_t *line = dst->pixels + (size_t)gy * pitch_px + (size_t)area.x;
      if (bright >= 100u) {
        comp_copy_pixels(line, src, area.width);
      } else {
        for (uint32_t col = 0u; col < area.width; ++col) {
          uint32_t px = src[col];
          line[col] = ((uint32_t)g_bright_lut[(px >> 16) & 0xFFu] << 16) |
                      ((uint32_t)g_bright_lut[(px >> 8) & 0xFFu] << 8) |
                      (uint32_t)g_bright_lut[px & 0xFFu];
        }
      }
    }
    return;
  }

  uint32_t solid = comp2_apply_brightness(
      comp2_wallpaper_solid_color(g_active_wp_id), bright);
  for (uint32_t row = 0u; row < area.height; ++row) {
    uint32_t *line =
        dst->pixels + (size_t)(area.y + (int32_t)row) * pitch_px + (size_t)area.x;
    comp_memset32(line, solid, area.width);
  }
}

#if defined(CAPYOS_HAVE_KERNEL_CAPYCODECS_IMAGE) && !defined(UNIT_TEST)
static int wp_png_inflate(uint8_t *dest, size_t *dest_len, const uint8_t *src,
                          size_t src_len, void *user_data) {
  unsigned int out_len = (unsigned int)(dest_len ? *dest_len : 0u);
  int rc;
  (void)user_data;
  if (!dest || !dest_len || !src) return -1;
  rc = tinf_zlib_uncompress(dest, &out_len, src, (unsigned int)src_len);
  *dest_len = (size_t)out_len;
  return rc == TINF_OK ? 0 : -1;
}
#endif

int comp2_decode_thumbnail_xrgb(const uint8_t *file_bytes, size_t file_size,
                                uint32_t *dst_xrgb, uint32_t dst_w,
                                uint32_t dst_h) {
  if (!file_bytes || file_size < 4u || !dst_xrgb || dst_w == 0u || dst_h == 0u) {
    return -1;
  }
#if defined(CAPYOS_HAVE_KERNEL_CAPYCODECS_IMAGE)
  struct capy_image_allocator alloc = {wp_codec_alloc, wp_codec_free, NULL};
  struct capy_image_limits lim;
  struct capy_image_rgba32 img;
  int rc = CAPY_IMAGE_ERR_UNSUPPORTED_FORMAT;
  capy_image_default_limits(&lim);
  lim.max_width = 1024u;
  lim.max_height = 1024u;
  lim.max_output_bytes = 4u * 1024u * 1024u;
  lim.max_temporary_bytes = 2u * 1024u * 1024u;
  img.pixels = NULL;
  img.width = 0u;
  img.height = 0u;

  if (file_bytes[0] == 0xFFu && file_bytes[1] == 0xD8u) {
    rc = capy_jpeg_decode_memory_limited(file_bytes, file_size, &alloc, &lim, &img);
  }
#ifndef UNIT_TEST
  else if (file_bytes[0] == 'B' && file_bytes[1] == 'M') {
    rc = capy_bmp_decode_memory_limited(file_bytes, file_size, &alloc, &lim, &img);
  } else if (file_size >= 8u && file_bytes[0] == 0x89u &&
             file_bytes[1] == 'P' && file_bytes[2] == 'N' &&
             file_bytes[3] == 'G') {
    struct capy_image_inflater inf = {wp_png_inflate, NULL};
    rc = capy_png_decode_memory_limited(file_bytes, file_size, &alloc, &inf,
                                        &lim, &img);
  }
#endif
  if (rc != CAPY_IMAGE_OK || !img.pixels || img.width == 0u || img.height == 0u) {
    if (img.pixels) wp_codec_free(img.pixels, NULL);
    return -1;
  }
  scale_cover_focal(img.pixels, img.width, img.height, dst_xrgb, dst_w, dst_h,
                    CAPY_WALLPAPER_IGARAPE);
  wp_codec_free(img.pixels, NULL);
  return 0;
#else
  (void)dst_xrgb;
  (void)dst_w;
  (void)dst_h;
  return -1;
#endif
}

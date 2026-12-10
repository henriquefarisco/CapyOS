/*
 * userland/bin/capybrowse/browser_image.c — CapyOS image decode adapter over
 * CapyCodecs `capy-codec-image` v2 (Etapa 7 / Slice 7.4). See browser_image.h.
 *
 * Injects a bounded bump allocator (static .bss arena, reset per decode) and a
 * tinf-backed zlib inflater (for PNG/ICO) into the decoupled CapyCodecs core.
 * Freestanding: host-testable and ring-3 linkable.
 */
#include "browser_image.h"

#include "capy_image.h" /* CapyCodecs: capy_image_decode_memory, ... */
#include "tinf.h"       /* in-tree inflater: tinf_zlib_uncompress, tinf_init */

/* Bounded arena in .bss (zero ELF bytes): 4 MiB covers 1024x1024 ARGB32
 * images plus decoder scanline/LZW temporaries cleanly; larger inputs fail
 * CAPY_IMAGE_ERR_OUT_OF_MEMORY (fail-closed). */
#define CAPYOS_IMAGE_ARENA (4u * 1024u * 1024u)
#define CAPYOS_IMAGE_MAX_DIM 1024u
#define CAPYOS_DATA_URI_RAW_MAX (256u * 1024u)

static uint8_t g_arena[CAPYOS_IMAGE_ARENA];
static uint8_t g_data_uri_scratch[CAPYOS_DATA_URI_RAW_MAX];
static size_t g_used;
static int g_tinf_ready;

static void *img_alloc(size_t size, void *user_data) {
  size_t aligned;
  void *p;
  (void)user_data;
  if (size == 0u) return 0;
  aligned = (size + 15u) & ~(size_t)15u; /* 16-byte align */
  if (aligned < size) return 0;          /* overflow */
  if (aligned > CAPYOS_IMAGE_ARENA - g_used) return 0; /* arena exhausted */
  p = g_arena + g_used;
  g_used += aligned;
  return p;
}

static void img_free(void *ptr, void *user_data) {
  (void)ptr;
  (void)user_data; /* bump arena: freed wholesale on the next decode's reset */
}

/* Wrap tinf (zlib) to the CapyCodecs inflater contract: 0 on success (with
 * *dest_len set to the inflated size), -1 on any failure. */
static int img_inflate(uint8_t *dest, size_t *dest_len, const uint8_t *source,
                       size_t source_len, void *user_data) {
  unsigned int dl;
  int rc;
  (void)user_data;
  if (!dest || !dest_len || !source) return -1;
  if (*dest_len > 0xFFFFFFFFu || source_len > 0xFFFFFFFFu) return -1;
  dl = (unsigned int)*dest_len;
  rc = tinf_zlib_uncompress(dest, &dl, source, (unsigned int)source_len);
  if (rc != TINF_OK) return -1;
  *dest_len = (size_t)dl;
  return 0;
}

int capyos_image_decode(const uint8_t *bytes, size_t len,
                        struct capyos_image *out) {
  struct capy_image_allocator allocator;
  struct capy_image_inflater inflater;
  struct capy_image_limits limits;
  struct capy_image_rgba32 rgba;

  if (out) {
    out->width = 0u;
    out->height = 0u;
    out->pixels = 0;
  }
  if (!bytes || len == 0u || !out) return -1;

  if (!g_tinf_ready) {
    tinf_init();
    g_tinf_ready = 1;
  }
  g_used = 0u; /* reset the bump arena: previous decode's pixels are now void */

  allocator.alloc = img_alloc;
  allocator.free = img_free;
  allocator.user_data = 0;
  inflater.inflate = img_inflate;
  inflater.user_data = 0;

  capy_image_default_limits(&limits);
  limits.max_width = CAPYOS_IMAGE_MAX_DIM;
  limits.max_height = CAPYOS_IMAGE_MAX_DIM;
  limits.max_output_bytes = CAPYOS_IMAGE_ARENA;
  limits.max_temporary_bytes = CAPYOS_IMAGE_ARENA;

  if (capy_image_decode_memory(bytes, len, &allocator, &inflater, &limits,
                               &rgba) != CAPY_IMAGE_OK)
    return -1;

  out->width = rgba.width;
  out->height = rgba.height;
  out->pixels = rgba.pixels; /* lives in g_arena; valid until the next decode */
  return 0;
}

static char img_lower(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static int img_starts_with_ci(const char *s, size_t len, const char *pfx) {
  size_t i = 0u;
  while (pfx[i]) {
    if (i >= len || img_lower(s[i]) != img_lower(pfx[i])) return 0;
    i++;
  }
  return 1;
}

static int img_b64_val(unsigned char c) {
  if (c >= 'A' && c <= 'Z') return (int)(c - 'A');
  if (c >= 'a' && c <= 'z') return (int)(c - 'a' + 26);
  if (c >= '0' && c <= '9') return (int)(c - '0' + 52);
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

int capyos_image_decode_data_uri(const char *uri, size_t uri_len,
                                 struct capyos_image *out) {
  size_t comma = 0u;
  size_t i;
  int has_b64 = 0;
  uint32_t acc = 0u;
  unsigned int bits = 0u;
  size_t raw_len = 0u;
  int pad = 0;

  if (out) {
    out->width = 0u;
    out->height = 0u;
    out->pixels = 0;
  }
  if (!uri || uri_len < 19u || !out) return -1;
  if (!img_starts_with_ci(uri, uri_len, "data:image/")) return -1;

  while (comma < uri_len && uri[comma] != ',') comma++;
  if (comma >= uri_len || comma + 1u >= uri_len) return -1;

  for (i = 11u; i + 7u <= comma; ++i) {
    if (uri[i] == ';' &&
        img_starts_with_ci(uri + i + 1u, comma - i - 1u, "base64")) {
      size_t end = i + 7u;
      if (end == comma || uri[end] == ';') {
        has_b64 = 1;
        break;
      }
    }
  }
  if (!has_b64) return -1;

  for (i = comma + 1u; i < uri_len; ++i) {
    unsigned char c = (unsigned char)uri[i];
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
    if (c == '=') {
      pad++;
      if (pad > 2) return -1;
      continue;
    }
    if (pad > 0) return -1;
    {
      int v = img_b64_val(c);
      if (v < 0) return -1;
      acc = (acc << 6) | (uint32_t)v;
      bits += 6u;
      if (bits >= 8u) {
        bits -= 8u;
        if (raw_len >= CAPYOS_DATA_URI_RAW_MAX) return -1;
        g_data_uri_scratch[raw_len++] = (uint8_t)((acc >> bits) & 0xFFu);
      }
    }
  }
  if (raw_len == 0u) return -1;
  return capyos_image_decode(g_data_uri_scratch, raw_len, out);
}

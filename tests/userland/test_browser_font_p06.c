/* T06 (P06, Etapa 16B) — Typography, Unicode shaping, NFC combining marks,
 * identifiable .notdef, real TTF @font-face (Regular/Italic/Arabic RTL),
 * truncated/WOFF2 fail-closed, zoom 100/125/200%, and cache discard/rebuild. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "browser_font.h"
#include "browser_font_ttf.h"
#include "text_shape.h"

static int g_failures = 0;

#define CHECK(cond, msg)                                                      \
  do {                                                                        \
    if (!(cond)) {                                                            \
      fprintf(stderr, "FAIL: %s (%s:%d)\n", (msg), __FILE__, __LINE__);       \
      g_failures++;                                                           \
    }                                                                         \
  } while (0)

static uint8_t *load_file(const char *path, size_t *out_sz) {
  FILE *fp = fopen(path, "rb");
  long sz;
  uint8_t *buf;
  if (!fp) return NULL;
  if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
  sz = ftell(fp);
  if (sz <= 0 || fseek(fp, 0, SEEK_SET) != 0) { fclose(fp); return NULL; }
  buf = (uint8_t *)malloc((size_t)sz);
  if (!buf) { fclose(fp); return NULL; }
  if (fread(buf, 1u, (size_t)sz, fp) != (size_t)sz) {
    free(buf);
    fclose(fp);
    return NULL;
  }
  fclose(fp);
  *out_sz = (size_t)sz;
  return buf;
}

static size_t count_ink(const uint32_t *fb, size_t pixels) {
  size_t cnt = 0u;
  for (size_t i = 0u; i < pixels; ++i) {
    if (fb[i] != 0xFFFFFFFFu) cnt++;
  }
  return cnt;
}

int main(void) {
  size_t pack_sz = 0u;
  uint8_t *pack = load_file("assets/display/font_noto_pack.bin", &pack_sz);
  uint32_t *fb1 = (uint32_t *)malloc(256u * 64u * sizeof(uint32_t));
  uint32_t *fb2 = (uint32_t *)malloc(256u * 64u * sizeof(uint32_t));
  uint8_t missing = 0u;

  CHECK(pack != NULL && fb1 && fb2, "load CPYF v2 font_noto_pack.bin");
  if (!pack || !fb1 || !fb2) {
    free(pack); free(fb1); free(fb2);
    return 1;
  }

  browser_font_set_external_pack(pack, pack_sz);
  browser_font_ttf_clear();
  CHECK(browser_font_available() == 1, "CPYF v2 pack valid");

  /* 1. "ação → café" composed == decomposed, &rarr; U+2192 present, zero missing. */
  {
    const char *comp = "a\xC3\xA7\xC3\xA3o \xE2\x86\x92 caf\xC3\xA9";
    const char *decomp = "ac\xCC\xA7" "a\xCC\x83o \xE2\x86\x92 cafe\xCC\x81";
    int32_t wc = browser_font_measure_q6(comp, strlen(comp), 14u * 64u, 0, 0, &missing);
    uint8_t m2 = 0u;
    int32_t wd = browser_font_measure_q6(decomp, strlen(decomp), 14u * 64u, 0, 0, &m2);
    CHECK(missing == 0u && m2 == 0u, "zero missing glyphs in 'ação → café'");
    CHECK(browser_font_has_glyph(0x2192u, 0, 0) == 1, "&rarr; U+2192 covered");
    CHECK(wc > 0 && wc == wd, "composed and decomposed PT-BR have exact same width_q6");

    memset(fb1, 0xFF, 256u * 64u * sizeof(uint32_t));
    memset(fb2, 0xFF, 256u * 64u * sizeof(uint32_t));
    browser_font_draw_styled(fb1, 256u, 64u, 4, 8, 0, 0, 256, 64,
                             comp, strlen(comp), 14u * 64u, 0, 0, 0xFF111827u,
                             255u, 0, &missing);
    browser_font_draw_styled(fb2, 256u, 64u, 4, 8, 0, 0, 256, 64,
                             decomp, strlen(decomp), 14u * 64u, 0, 0, 0xFF111827u,
                             255u, 0, &m2);
    CHECK(missing == 0u && m2 == 0u && memcmp(fb1, fb2, 256u * 64u * 4u) == 0,
          "composed and decomposed PT-BR render byte-identical pixels");
  }

  /* 2. Missing glyph renders identifiable .notdef (NOT silent space!). */
  {
    const char *unk = "\xF0\x90\x8D\x88"; /* U+10348 Gothic letter Hwair */
    missing = 0u;
    memset(fb1, 0xFF, 256u * 64u * sizeof(uint32_t));
    browser_font_draw_styled(fb1, 256u, 64u, 4, 8, 0, 0, 256, 64,
                             unk, strlen(unk), 14u * 64u, 0, 0, 0xFF000000u,
                             255u, 0, &missing);
    CHECK(missing == 1u, "missing glyph flagged");
    CHECK(count_ink(fb1, 256u * 64u) > 8u, "missing glyph draws visible .notdef box");
  }

  /* 3. Italic rendering differs visually from regular even before TTF load. */
  {
    const char *txt = "CapyOS";
    memset(fb1, 0xFF, 256u * 64u * sizeof(uint32_t));
    memset(fb2, 0xFF, 256u * 64u * sizeof(uint32_t));
    browser_font_draw_styled(fb1, 256u, 64u, 8, 8, 0, 0, 256, 64,
                             txt, 6u, 14u * 64u, 0, 0, 0xFF000000u, 255u, 0, NULL);
    browser_font_draw_styled(fb2, 256u, 64u, 8, 8, 0, 0, 256, 64,
                             txt, 6u, 14u * 64u, 0, 1, 0xFF000000u, 255u, 0, NULL);
    CHECK(count_ink(fb1, 256u * 64u) > 20u && count_ink(fb2, 256u * 64u) > 20u,
          "regular and italic draw non-blank pixels");
    CHECK(memcmp(fb1, fb2, 256u * 64u * 4u) != 0,
          "italic produces visually distinct pixels from regular");
  }

  /* 4. Zoom 100%, 125%, 200% proportional scaling <= 1px CSS. */
  {
    const char *txt = "Navegador Capy";
    int32_t w100 = browser_font_measure_q6(txt, strlen(txt),
                                           capy_text_zoom_size_q6(14u, 100u), 0, 0, NULL);
    int32_t w125 = browser_font_measure_q6(txt, strlen(txt),
                                           capy_text_zoom_size_q6(14u, 125u), 0, 0, NULL);
    int32_t w200 = browser_font_measure_q6(txt, strlen(txt),
                                           capy_text_zoom_size_q6(14u, 200u), 0, 0, NULL);
    CHECK(w100 < w125 && w125 < w200, "zoom 100 < 125 < 200");
    CHECK((w200 >= 2 * w100 ? (w200 - 2 * w100) : (2 * w100 - w200)) <= 64,
          "200% within <= 1px CSS of 2x 100%");
  }

  /* 5. Real TTF @font-face: NotoSans-Regular, NotoSans-Italic, NotoSansArabic-Regular. */
  {
    static const uint8_t k_woff2[16] = {'w', 'O', 'F', '2', 0, 1, 0, 0, 0, 0, 0, 16, 0, 0, 0, 0};
    size_t reg_sz = 0u, it_sz = 0u, ar_sz = 0u;
    uint8_t *reg = load_file("/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf", &reg_sz);
    uint8_t *it  = load_file("/usr/share/fonts/truetype/noto/NotoSans-Italic.ttf", &it_sz);
    uint8_t *ar  = load_file("/usr/share/fonts/truetype/noto/NotoSansArabic-Regular.ttf", &ar_sz);

    CHECK(browser_font_ttf_register("bad-w2", 400u, 0u, k_woff2, sizeof(k_woff2)) ==
              CAPY_FONT_ERR_WOFF2_UNSUP,
          "WOFF2 header rejected explicitly without crash");
    if (reg) {
      CHECK(browser_font_ttf_register("trunc", 400u, 0u, reg, 10u) < 0,
            "truncated TTF (10 B) rejected");
      CHECK(browser_font_ttf_register("trunc", 400u, 0u, reg, 64u) < 0,
            "truncated TTF (64 B) rejected");
      CHECK(browser_font_ttf_register("trunc", 400u, 0u, reg, reg_sz / 3u) < 0,
            "truncated TTF (1/3) rejected");
      CHECK(browser_font_ttf_register("Noto Sans", 400u, 0u, reg, reg_sz) >= 0,
            "real NotoSans-Regular.ttf registered");
    }
    if (it) {
      CHECK(browser_font_ttf_register("Noto Sans", 400u, 1u, it, it_sz) >= 0,
            "real NotoSans-Italic.ttf registered");
    }
    if (ar) {
      CHECK(browser_font_ttf_register("Noto Sans Arabic", 400u, 0u, ar, ar_sz) >= 0,
            "real NotoSansArabic-Regular.ttf registered");
      CHECK(browser_font_has_glyph(0x0645u, 0, 0) == 1,
            "Arabic Meem U+0645 covered by loaded TTF fallback");
    }

    if (reg && it) {
      memset(fb1, 0xFF, 256u * 64u * sizeof(uint32_t));
      memset(fb2, 0xFF, 256u * 64u * sizeof(uint32_t));
      browser_font_draw_styled(fb1, 256u, 64u, 8, 8, 0, 0, 256, 64,
                               "Acao", 4u, 18u * 64u, 0, 1, 0xFF111827u,
                               255u, 0, &missing);
      CHECK(count_ink(fb1, 256u * 64u) > 30u,
            "real NotoSans-Italic.ttf rasterizes AA glyphs");
      browser_font_cache_clear();
      browser_font_draw_styled(fb2, 256u, 64u, 8, 8, 0, 0, 256, 64,
                               "Acao", 4u, 18u * 64u, 0, 1, 0xFF111827u,
                               255u, 0, &missing);
      CHECK(memcmp(fb1, fb2, 256u * 64u * 4u) == 0,
            "cache discard and rebuild produces byte-identical buffer");
    }
    browser_font_ttf_clear();
    free(reg); free(it); free(ar);
  }

  browser_font_set_external_pack(NULL, 0u);
  free(pack); free(fb1); free(fb2);
  printf("[test_browser_font_p06] failures=%d\n", g_failures);
  return g_failures ? 1 : 0;
}

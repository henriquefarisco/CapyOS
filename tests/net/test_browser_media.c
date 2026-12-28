/* Host tests for CapyOS Etapa 12 rich browser media (GIF, data:image, video, DOM). */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "browser_image.h"
#include "browser_pipeline.h"
#include "browser_render_pixel.h"
#include "browser_video.h"
#ifdef CAPYOS_HAVE_CAPYCODECS_AAC
#include "aac_decode.h"
#endif
#ifdef CAPYOS_HAVE_CAPYCODECS_FLAC
#include "flac_decode.h"
#endif
#ifdef CAPYOS_HAVE_CAPYCODECS_WEBM_VORBIS
#include "webm_vorbis.h"
#endif

static int g_runs = 0;
static int g_passes = 0;

#define CHECK(cond, msg)                                                 \
  do {                                                                   \
    g_runs++;                                                            \
    if (cond) {                                                          \
      g_passes++;                                                        \
    } else {                                                             \
      fprintf(stderr, "FAIL: %s (%s:%d)\n", (msg), __FILE__, __LINE__); \
    }                                                                    \
  } while (0)

/* Valid 1x1 red GIF89a */
static const uint8_t k_gif_1x1[35] = {
    'G','I','F','8','9','a',
    0x01,0x00, 0x01,0x00, 0x80, 0x00, 0x00,
    0xFF,0x00,0x00, 0x00,0x00,0x00,
    0x2C, 0x00,0x00, 0x00,0x00, 0x01,0x00, 0x01,0x00, 0x00,
    0x02, 0x02, 0x44, 0x01, 0x00,
    0x3B
};

/* Base64 of k_gif_1x1 (35 bytes) */
static const char k_data_gif_uri[] =
    "data:image/gif;base64,R0lGODlhAQABAIAAAP8AAAAAACwAAAAAAQABAAACAkQBADs=";

/* Valid 8x8 opaque blue lossless WebP (VP8L). */
static const uint8_t k_webp_blue_8x8[36] = {
    0x52u, 0x49u, 0x46u, 0x46u, 0x1cu, 0x00u, 0x00u, 0x00u, 0x57u, 0x45u, 0x42u,
    0x50u, 0x56u, 0x50u, 0x38u, 0x4cu, 0x0fu, 0x00u, 0x00u, 0x00u, 0x2fu, 0x07u,
    0xc0u, 0x01u, 0x00u, 0x07u, 0x10u, 0xd1u, 0xffu, 0xfeu, 0x07u, 0x22u, 0xa2u,
    0xffu, 0x01u, 0x00u
};

/* Valid 2x2 2-frame Y4M (YUV420p) */
static const uint8_t k_y4m_2f[] = {
    'Y','U','V','4','M','P','E','G','2',' ',
    'W','2',' ','H','2',' ','F','2','5',':','1',' ',
    'I','p',' ','A','1',':','1',' ','C','4','2','0','j','p','e','g','\n',
    'F','R','A','M','E','\n',
    0x10,0x10,0x10,0x10, 0x80, 0x80,
    'F','R','A','M','E','\n',
    0xEB,0xEB,0xEB,0xEB, 0x80, 0x80
};

static uint32_t g_fb[320u * 240u];

static int test_resolve_img(void *ctx, const char *src, size_t len,
                            const uint32_t **px, uint32_t *w, uint32_t *h) {
  static struct capyos_image img;
  (void)ctx;
  if (len >= 11u && memcmp(src, "data:image/", 11u) == 0) {
    if (capyos_image_decode_data_uri(src, len, &img) != 0) return 0;
    *px = img.pixels;
    *w = img.width;
    *h = img.height;
    return 1;
  }
  if (capyos_image_decode(k_gif_1x1, sizeof(k_gif_1x1), &img) != 0) return 0;
  *px = img.pixels;
  *w = img.width;
  *h = img.height;
  return 1;
}

static int test_resolve_vid(void *ctx, const char *src, size_t len,
                            size_t dom_node, uint32_t media_flags,
                            const uint32_t **px, uint32_t *w, uint32_t *h,
                            int *playing, uint32_t *fidx, uint32_t *fcnt) {
  static struct capyos_video_frame vf;
  (void)ctx;
  (void)src;
  (void)len;
  (void)dom_node;
  (void)media_flags;
  if (capyos_video_decode_frame(k_y4m_2f, sizeof(k_y4m_2f), 1u, &vf) != 0)
    return 0;
  *px = vf.pixels;
  *w = vf.width;
  *h = vf.height;
  if (playing) *playing = 1;
  if (fidx) *fidx = 1u;
  if (fcnt) *fcnt = 2u;
  return 1;
}

int main(void) {
  struct capyos_image img;
  struct capyos_video_info vi;
  struct capyos_video_frame vf0, vf1;
  struct capy_js_policy pol;
  struct capy_js_report rep;
  struct capyos_browser_pipeline_stats ps;
  struct capyos_browser_pixel_opts opts;
  struct capyos_browser_pixel_stats rstats;
  const struct capy_dl *dl;
  static const char html[] =
      "<!doctype html><html><body class=\"wrap\">"
      "<img width=\"32\" height=\"32\" alt=\"RedDot\" "
      "src=\"data:image/gif;base64,"
      "R0lGODlhAQABAIAAAP8AAAAAACH5BAEAAAAALAAAAAABAAEAAAICRAEAOw==\">"
      "<video id=\"v\" controls poster=\"/poster.gif\">"
      "<source src=\"/clip.y4m\"></video>"
      "<script>"
      "var w = document.querySelector(\".wrap\");"
      "var note = document.createElement(\"p\");"
      "note.textContent = \"Video Ready\";"
      "w.appendChild(note);"
      "var vid = document.querySelector(\"video\");"
      "vid.play();"
      "</script></body></html>";
  static const char css[] = ".wrap { background: #102030 no-repeat; }";

  printf("[test_browser_media]\n");

  /* 1. GIF + data:image decode + fail-closed data:text/html */
  CHECK(capyos_image_decode(k_gif_1x1, sizeof(k_gif_1x1), &img) == 0 &&
            img.width == 1u && img.height == 1u && img.pixels[0] == 0xFFFF0000u,
        "1x1 GIF decodes to opaque red");
  CHECK(capyos_image_decode_data_uri(k_data_gif_uri, sizeof(k_data_gif_uri) - 1u,
                                     &img) == 0 &&
            img.width == 1u && img.pixels[0] == 0xFFFF0000u,
        "data:image/gif;base64 decodes cleanly");
  CHECK(capyos_image_decode_data_uri("data:text/html;base64,PGI+", 24u, &img) == -1,
        "non-image data URI rejected fail-closed");
  CHECK(capyos_image_decode(k_webp_blue_8x8, sizeof(k_webp_blue_8x8), &img) == 0 &&
            img.width == 8u && img.height == 8u &&
            (img.pixels[0] & 0x000000FFu) > 0xC0u &&
            ((img.pixels[0] >> 16) & 0xFFu) < 0x40u,
        "8x8 lossless WebP decodes to blue");

  /* 2. Video probe, multi-frame decode, and persistent streaming session */
  CHECK(capyos_video_probe(k_y4m_2f, sizeof(k_y4m_2f), &vi) == 0 &&
            vi.width == 2u && vi.height == 2u && vi.frame_count == 2u,
        "Y4M 2-frame video probe succeeds");
  CHECK(capyos_video_decode_frame(k_y4m_2f, sizeof(k_y4m_2f), 0u, &vf0) == 0 &&
            (vf0.pixels[0] & 0x00FFFFFFu) == 0x000000u,
        "Y4M frame 0 decodes to black");
  CHECK(capyos_video_decode_frame(k_y4m_2f, sizeof(k_y4m_2f), 1u, &vf1) == 0 &&
            vf1.pixels[0] == 0xFFFFFFFFu,
        "Y4M frame 1 decodes to white");
  {
    struct capyos_video_session *vs = NULL;
    struct capyos_video_info si;
    struct capyos_video_frame sf;
    int ok = 0;
    if (capyos_video_session_open(k_y4m_2f, sizeof(k_y4m_2f), &si, &vs) == 0 &&
        vs != NULL && si.frame_count == 2u &&
        capyos_video_session_next_frame(vs, &sf) == 0 &&
        (sf.pixels[0] & 0x00FFFFFFu) == 0x000000u &&
        capyos_video_session_next_frame(vs, &sf) == 0 &&
        sf.pixels[0] == 0xFFFFFFFFu &&
        capyos_video_session_seek(vs, 0u) == 0 &&
        capyos_video_session_next_frame(vs, &sf) == 0 &&
        (sf.pixels[0] & 0x00FFFFFFu) == 0x000000u) {
      ok = 1;
    }
    capyos_video_session_close(vs);
    CHECK(ok, "video streaming session open/next/seek/close succeeds");
  }
#ifdef CAPYOS_HAVE_CAPYCODECS_AAC
  {
    static struct capy_aac_dec aac_dec;
    static uint8_t aac_wav[1024];
    size_t aac_wav_len = 0u;
    CHECK(capy_aac_init(&aac_dec, 44100u, 1u) == CAPY_AAC_OK &&
              capy_aac_init(&aac_dec, 12345u, 1u) != CAPY_AAC_OK &&
              capy_aac_decode_mp4_to_wav(&aac_dec, k_y4m_2f, sizeof(k_y4m_2f),
                                         aac_wav, sizeof(aac_wav),
                                         &aac_wav_len, 1u) != CAPY_AAC_OK,
          "AAC-LC decoder linked and fails closed on non-MP4 input");
  }
#endif
#ifdef CAPYOS_HAVE_CAPYCODECS_FLAC
  {
    struct capy_audio_metadata fm;
    CHECK(capy_flac_codec_supported() == 1 &&
              capy_flac_query_memory(k_y4m_2f, sizeof(k_y4m_2f), NULL, &fm) != CAPY_AUDIO_OK,
          "FLAC decoder linked and fails closed on non-FLAC input");
  }
#endif
#ifdef CAPYOS_HAVE_CAPYCODECS_WEBM_VORBIS
  {
    struct capy_audio_metadata wm;
    CHECK(capy_webm_vorbis_codec_supported() == 1 &&
              capy_webm_vorbis_query_memory(k_y4m_2f, sizeof(k_y4m_2f), NULL, &wm) != CAPY_AUDIO_OK,
          "WebM A_VORBIS decoder linked and fails closed on non-EBML input");
  }
#endif

  /* 3. End-to-end HTML + CSS background + JS + data:image + video rasterize */
  capyos_browser_default_js_policy(&pol);
  dl = capyos_browser_build_display_list_js(
      html, sizeof(html) - 1u, css, sizeof(css) - 1u,
      "https://capy.example/", 40, &pol, &ps, &rep);
  CHECK(dl != NULL && rep.status == CAPY_JS_OK && rep.media_play_requests == 1u,
        "HTML+CSS+JS media page builds and calls video.play()");

  memset(&opts, 0, sizeof(opts));
  opts.cell_w = 8u;
  opts.cell_h = 16u;
  opts.bg = 0xFFFFFFFFu;
  opts.fg = 0xFF111111u;
  opts.link = 0xFF1A4FD0u;
  opts.resolve_image = test_resolve_img;
  opts.resolve_video = test_resolve_vid;
  CHECK(capyos_browser_render_pixels(dl, g_fb, 320u, 240u, &opts, &rstats) == 0 &&
            rstats.images_decoded >= 1u && rstats.videos_decoded >= 1u &&
            rstats.video_nodes == 1u && rstats.rect_nodes >= 1u,
        "rasterizer draws decoded data:image, video frame, and CSS background");

  printf("[test_browser_media] %d/%d checks passed\n", g_passes, g_runs);
  return (g_passes == g_runs) ? 0 : 1;
}

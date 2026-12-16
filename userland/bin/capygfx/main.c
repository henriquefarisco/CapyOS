/*
 * userland/bin/capygfx/main.c — CapyGFX ring-3 graphical surface smoke (Etapa 7
 * / Slice 7.2.2).
 *
 * The first ring-3 consumer of the Slice 7.2 graphical surface ABI. It proves
 * the whole path end-to-end against the real kernel compositor: create a window
 * (SYS_WINDOW_CREATE), fill it (SYS_SURFACE_FILL), compose an ARGB32 image in
 * its OWN buffer and blit it in (SYS_SURFACE_BLIT), present it
 * (SYS_WINDOW_PRESENT) and poll input once (SYS_WINDOW_POLL_EVENT). It exits 0
 * only if every graphical syscall succeeded; the kernel latches that success
 * into the COM1 marker `[smoke] capygfx ready`. On exit the kernel's
 * process-teardown observer destroys the owned window (exercising the cleanup
 * path). Any failure prints a diagnostic on stdout (debugcon) and exits 1.
 *
 * Deliberately self-contained: it composes pixels directly (no display-list /
 * CapyBrowser dependency), so the smoke isolates the ring-3 graphical ABI. The
 * display-list -> pixels rasterizer (browser_render_pixel) is proven separately
 * by host tests. Ring-3 conventions mirror hello/capybrowse: no host libc, bulk
 * state in .bss (the ELF loader zeroes it).
 */

#include <capylibc/capylibc.h>
#include <capylibc/capy_gfx.h>

/* Etapa 7 / Slice 7.3 (runtime proof): when built with the CapyBrowser graphical
 * core present, capygfx renders a REAL embedded HTML page through the decoupled
 * pipeline (HTML -> DOM -> CSS -> cascade -> layout -> display-list) and the 7.2
 * pixel rasterizer, then blits it — proving HTML -> pixels -> window in ring-3
 * against the real compositor. Without the core, it falls back to a
 * self-composed pattern (still exercises the full graphical syscall path).
 *
 * Slice 7.4b: when CapyCodecs is ALSO present, the embedded page carries an
 * <img> and a resolver decodes an embedded PNG IN RING-3 (via the CapyCodecs
 * core + the in-tree tinf inflater) into ARGB32, which the rasterizer blits at
 * the IMAGE node's box — proving inline image decode end-to-end in ring-3 (the
 * smoke fails closed if images_decoded < 1). */
#ifdef CAPYOS_HAVE_CAPYBROWSER_CORE
#include "browser_pipeline.h"
#include "browser_render_pixel.h"
#if defined(CAPYGFX_DESKTOP_INTERACTIVE) && defined(CAPYOS_HAVE_CAPYGFX_NET)
#include "browser_app.h"
#endif
#ifdef CAPYOS_HAVE_CAPYCODECS_IMAGE
#include "browser_image.h"
/* A real 2x2 RGB PNG (pixels red/green/blue/white) embedded so the resolver can
 * decode it IN RING-3 via the CapyCodecs core + the in-tree tinf inflater,
 * proving inline image decode end-to-end (bytes -> ARGB32 -> scaled blit). */
static const unsigned char g_logo_png[] = {
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00,
    0x0d, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00,
    0x00, 0x02, 0x08, 0x02, 0x00, 0x00, 0x00, 0xfd, 0xd4, 0x9a, 0x73,
    0x00, 0x00, 0x00, 0x12, 0x49, 0x44, 0x41, 0x54, 0x78, 0xda, 0x63,
    0xf8, 0xcf, 0xc0, 0xc0, 0x00, 0xc2, 0x0c, 0xff, 0x81, 0x00, 0x00,
    0x1f, 0xee, 0x05, 0xfb, 0xf1, 0xab, 0xba, 0x77, 0x00, 0x00, 0x00,
    0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82};
/* Image resolver: decode the embedded PNG (ignoring the src) and hand back its
 * ARGB32 pixels for the rasterizer to blit (scaled) at the IMAGE node's box. */
static int cb_resolve_image(void *ctx, const char *src, size_t src_len,
                            const uint32_t **px, uint32_t *w, uint32_t *h) {
  struct capyos_image img;
  (void)ctx;
  (void)src;
  (void)src_len;
  if (capyos_image_decode(g_logo_png, sizeof(g_logo_png), &img) != 0) return 0;
  *px = img.pixels;
  *w = img.width;
  *h = img.height;
  return 1;
}
#endif /* CAPYOS_HAVE_CAPYCODECS_IMAGE */
/* Etapa 7 / Slice 7.5 (alpha.303): OPT-IN sub-resource-over-the-network smoke.
 * OFF by default (a new, separate compile define -- CAPYGFX_NET_IMAGE_SMOKE --
 * never implied by CAPYOS_HAVE_CAPYGFX_NET alone), so the proven alpha.294
 * embedded-image smoke (CAPYOS_GFX_SMOKE, no networking) is byte-for-byte
 * unchanged unless a NEW dedicated smoke target opts in. When active, the
 * resolver fetches the <img> src for real over the network through a
 * persistent browser_fetch_ctx, gated by the mixed-content policy
 * (browser_fetch_subresource_allowed) exactly like a real page load would be,
 * then decodes the fetched bytes with the SAME CapyCodecs adapter used for the
 * embedded image. Fails closed (returns 0, no fallback) on any blocked/failed
 * fetch/decode so the smoke's pass/fail genuinely reflects this path. */
#if defined(CAPYOS_HAVE_CAPYGFX_NET) && defined(CAPYGFX_NET_IMAGE_SMOKE)
#include "browser_fetch.h"
#ifndef CAPYGFX_IMAGE_URL
#define CAPYGFX_IMAGE_URL "http://10.0.2.2:18082/logo.png"
#endif
/* Bulk state in .bss: the fetch context holds the ~0.5 MiB cache, far too
 * large for the stack. Persistent across the (single) resolve call the smoke
 * makes, mirroring the multi-fetch runtime's own ownership convention. */
static struct browser_fetch_ctx g_net_ctx;
static struct http_response g_net_resp;

static int cb_resolve_image_net(void *ctx, const char *src, size_t src_len,
                                const uint32_t **px, uint32_t *w,
                                uint32_t *h) {
  struct capyos_image img;
  char url[BROWSER_FETCH_URL_MAX];
  size_t i;
  static int s_ctx_ready;
  (void)ctx;
  if (!s_ctx_ready) {
    browser_fetch_init(&g_net_ctx);
    s_ctx_ready = 1;
  }
  if (!src || src_len == 0u || src_len >= sizeof(url)) return 0;
  for (i = 0u; i < src_len; ++i) url[i] = src[i];
  url[src_len] = '\0';

  /* Mixed-content gate: this smoke's own page is served over plain HTTP (see
   * the hermetic QEMU endpoint), so page_secure=0 -- an http sub-resource on
   * an http page is same-scheme and allowed. The BLOCK path (http image on an
   * https page) is exhaustively host-tested in tests/net/test_browser_fetch.c
   * and needs no network to verify; this smoke's job is proving the ALLOW +
   * real-fetch + decode path end-to-end against a real server. */
  if (!browser_fetch_subresource_allowed(0, url)) return 0;

  if (browser_fetch_get(&g_net_ctx, url, &g_net_resp, 0) < 0) return 0;
  if (g_net_resp.status_code < 200 || g_net_resp.status_code >= 300) return 0;
  if (capyos_image_decode(g_net_resp.body, g_net_resp.body_len, &img) != 0)
    return 0;

  *px = img.pixels;
  *w = img.width;
  *h = img.height;
  return 1;
}
#endif /* CAPYOS_HAVE_CAPYGFX_NET && CAPYGFX_NET_IMAGE_SMOKE */
#if defined(CAPYOS_HAVE_CAPYGFX_NET) && defined(CAPYGFX_NET_IMAGE_SMOKE)
static const char g_html[] =
    "<html><body>"
    "<h1>CapyOS</h1>"
    "<p>Navegador grafico: pipeline HTML para pixels (imagem pela rede).</p>"
    "<img src=\"" CAPYGFX_IMAGE_URL "\">"
    "<p>Veja <a href=\"sobre.html\">sobre</a>.</p>"
    "</body></html>";
#else
static const char g_html[] =
    "<html><body>"
    "<h1>CapyOS</h1>"
    "<p>Navegador grafico: pipeline HTML para pixels.</p>"
    "<img src=\"logo.png\">"
    "<p>Veja <a href=\"sobre.html\">sobre</a>.</p>"
    "</body></html>";
#endif
#endif

#ifdef CAPYGFX_DESKTOP_INTERACTIVE
#define CAPYGFX_W 860u
#define CAPYGFX_H 580u
#define CAPYGFX_FB_MAX_W 1920u
#define CAPYGFX_FB_MAX_H 1080u
#define CAPYGFX_WIN_TITLE "Navegador Capy"
#else
#define CAPYGFX_W 320u
#define CAPYGFX_H 240u
#define CAPYGFX_FB_MAX_W CAPYGFX_W
#define CAPYGFX_FB_MAX_H CAPYGFX_H
#define CAPYGFX_WIN_TITLE "CapyBrowser Static"
#endif

/* Etapa 7 / Slice 7.5 (alpha.304): OPT-IN interactive-desktop-launch mode. OFF
 * by default (never implied by CAPYOS_HAVE_CAPYGFX_NET or any other existing
 * define), so every proven boot-smoke behavior (alpha.290/292/294/303: single
 * poll then exit) stays byte-for-byte unchanged. When active (built for
 * kernel_spawn_capygfx_desktop, i.e. launched from a running desktop session
 * instead of a boot-exclusive smoke), the app stays open, cooperatively
 * yielding between polls, until it observes a WINDOW_CLOSE event (the
 * title-bar X -- a compositor lifecycle event already pushed to
 * gui_event_poll in production, see src/gui/core/compositor.c). A finite
 * iteration cap is opt-in for smokes/fault injection; production stays open
 * until CLOSE. */
#ifdef CAPYGFX_DESKTOP_INTERACTIVE
#ifndef CAPYGFX_DESKTOP_POLL_MAX_ITERS
/* Production windows have no artificial lifetime. Smokes/fault-injection
 * builds can override this with a finite iteration budget to prove that the
 * fail-safe path itself works without making a healthy Browser close after a
 * fixed number of minutes. */
#define CAPYGFX_DESKTOP_POLL_MAX_ITERS 0u
#endif
#ifndef CAPYGFX_DESKTOP_POLL_SLEEP_TICKS
#define CAPYGFX_DESKTOP_POLL_SLEEP_TICKS 5u
#endif

static int capygfx_poll_budget_remaining(unsigned int iterations) {
#if CAPYGFX_DESKTOP_POLL_MAX_ITERS > 0u
  return iterations < CAPYGFX_DESKTOP_POLL_MAX_ITERS;
#else
  (void)iterations;
  return 1;
#endif
}
#endif

/* Composition buffer in .bss (zeroed by the loader): the app owns these pixels
 * and hands them to the kernel via a bounds-checked blit. */
/* Production keeps enough retained pixel storage for resize/maximize on the
 * supported desktop resolutions.  BSS does not inflate the embedded ELF file;
 * it is committed only in the browser process address space. */
static unsigned int g_fb[CAPYGFX_FB_MAX_W * CAPYGFX_FB_MAX_H];

static unsigned long cb_strlen(const char *s) {
  unsigned long n = 0ul;
  while (s[n]) n++;
  return n;
}
static void cb_print(const char *s) { capy_write(1, s, cb_strlen(s)); }
static void cb_error(const char *s) { capy_write(2, s, cb_strlen(s)); }

static void fail(const char *why) {
  cb_print("capygfx: FAIL ");
  cb_print(why);
  cb_print("\n");
  capy_exit(1);
}

#ifndef CAPYOS_HAVE_CAPYBROWSER_CORE
/* Paint a deterministic, recognizable image into the app's own buffer: a
 * vertical gradient with an accent header band and a centered solid block.
 * Fallback when the CapyBrowser core is absent (no real page to render). */
static void compose(void) {
  unsigned int x, y;
  for (y = 0u; y < CAPYGFX_H; ++y) {
    unsigned int g = (y * 255u) / (CAPYGFX_H - 1u);
    unsigned int row = 0xFF000000u | (g << 8) | (0x40u + (g >> 2)); /* teal-ish */
    for (x = 0u; x < CAPYGFX_W; ++x) {
      unsigned int px = row;
      if (y < 24u) px = 0xFF1A4FD0u;                 /* header band (blue) */
      else if (x >= 120u && x < 200u && y >= 100u && y < 140u)
        px = 0xFFF5C542u;                            /* center block (amber) */
      g_fb[y * CAPYGFX_W + x] = px;
    }
  }
}
#endif /* !CAPYOS_HAVE_CAPYBROWSER_CORE */

#ifdef CAPYGFX_DESKTOP_LOAD_SMOKE
static int load_smoke_child(void) {
  /* The VM gate checks that CoW writes and a demand-paged stack survive
   * migration from the faulting AP back to the BSP page-fault handler. */
  volatile uint8_t stack_pages[80u * 1024u];
  uint32_t val = 1u;
  const unsigned samples = sizeof(stack_pages) / 4096u;
  for (unsigned i = 0; i < samples; ++i) stack_pages[i * 4096u] = (uint8_t)(i + 1);
  for (unsigned cycle = 0; cycle < 30; ++cycle) {
    for (unsigned i = 0; i < 2000000u; ++i) {
      val = val * 1664525u + stack_pages[(i % samples) * 4096u];
    }
    capy_yield();
  }
  for (unsigned i = 0; i < samples; ++i) {
    if (stack_pages[i * 4096u] != i + 1u) return 1;
  }
  return val == 1u;
}

static int workers[3];

static int load_smoke_start_workers(void) {
  for (unsigned i = 0; i < 3; ++i) {
    workers[i] = capy_fork();
    if (workers[i] == 0) capy_exit(load_smoke_child());
    if (workers[i] < 0) return -1;
  }
  return 0;
}
void capygfx_load_smoke_join_workers(void) {
  for (unsigned i = 0; i < 3; ++i) {
    int status = -1;
    if (capy_wait((unsigned)workers[i], &status) != workers[i] || status != 0)
      fail("SMP user worker status");
  }
  cb_print("[desktop-load] Ring-3 workers completed\n");
}
#endif

int main(int rank) {
  int win;
  struct capy_gfx_event ev;
#ifdef CAPYOS_HAVE_CAPYBROWSER_CORE
  /* alpha.311: hoisted out of the render block so the interactive loop can
   * re-rasterize the SAME retained display list at a new scroll offset. */
  const struct capy_dl *dl = 0;
  struct capyos_browser_pixel_opts o;
#ifdef CAPYGFX_DESKTOP_INTERACTIVE
  int32_t scroll_y = 0;
  int32_t max_scroll_y = 0;
#endif
#endif
  (void)rank;

#ifdef CAPYGFX_DESKTOP_LOAD_SMOKE
  if (load_smoke_start_workers() != 0) fail("start load workers");
#endif

  win = capy_window_create(CAPYGFX_WIN_TITLE, CAPYGFX_W, CAPYGFX_H);
  if (win <= 0) fail("window_create");

#if defined(CAPYGFX_DESKTOP_INTERACTIVE) && \
    defined(CAPYOS_HAVE_CAPYBROWSER_CORE) && defined(CAPYOS_HAVE_CAPYGFX_NET)
  if (capygfx_browser_run(win, g_fb, CAPYGFX_W, CAPYGFX_H) != 0)
  {
    /* A transient fetch/render/input error must not look like the user closed
     * the Browser.  Keep the already-created window alive; relaunch/focus and
     * the toolbar remain available instead of process teardown making the app
     * disappear.  Only an explicit compositor CLOSE ends the process. */
    cb_error("[capybrowser] runtime degradado; verificando janela\n");
    for (;;) {
      struct capy_gfx_event recover_ev;
      int recover_poll = capy_window_poll_event((int)win, &recover_ev);
      if (recover_poll > 0 && recover_ev.kind == CAPY_GFX_EV_CLOSE) break;
      if (recover_poll < 0) {
        cb_error("[capybrowser] janela perdida; encerrando processo com log\n");
        break;
      }
      capy_sleep(CAPYGFX_DESKTOP_POLL_SLEEP_TICKS);
    }
  }
  cb_print("capygfx: browser window closed\n");
  capy_exit(0);
  return 0;
#endif

  /* Clear to a dark background first (exercises SYS_SURFACE_FILL), then a small
   * accent rect (a second fill). */
  if (capy_surface_fill((int)win, 0u, 0u, CAPYGFX_W, CAPYGFX_H, 0xFF101820u) != 0)
    fail("surface_fill bg");
  if (capy_surface_fill((int)win, 0u, 0u, CAPYGFX_W, 4u, 0xFF1A4FD0u) != 0)
    fail("surface_fill bar");

  /* Compose into our own buffer: a real HTML page via the pipeline when the
   * CapyBrowser core is present, else a self-composed pattern. Then blit it in
   * (exercises SYS_SURFACE_BLIT). */
#ifdef CAPYOS_HAVE_CAPYBROWSER_CORE
  {
    struct capyos_browser_pipeline_stats ps;
    struct capyos_browser_pixel_stats rs;
    /* Drive HTML+CSS through the five decoupled core stages -> display list. */
    dl = capyos_browser_build_display_list(g_html, cb_strlen(g_html), "", 0u,
                                           "https://capy.example/",
                                           (long)(CAPYGFX_W / 8u), &ps);
    if (dl == 0) fail("pipeline");
    /* Rasterize the real display list into our buffer (cell 8x16). */
    o.cell_w = 8u;
    o.cell_h = 16u;
    o.bg = 0xFFFFFFFFu;
    o.fg = 0xFF111111u;
    o.link = 0xFF1A4FD0u;
    o.resolve_image = 0;
    o.image_ctx = 0;
    o.resolve_video = 0;
    o.video_ctx = 0;
#ifdef CAPYOS_HAVE_CAPYCODECS_IMAGE
    o.resolve_image = cb_resolve_image; /* decode the embedded image in ring-3 */
#endif
#if defined(CAPYOS_HAVE_CAPYGFX_NET) && defined(CAPYGFX_NET_IMAGE_SMOKE)
    o.resolve_image = cb_resolve_image_net; /* fetch the image over the network */
#endif
    if (capyos_browser_render_pixels(dl, g_fb, CAPYGFX_W, CAPYGFX_H, &o, &rs) != 0)
      fail("rasterize");
#ifdef CAPYOS_HAVE_CAPYCODECS_IMAGE
    /* Prove the inline image actually decoded + drew in ring-3 (not placeholder). */
    if (rs.images_decoded < 1u) fail("image decode (ring-3)");
#endif
#ifdef CAPYGFX_DESKTOP_INTERACTIVE
    /* alpha.311: max vertical scroll so the whole page is reachable in the
     * 240px window (content_height is in layout cells). */
    max_scroll_y = (int32_t)((int64_t)dl->content_height * (int64_t)o.cell_h) -
                   (int32_t)CAPYGFX_H;
    if (max_scroll_y < 0) max_scroll_y = 0;
#endif
  }
#else
  compose();
#endif
  if (capy_surface_blit((int)win, g_fb, CAPYGFX_W, CAPYGFX_H, 0u, 0u) != 0)
    fail("surface_blit");

  /* Present (SYS_WINDOW_PRESENT) and poll input once, non-blocking
   * (SYS_WINDOW_POLL_EVENT: 0 = no event pending is the expected smoke path). */
  if (capy_window_present((int)win) != 0) fail("window_present");
  if (capy_window_poll_event((int)win, &ev) < 0) fail("window_poll_event");

#ifdef CAPYGFX_DESKTOP_INTERACTIVE
  /* alpha.311: interactive session. Each pass DRAINS ALL pending events (so the
   * title-bar X close is acted on promptly and scroll feels responsive), reacts
   * to the mouse wheel by scrolling + re-rasterizing the retained display list,
   * and exits on CAPY_GFX_EV_CLOSE or a poll error (the kernel also reports
   * CLOSE once the compositor window is gone). Cooperatively yields + sleeps
   * between passes; the kernel degrades the sleep to a plain yield when no timer
   * tick can wake it (scheduler_sleep_current), so this never wedges -- which is
   * exactly what previously left this loop sleeping forever without ever seeing
   * the close. */
  {
    int running = 1;
    unsigned int poll_iters = 0u;
    while (running && capygfx_poll_budget_remaining(poll_iters)) {
      struct capy_gfx_event pev;
      int pr;
      int need_redraw = 0;
      poll_iters++;
      while ((pr = capy_window_poll_event((int)win, &pev)) > 0) {
        if (pev.kind == CAPY_GFX_EV_CLOSE) {
          running = 0;
          break;
        }
#ifdef CAPYOS_HAVE_CAPYBROWSER_CORE
        if (pev.kind == CAPY_GFX_EV_SCROLL) {
          /* Wheel delta in lines; 3 cells per notch. Clamp to the page. */
          scroll_y -= pev.dy * ((int32_t)o.cell_h * 3);
          if (scroll_y < 0) scroll_y = 0;
          if (scroll_y > max_scroll_y) scroll_y = max_scroll_y;
          need_redraw = 1;
        }
#endif
      }
      if (pr < 0) break; /* window/handle gone or error -> exit */
#ifdef CAPYOS_HAVE_CAPYBROWSER_CORE
      if (need_redraw) {
        struct capyos_browser_pixel_stats rs2;
        if (capyos_browser_render_pixels_scrolled(dl, g_fb, CAPYGFX_W, CAPYGFX_H,
                                                  &o, 0, scroll_y, &rs2) == 0) {
          capy_surface_blit((int)win, g_fb, CAPYGFX_W, CAPYGFX_H, 0u, 0u);
          capy_window_present((int)win);
        }
      }
#else
      (void)need_redraw;
#endif
      if (!running) break;
      /* SYS_SLEEP already performs the scheduling handoff. When the platform
       * has no wake-capable tick it degrades to one cooperative yield; issuing
       * an explicit yield immediately before it doubled the zero-tick spin and
       * starved the desktop twice as fast. Fault-injection/smoke builds may
       * configure the iteration budget above as an additional liveness fuse. */
      capy_sleep(CAPYGFX_DESKTOP_POLL_SLEEP_TICKS);
    }
#if CAPYGFX_DESKTOP_POLL_MAX_ITERS > 0u
    if (running)
      cb_print("capygfx: poll fail-safe reached; exiting cleanly\n");
#endif
  }
  cb_print("capygfx: window closed\n");
#else
  cb_print("capygfx: window+fill+blit+present+poll ok\n");
#endif
  /* Exit 0; the kernel latches the COM1 marker and the teardown observer
   * destroys the owned window. */
  capy_exit(0);
  return 0;
}

#include "gui/taskbar.h"
#include "gui/font.h"
#include "gui/compositor.h"
#include "gui/capyui_display_adapter.h"
#include "capy_display_list.h"
#include "util/kstring.h"
#include <stdio.h>
#include <string.h>

static int checks = 0, failures = 0;
#define CHECK(x) do { ++checks; if (!(x)) { \
  printf("[taskbar-bat] FAIL line %d: %s\n", __LINE__, #x); ++failures; \
} } while (0)

static uint32_t g_pixels[1024 * TASKBAR_HEIGHT];
static struct gui_window g_win;
static struct gui_rect g_invalidated[16];
static size_t g_inv_count = 0u;
static int g_dl_replayed = 0;
static int g_dl_avail = 1;
static struct capy_display_list g_last_dl;

static const struct gui_theme_palette g_theme = {
    .wallpaper = 0x00101820,
    .window_bg = 0x00202830,
    .window_border = 0x00405060,
    .title_active = 0x00304050,
    .title_inactive = 0x00203040,
    .text = 0x00FFFFFF,
    .text_muted = 0x008899AA,
    .accent = 0x002288EE,
    .accent_alt = 0x00185599,
    .accent_text = 0x00FFFFFF,
    .taskbar_bg = 0x00182028,
    .taskbar_fg = 0x00FFFFFF,
    .taskbar_highlight = 0x00304050,
    .terminal_bg = 0x00000000,
    .terminal_fg = 0x00FFFFFF,
    .ui_scale = 1,
};

static const struct font g_font = {NULL, 8u, 16u, 32u, 127u, 16u};

/* Stubs required by taskbar.c + taskbar_display_list.c */
const struct gui_theme_palette *compositor_theme(void) { return &g_theme; }
uint8_t compositor_ui_scale(void) { return 1u; }
const struct font *font_default(void) { return &g_font; }
uint32_t font_string_width(const struct font *f, const char *text) {
  return (f && text) ? (uint32_t)strlen(text) * f->glyph_width : 0u;
}
void font_draw_string(struct gui_surface *surface, const struct font *f,
                      int32_t x, int32_t y, const char *text, uint32_t color) {
  if (!surface || !f || !text || y < 0 || (uint32_t)y >= surface->height) return;
  for (size_t i = 0u; text[i]; ++i) {
    int32_t px = x + (int32_t)(i * f->glyph_width);
    if (px >= 0 && (uint32_t)px < surface->width) {
      surface->pixels[(uint32_t)y * (surface->pitch / 4u) + (uint32_t)px] = color;
    }
  }
}
struct gui_window *compositor_create_window(const char *title, int32_t x, int32_t y,
                                            uint32_t w, uint32_t h) {
  (void)title;
  memset(&g_win, 0, sizeof(g_win));
  g_win.id = 1u;
  g_win.frame = (struct gui_rect){x, y, w, h};
  g_win.surface.pixels = g_pixels;
  g_win.surface.width = w;
  g_win.surface.height = h;
  g_win.surface.pitch = w * 4u;
  return &g_win;
}
void compositor_show_window(uint32_t id) { (void)id; }
void compositor_focus_window(uint32_t id) { (void)id; }
int compositor_window_exists(uint32_t id) { return id == 1u; }
void compositor_invalidate(uint32_t id) { (void)id; }
void compositor_invalidate_rect(uint32_t id, struct gui_rect *rect) {
  (void)id;
  if (rect && g_inv_count < 16u) g_invalidated[g_inv_count++] = *rect;
}
void taskbar_menu_popup_position(struct taskbar *tb, uint32_t pw, uint32_t ph,
                                 int32_t *ox, int32_t *oy) {
  (void)tb; (void)pw; (void)ph; *ox = 0; *oy = 0;
}
void taskbar_refresh_menu_popup(struct taskbar *tb) { (void)tb; }
void taskbar_hide_recent_popup(struct taskbar *tb) { (void)tb; }
void taskbar_refresh_recent_popup(struct taskbar *tb) { (void)tb; }
void taskbar_note_recent(struct taskbar *tb, struct taskbar_menu_entry *e) {
  (void)tb; (void)e;
}
void taskbar_toggle_menu(struct taskbar *tb) { (void)tb; }
int capyui_display_adapter_available(void) { return g_dl_avail; }
int capyui_display_adapter_render_producer_window(
    struct gui_window *window,
    const struct capy_display_list *prev,
    struct capy_display_list *next,
    capyui_display_adapter_emit_fn emit,
    void *producer,
    struct capyui_display_adapter_stats *stats) {
  (void)window; (void)prev;
  if (stats) memset(stats, 0, sizeof(*stats));
  if (!g_dl_avail) return CAPYUI_DISPLAY_ADAPTER_ERR_UNAVAILABLE;
  if (!emit || !next) return -1;
  int rc = emit(producer, next);
  if (rc == 0) {
    g_dl_replayed++;
    g_last_dl = *next;
  }
  return rc;
}
void kstrcpy(char *dst, size_t dst_size, const char *src) {
  if (!dst || !dst_size) return;
  size_t i = 0u;
  while (src && src[i] && i + 1u < dst_size) { dst[i] = src[i]; ++i; }
  dst[i] = '\0';
}
void kmemzero(void *dst, size_t len) {
  if (dst && len) memset(dst, 0, len);
}

int main(void) {
  struct taskbar tb;
  taskbar_init(&tb, 1024u, 768u);
  CHECK(tb.window != NULL);

  /* 1. Net-only tray preserves existing behavior and produces a clean damage rect */
  g_inv_count = 0u;
  CHECK(taskbar_update_tray(&tb, "net-on") == 1);
  CHECK(g_inv_count == 1u);
  uint32_t net_only_width = g_invalidated[0].width;
  CHECK(taskbar_update_tray(&tb, "net-on") == 0);

  /* 2. Adding battery badge expands tray span and emits both direct & display-list pills */
  g_inv_count = 0u;
  CHECK(taskbar_update_tray(&tb, "net-on|bat:85%") == 1);
  CHECK(g_inv_count == 1u);
  CHECK(g_invalidated[0].width > net_only_width);

  /* 3. Live battery level change invalidates tray and returns 1 */
  g_inv_count = 0u;
  CHECK(taskbar_update_tray(&tb, "net-on|bat:84%") == 1);
  CHECK(g_inv_count == 1u);
  CHECK(taskbar_update_tray(&tb, "net-on|bat:84%") == 0);

  /* 4. Paint taskbar (exercises display-list path) and verify commands emitted */
  g_dl_replayed = 0;
  taskbar_paint(&tb);
  CHECK(g_dl_replayed == 1 && g_last_dl.count > 10u);

  /* 5. Verify display-list emits critical red rect + direct fallback surface path draws red */
  CHECK(taskbar_update_tray(&tb, "net-off|bat:8%!") == 1);
  taskbar_paint(&tb);
  int dl_saw_red = 0;
  for (uint32_t i = 0u; i < g_last_dl.count; ++i) {
    if (g_last_dl.cmds[i].color == 0x00CC3333u) { dl_saw_red = 1; break; }
  }
  CHECK(dl_saw_red == 1);

  g_dl_avail = 0;
  memset(g_pixels, 0, sizeof(g_pixels));
  taskbar_paint(&tb);
  int saw_critical_red = 0;
  for (size_t i = 0u; i < 1024u * TASKBAR_HEIGHT; ++i) {
    if (g_pixels[i] == 0x00CC3333u) { saw_critical_red = 1; break; }
  }
  CHECK(saw_critical_red == 1);
  g_dl_avail = 1;

  /* 6. Removing battery shrinks tray back cleanly */
  g_inv_count = 0u;
  CHECK(taskbar_update_tray(&tb, "net-on") == 1);
  CHECK(g_inv_count == 1u);

  printf("[taskbar-bat] %d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}

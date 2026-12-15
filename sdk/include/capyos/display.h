#ifndef CAPYOS_SDK_DISPLAY_H
#define CAPYOS_SDK_DISPLAY_H

#include <stddef.h>
#include <stdint.h>

#ifndef KERNEL_SYSCALL_GFX_ABI_H
#define CAPY_GFX_MAX_DIM 32768u
#define CAPY_GFX_BLIT_MAX_PIXELS (16u * 1024u * 1024u)

enum capy_gfx_event_kind {
  CAPY_GFX_EV_NONE = 0,
  CAPY_GFX_EV_KEY_DOWN = 1,
  CAPY_GFX_EV_KEY_UP = 2,
  CAPY_GFX_EV_MOUSE_MOVE = 3,
  CAPY_GFX_EV_MOUSE_DOWN = 4,
  CAPY_GFX_EV_MOUSE_UP = 5,
  CAPY_GFX_EV_SCROLL = 6,
  CAPY_GFX_EV_CLOSE = 7,
  CAPY_GFX_EV_RESIZE = 8
};

struct capy_gfx_event {
  uint32_t kind;
  uint32_t code;
  int32_t x;
  int32_t y;
  int32_t dx;
  int32_t dy;
  uint32_t mods;
  uint32_t reserved;
};
#endif /* KERNEL_SYSCALL_GFX_ABI_H */

struct capyos_surface {
  uint32_t *pixels;
  uint32_t width;
  uint32_t height;
};

#ifdef __cplusplus
extern "C" {
#endif

int capy_window_create(const char *title, unsigned int w, unsigned int h);
int capy_surface_fill(int handle, unsigned int x, unsigned int y,
                      unsigned int w, unsigned int h, unsigned int argb);
int capy_surface_blit(int handle, const unsigned int *src, unsigned int sw,
                      unsigned int sh, unsigned int dx, unsigned int dy);
int capy_window_poll_event(int handle, struct capy_gfx_event *out);
int capy_window_present(int handle);
int capy_window_destroy(int handle);

void capyos_surface_clear(struct capyos_surface *s, uint32_t argb);
void capyos_surface_fill_rect(struct capyos_surface *s, int32_t x, int32_t y,
                              int32_t w, int32_t h, uint32_t argb);
void capyos_surface_blend_rect(struct capyos_surface *s, int32_t x, int32_t y,
                               int32_t w, int32_t h, uint32_t argb,
                               uint8_t alpha);
void capyos_surface_draw_rounded_rect(struct capyos_surface *s, int32_t x,
                                      int32_t y, int32_t w, int32_t h,
                                      int32_t radius, uint32_t argb,
                                      uint8_t alpha);
void capyos_surface_draw_text_8x8(struct capyos_surface *s, int32_t x,
                                  int32_t y, const char *text, uint32_t argb);

#ifdef __cplusplus
}
#endif

#endif /* CAPYOS_SDK_DISPLAY_H */

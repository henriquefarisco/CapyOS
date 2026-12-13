#include "internal/compositor_internal.h"
#ifdef CAPYOS_DESKTOP_LOAD_SMOKE
#include "kernel/scheduler_work.h"
#endif

/* Etapa F4 cursors (2026-05-03): tabela de bitmasks 16x16 por kind.
 * Cada cursor tem contorno e preenchimento separados, inspirado no
 * tema X.Org Whiteglass, para ficar legivel sobre fundos claros e escuros.
 *
 * Layout dos bitmaps (1 = pixel; bit mais significativo no col 0):
 *   ARROW  : seta padrao
 *   TEXT   : I-beam (linhas verticais + topo/base)
 *   RES H  : <-> setas horizontais
 *   RES V  : ^v setas verticais
 *   RES_DG : diagonal (top-left <-> bottom-right)
 *   LOAD   : ampulheta minimalista */
struct cursor_mask {
  uint16_t outline[COMP_CURSOR_HEIGHT];
  uint16_t fill[COMP_CURSOR_HEIGHT];
};

static const struct cursor_mask k_cursor_masks[COMP_CURSOR_KIND_COUNT] = {
  /* ARROW */ {
    {
      0x8000, 0xC000, 0xE000, 0xF000, 0xF800, 0xFC00, 0xFE00, 0xFF00,
      0xFFC0, 0xFEE0, 0xF860, 0xD830, 0x8C30, 0x0630, 0x0630, 0x0000
    },
    {
      0x0000, 0x4000, 0x6000, 0x7000, 0x7800, 0x7C00, 0x7E00, 0x7C00,
      0x7800, 0x6800, 0x0800, 0x0C00, 0x0400, 0x0000, 0x0000, 0x0000
    }
  },
  /* TEXT (I-beam) */ {
    {
      0x3FFC, 0x0660, 0x0660, 0x0660, 0x0660, 0x0660, 0x0660, 0x0660,
      0x0660, 0x0660, 0x0660, 0x0660, 0x0660, 0x0660, 0x3FFC, 0x0000
    },
    {
      0x1FF8, 0x0240, 0x0240, 0x0240, 0x0240, 0x0240, 0x0240, 0x0240,
      0x0240, 0x0240, 0x0240, 0x0240, 0x0240, 0x0240, 0x1FF8, 0x0000
    }
  },
  /* RESIZE_H (<->) */ {
    {
      0x0000, 0x0000, 0x0000, 0x0810, 0x1818, 0x381C, 0x7FFE, 0xFFFF,
      0x7FFE, 0x381C, 0x1818, 0x0810, 0x0000, 0x0000, 0x0000, 0x0000
    },
    {
      0x0000, 0x0000, 0x0000, 0x0000, 0x0810, 0x1818, 0x3FFC, 0x7FFE,
      0x3FFC, 0x1818, 0x0810, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000
    }
  },
  /* RESIZE_V (^v) */ {
    {
      0x0180, 0x03C0, 0x07E0, 0x0FF0, 0x0180, 0x0180, 0x0180, 0x0180,
      0x0180, 0x0180, 0x0180, 0x0180, 0x0FF0, 0x07E0, 0x03C0, 0x0180
    },
    {
      0x0000, 0x0180, 0x03C0, 0x07E0, 0x0000, 0x0180, 0x0180, 0x0180,
      0x0180, 0x0180, 0x0180, 0x0000, 0x07E0, 0x03C0, 0x0180, 0x0000
    }
  },
  /* RESIZE_DIAG (\) */ {
    {
      0xE000, 0xF000, 0xF800, 0x3C00, 0x1E00, 0x0F00, 0x0780, 0x03C0,
      0x01E0, 0x00F0, 0x0078, 0x003C, 0x001F, 0x000F, 0x0007, 0x0000
    },
    {
      0x4000, 0x6000, 0x7000, 0x1800, 0x0C00, 0x0600, 0x0300, 0x0180,
      0x00C0, 0x0060, 0x0030, 0x0018, 0x000E, 0x0006, 0x0002, 0x0000
    }
  },
  /* LOADING (ampulheta) */ {
    {
      0x7FFE, 0x7FFE, 0x300C, 0x1818, 0x0C30, 0x0660, 0x03C0, 0x0180,
      0x0180, 0x03C0, 0x0660, 0x0C30, 0x1818, 0x300C, 0x7FFE, 0x7FFE
    },
    {
      0x3FFC, 0x0000, 0x1008, 0x0810, 0x0420, 0x0240, 0x0180, 0x0000,
      0x0000, 0x0180, 0x0240, 0x0420, 0x0810, 0x1008, 0x0000, 0x3FFC
    }
  }
};

/* The saved pixels are from the displayed frame. Scene composition can
 * change the whole backbuffer without invalidating these pixels. */
static uint32_t under_cursor[COMP_CURSOR_HEIGHT][COMP_CURSOR_WIDTH];
static int cursor_drawn;
static int cursor_suspended;

void comp_cursor_erase(void) {
  if (!cursor_drawn) return;
  for (int row = 0; row < COMP_CURSOR_HEIGHT; ++row) {
    int64_t y = (int64_t)comp_cursor_y + row;
    if (y < 0 || y >= comp_height) continue;
    uint32_t *line = comp_fb + (size_t)y * (comp_pitch / 4u);
    for (int col = 0; col < COMP_CURSOR_WIDTH; ++col) {
      int64_t x = (int64_t)comp_cursor_x + col;
      if (x >= 0 && x < comp_width) line[x] = under_cursor[row][col];
    }
  }
  cursor_drawn = 0;
}

void comp_cursor_draw(void) {
  if (!comp_cursor_valid || cursor_drawn) return;
  const struct cursor_mask *mask = &k_cursor_masks[comp_cursor_kind_active];
  for (int row = 0; row < COMP_CURSOR_HEIGHT; ++row) {
    int64_t y = (int64_t)comp_cursor_y + row;
    if (y < 0 || y >= comp_height) continue;
    uint32_t *line = comp_fb + (size_t)y * (comp_pitch / 4u);
    for (int col = 0; col < COMP_CURSOR_WIDTH; ++col) {
      int64_t x = (int64_t)comp_cursor_x + col;
      if (x < 0 || x >= comp_width) continue;
      under_cursor[row][col] = line[x];
      uint16_t bit = (uint16_t)(0x8000u >> col);
      if (mask->outline[row] & bit) line[x] = 0x000000u;
      if (mask->fill[row] & bit) line[x] = 0x00FFFFFFu;
    }
  }
  comp_cursor_kind_rendered = comp_cursor_kind_active;
  cursor_drawn = 1;
}

void comp_cursor_suspend(void) {
  comp_cursor_erase();
  cursor_suspended = 1;
}

void comp_cursor_resume(void) {
  comp_cursor_draw();
  cursor_suspended = 0;
}

void comp_cursor_reset(void) {
  cursor_drawn = 0;
  cursor_suspended = 0;
  comp_cursor_valid = 0;
}

int compositor_cursor_needs_render(int32_t x, int32_t y) {
  return !cursor_drawn || comp_cursor_kind_rendered != comp_cursor_kind_active ||
         comp_cursor_x != x || comp_cursor_y != y;
}

void compositor_render_cursor(int32_t x, int32_t y) {
  if (!comp_fb || cursor_suspended || !compositor_cursor_needs_render(x, y))
    return;
  comp_cursor_erase();
  comp_cursor_x = x;
  comp_cursor_y = y;
  comp_cursor_valid = 1;
  comp_cursor_draw();
  comp_record_present_tick();
#ifdef CAPYOS_DESKTOP_LOAD_SMOKE
  scheduler_work_smoke_desktop_cursor(x, y);
#endif
}

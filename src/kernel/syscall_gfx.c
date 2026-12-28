/*
 * src/kernel/syscall_gfx.c — Etapa 7 / Slice 7.2 graphical surface syscalls.
 *
 * Wires SYS_WINDOW_CREATE (45) .. SYS_WINDOW_DESTROY (50). Mirrors the
 * structure of syscall_net.c: the handlers own all policy (ownership, bounds,
 * fail-closed validation, user-pointer copies) and defer the actual surface
 * work to an injectable `struct syscall_gfx_ops` backend. Production installs a
 * compositor-backed backend (syscall_gfx_init.c); host tests install a fake
 * in-RAM surface (tests/kernel/test_syscall_gfx.c) so this whole file is
 * testable without the compositor.
 *
 * ISOLATION (Option A): a ring-3 app refers to its window only by an opaque
 * small-integer HANDLE. The handle table below maps handle -> {owner pid,
 * backend window id}. Every handler resolves process_current()->pid and rejects
 * a handle owned by a different process, so an app can neither draw into,
 * present, nor destroy a window it does not own, and it never receives a
 * pointer into a kernel surface. Per-call argument validation guarantees no
 * integer overflow or oversized copy can reach the backend.
 *
 * The kernel runs on the caller's CR3 at syscall time, so user pointers (title,
 * blit source, event-out) are dereferenced directly while bounded -- the same
 * model syscall_net.c uses for sockaddr copies.
 */

#include "kernel/syscall_gfx.h"
#include "kernel/syscall.h"
#include "kernel/container.h"
#include "kernel/process.h"
#include "memory/vmm.h"

#include <stddef.h>
#include <stdint.h>

/* System-wide window budget. Matches the compositor's COMPOSITOR_MAX_WINDOWS so
 * the handle table can never describe more windows than the backend supports;
 * kept as a local define to avoid pulling the compositor header into the
 * host-testable handler TU. */
#define GFX_MAX_HANDLES 32u
#define GFX_USER_TOP_LIMIT 0x0000800000000000ULL

static int gfx_user_ptr_ok(uint64_t addr, uint64_t bytes) {
  if (addr == 0u || addr >= GFX_USER_TOP_LIMIT) return 0;
  if (bytes > (GFX_USER_TOP_LIMIT - addr)) return 0;
  return 1;
}

struct gfx_handle {
  int in_use;
  uint32_t owner_pid;
  int32_t backend_id;
  uint32_t last_backend_w;
  uint32_t last_backend_h;
  struct capy_surface_slot surf;
};

static struct gfx_handle g_handles[GFX_MAX_HANDLES];
static const struct syscall_gfx_ops *g_ops;

static void gfx_surf_zero(struct capy_surface_slot *s) {
  s->width = 0u;
  s->height = 0u;
  s->stride = 0u;
  s->generation = 0u;
  s->state = CAPY_SURF_FREE;
  s->damage_x = 0u;
  s->damage_y = 0u;
  s->damage_w = 0u;
  s->damage_h = 0u;
  s->frames_presented = 0u;
}

static void gfx_clamp_damage(const struct capy_surface_slot *s,
                             uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                             uint32_t *ox, uint32_t *oy,
                             uint32_t *ow, uint32_t *oh) {
  if (x >= s->width || y >= s->height || w == 0u || h == 0u) {
    *ox = 0u; *oy = 0u; *ow = 0u; *oh = 0u;
    return;
  }
  *ox = x;
  *oy = y;
  *ow = (w > s->width - x) ? (s->width - x) : w;
  *oh = (h > s->height - y) ? (s->height - y) : h;
}

static void gfx_surf_mark_dirty(struct capy_surface_slot *s, int started,
                                uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
  uint32_t cx = 0u, cy = 0u, cw = 0u, ch = 0u;
  gfx_clamp_damage(s, x, y, w, h, &cx, &cy, &cw, &ch);
  if (started) {
    (void)capy_surf_commit_ready(s, cx, cy, cw, ch);
  } else if (cw > 0u && ch > 0u) {
    if (s->damage_w == 0u || s->damage_h == 0u) {
      s->damage_x = cx; s->damage_y = cy; s->damage_w = cw; s->damage_h = ch;
    } else {
      uint32_t x0 = s->damage_x < cx ? s->damage_x : cx;
      uint32_t y0 = s->damage_y < cy ? s->damage_y : cy;
      uint64_t x1a = (uint64_t)s->damage_x + (uint64_t)s->damage_w;
      uint64_t x1b = (uint64_t)cx + (uint64_t)cw;
      uint64_t y1a = (uint64_t)s->damage_y + (uint64_t)s->damage_h;
      uint64_t y1b = (uint64_t)cy + (uint64_t)ch;
      uint64_t x1 = x1a > x1b ? x1a : x1b;
      uint64_t y1 = y1a > y1b ? y1a : y1b;
      if (x1 > s->width) x1 = s->width;
      if (y1 > s->height) y1 = s->height;
      s->damage_x = x0; s->damage_y = y0;
      s->damage_w = (x1 > x0) ? (uint32_t)(x1 - x0) : 0u;
      s->damage_h = (y1 > y0) ? (uint32_t)(y1 - y0) : 0u;
    }
    s->generation++;
    if (s->generation == 0u) s->generation = 1u;
  }
}

static int gfx_surf_sync_dims(struct gfx_handle *h) {
  uint32_t bw = 0u, bh = 0u;
  if (!h || !g_ops || !g_ops->surface_info) return 0;
  if (g_ops->surface_info(h->backend_id, &bw, &bh) != 0) return -1;
  if (bw == 0u || bh == 0u || bw > CAPY_GFX_MAX_DIM || bh > CAPY_GFX_MAX_DIM)
    return -1;
  if (h->last_backend_w != 0u && h->last_backend_h != 0u &&
      (bw != h->last_backend_w || bh != h->last_backend_h)) {
    if (capy_surf_resize_reset(&h->surf, bw, bh, bw * 4u) != 0) return -1;
  }
  h->last_backend_w = bw;
  h->last_backend_h = bh;
  return 0;
}

/* ---- handle table helpers ------------------------------------------------ */

void syscall_gfx_reset(void) {
  size_t i;
  for (i = 0u; i < GFX_MAX_HANDLES; ++i) {
    g_handles[i].in_use = 0;
    g_handles[i].owner_pid = 0u;
    g_handles[i].backend_id = 0;
    g_handles[i].last_backend_w = 0u;
    g_handles[i].last_backend_h = 0u;
    gfx_surf_zero(&g_handles[i].surf);
  }
}

void syscall_gfx_install_ops(const struct syscall_gfx_ops *ops) {
  g_ops = ops;
  if (ops == NULL) {
    /* Dropping the backend: forget every handle so a fresh registration (or a
     * fresh test) starts from a known-empty state. The backend is being torn
     * down by the caller, so we deliberately do NOT call win_destroy here. */
    syscall_gfx_reset();
  }
}

const struct syscall_gfx_ops *syscall_gfx_get_ops(void) { return g_ops; }

/* Resolve a public handle to its table index, enforcing ownership by `pid`.
 * Returns the index on success, or -1 when the handle is out of range, free, or
 * owned by another process. */
static int gfx_resolve_owned(uint64_t handle, uint32_t pid) {
  uint64_t idx;
  if (handle < 1u || handle > GFX_MAX_HANDLES) return -1;
  idx = handle - 1u;
  if (!g_handles[idx].in_use) return -1;
  if (g_handles[idx].owner_pid != pid) return -1;
  return (int)idx;
}

/* Current process pid, or 0 when there is no process context (kernel thread).
 * pid 0 never owns a window, so a context-less caller fails every ownership
 * check fail-closed. */
static uint32_t gfx_owner_window_count(uint32_t pid) {
  uint32_t count = 0u;
  for (size_t i = 0u; i < GFX_MAX_HANDLES; ++i) {
    if (g_handles[i].in_use && g_handles[i].owner_pid == pid) count++;
  }
  return count;
}

static uint64_t gfx_tick_now(void) {
  extern uint64_t apic_timer_ticks(void);
  uint64_t t = apic_timer_ticks();
  uint64_t ct = container_current_tick();
  return ct > t ? ct : t;
}

static uint32_t gfx_current_pid(void) {
  struct process *proc = process_current();
  return proc ? proc->pid : 0u;
}

static void gfx_event_clear(struct capy_gfx_event *ev) {
  ev->kind = 0u;
  ev->code = 0u;
  ev->x = 0;
  ev->y = 0;
  ev->dx = 0;
  ev->dy = 0;
  ev->mods = 0u;
  ev->reserved = 0u;
}

/* Copy/sanitize a user title into a bounded kernel buffer. NUL-terminated;
 * control bytes are replaced so a hostile title cannot inject terminal escapes
 * into kernel logs / the title bar. A NULL user title yields an empty string
 * (the backend then picks its default). Validates non-NULL user pointers
 * byte-by-byte so unmapped/non-canonical pages fail closed without crossing
 * past the NUL terminator. */
static int gfx_copy_title(const struct process *proc, const char *user_title,
                          char *dst, size_t cap) {
  size_t i = 0u;
  if (cap == 0u) return -1;
  if (user_title != NULL) {
    uint64_t base = (uint64_t)(uintptr_t)user_title;
    for (i = 0u; i + 1u < cap; ++i) {
      uint64_t addr = base + (uint64_t)i;
      char c;
      if (!gfx_user_ptr_ok(addr, 1u)) {
        dst[0] = '\0';
        return -1;
      }
#ifndef UNIT_TEST
      if (!proc || !proc->address_space ||
          !vmm_user_range_accessible(proc->address_space, addr, 1u, 0)) {
        dst[0] = '\0';
        return -1;
      }
#else
      (void)proc;
#endif
      c = user_title[i];
      if (c == '\0') break;
      dst[i] = ((unsigned char)c < 0x20u || (unsigned char)c == 0x7Fu) ? '?' : c;
    }
  }
  dst[i] = '\0';
  return 0;
}

/* ---- handlers ------------------------------------------------------------ */

int64_t sys_window_create(struct syscall_frame *f) {
  const char *user_title = (const char *)f->rdi;
  uint32_t w = (uint32_t)f->rsi;
  uint32_t h = (uint32_t)f->rdx;
  uint32_t pid = gfx_current_pid();
  char title[64];
  size_t i;
  int32_t backend_id;

  if (pid == 0u) return -1;
  if (w == 0u || h == 0u || w > CAPY_GFX_MAX_DIM || h > CAPY_GFX_MAX_DIM)
    return -1;
  if (g_ops == NULL || g_ops->win_create == NULL) return -1;

  struct process *proc = process_current();
  uint32_t cid = proc ? proc->container_id : 0u;
  uint32_t owned = gfx_owner_window_count(pid);
  if (cid != 0u &&
      (!container_check_cap(cid, CONTAINER_CAP_GFX) ||
       !container_check_window_limit(cid, owned))) {
    return -1;
  }

  for (i = 0u; i < GFX_MAX_HANDLES; ++i) {
    if (!g_handles[i].in_use) break;
  }
  if (i == GFX_MAX_HANDLES) return -1; /* table full */

  if (gfx_copy_title(proc, user_title, title, sizeof(title)) != 0) return -1;
  backend_id = g_ops->win_create(title, w, h, pid);
  if (backend_id <= 0) return -1; /* backend refused; slot untouched */

  g_handles[i].in_use = 1;
  g_handles[i].owner_pid = pid;
  g_handles[i].backend_id = backend_id;
  g_handles[i].last_backend_w = 0u;
  g_handles[i].last_backend_h = 0u;
  if (g_ops->surface_info) {
    (void)g_ops->surface_info(backend_id, &g_handles[i].last_backend_w,
                              &g_handles[i].last_backend_h);
  }
  gfx_surf_zero(&g_handles[i].surf);
  (void)capy_surf_resize_reset(&g_handles[i].surf, w, h, w * 4u);
  container_set_window_count(pid, owned + 1u);
  container_record_heartbeat(pid, gfx_tick_now());
  return (int64_t)(i + 1u); /* public handle = index + 1 */
}

int64_t sys_surface_fill(struct syscall_frame *f) {
  uint64_t handle = f->rdi;
  uint32_t x = (uint32_t)f->rsi;
  uint32_t y = (uint32_t)f->rdx;
  uint32_t w = (uint32_t)f->r10;
  uint32_t hgt = (uint32_t)f->r8;
  uint32_t argb = (uint32_t)f->r9;
  uint32_t pid = gfx_current_pid();
  int idx;

  if (pid == 0u) return -1;
  idx = gfx_resolve_owned(handle, pid);
  if (idx < 0) return -1;
  /* Bound every coordinate so the backend's clip arithmetic stays well inside
   * 32-bit range; the backend still clips precisely against its surface. */
  if (x > CAPY_GFX_MAX_DIM || y > CAPY_GFX_MAX_DIM || w > CAPY_GFX_MAX_DIM ||
      hgt > CAPY_GFX_MAX_DIM)
    return -1;
  if (g_ops == NULL || g_ops->surface_fill == NULL) return -1;
  {
    struct capy_surface_slot *s = &g_handles[idx].surf;
    int started = 0, rc;
    if (s->state == CAPY_SURF_DISPLAYING) return -1;
    if (gfx_surf_sync_dims(&g_handles[idx]) != 0) return -1;
    if (s->state == CAPY_SURF_FREE) {
      if (capy_surf_begin_write(s, s->width, s->height, s->stride) != 0)
        return -1;
      started = 1;
    }
    rc = g_ops->surface_fill(g_handles[idx].backend_id, x, y, w, hgt, argb);
    if (rc == 0) {
      gfx_surf_mark_dirty(s, started, x, y, w, hgt);
      return 0;
    }
    if (started) s->state = CAPY_SURF_FREE;
    return -1;
  }
}

int64_t sys_surface_blit(struct syscall_frame *f) {
  uint64_t handle = f->rdi;
  const uint32_t *src = (const uint32_t *)f->rsi;
  uint32_t sw = (uint32_t)f->rdx;
  uint32_t sh = (uint32_t)f->r10;
  uint32_t dx = (uint32_t)f->r8;
  uint32_t dy = (uint32_t)f->r9;
  uint32_t pid = gfx_current_pid();
  uint64_t pixels, byte_len;
  int idx;

  if (pid == 0u) return -1;
  idx = gfx_resolve_owned(handle, pid);
  if (idx < 0) return -1;
  if (src == NULL) return -1;
  if (sw == 0u || sh == 0u) return 0; /* nothing to copy */
  if (sw > CAPY_GFX_MAX_DIM || sh > CAPY_GFX_MAX_DIM) return -1;
  if (dx > CAPY_GFX_MAX_DIM || dy > CAPY_GFX_MAX_DIM) return -1;
  pixels = (uint64_t)sw * (uint64_t)sh;
  if (pixels > (uint64_t)CAPY_GFX_BLIT_MAX_PIXELS) return -1;
  if (pixels > UINT64_MAX / (uint64_t)sizeof(uint32_t)) return -1;
  byte_len = pixels * (uint64_t)sizeof(uint32_t);
  if (!gfx_user_ptr_ok((uint64_t)(uintptr_t)src, byte_len)) return -1;
#ifndef UNIT_TEST
  {
    struct process *proc = process_current();
    if (!proc || !proc->address_space ||
        !vmm_user_range_accessible(proc->address_space,
                                   (uint64_t)(uintptr_t)src,
                                   (size_t)byte_len, 0)) {
      return -1;
    }
  }
#endif
  if (g_ops == NULL || g_ops->surface_blit == NULL) return -1;
  {
    struct capy_surface_slot *s = &g_handles[idx].surf;
    int started = 0, rc;
    if (s->state == CAPY_SURF_DISPLAYING) return -1;
    if (gfx_surf_sync_dims(&g_handles[idx]) != 0) return -1;
    if (s->state == CAPY_SURF_FREE) {
      if (capy_surf_begin_write(s, s->width, s->height, s->stride) != 0)
        return -1;
      started = 1;
    }
    rc = g_ops->surface_blit(g_handles[idx].backend_id, src, sw, sh, dx, dy);
    if (rc == 0) {
      gfx_surf_mark_dirty(s, started, dx, dy, sw, sh);
      return 0;
    }
    if (started) s->state = CAPY_SURF_FREE;
    return -1;
  }
}

int64_t sys_window_poll_event(struct syscall_frame *f) {
  uint64_t handle = f->rdi;
  struct capy_gfx_event *user_out = (struct capy_gfx_event *)f->rsi;
  uint32_t pid = gfx_current_pid();
  struct capy_gfx_event ev;
  int idx;
  int r;

  if (pid == 0u) return -1;
  idx = gfx_resolve_owned(handle, pid);
  if (idx < 0) return -1;
  if (user_out == NULL) return -1;
  if (!gfx_user_ptr_ok((uint64_t)(uintptr_t)user_out, (uint64_t)sizeof(*user_out))) {
    return -1;
  }
#ifndef UNIT_TEST
  {
    struct process *proc = process_current();
    if (!proc || !proc->address_space ||
        !vmm_prepare_user_write((uint64_t)(uintptr_t)user_out,
                                sizeof(*user_out))) {
      return -1;
    }
  }
#endif
  if (g_ops == NULL || g_ops->poll_event == NULL) return -1;

  container_record_heartbeat(pid, gfx_tick_now());
  gfx_event_clear(&ev);
  r = g_ops->poll_event(g_handles[idx].backend_id, &ev);
  if (r == 1) {
    if (ev.kind == CAPY_GFX_EV_RESIZE && ev.x > 0 && ev.y > 0 &&
        (uint32_t)ev.x <= CAPY_GFX_MAX_DIM &&
        (uint32_t)ev.y <= CAPY_GFX_MAX_DIM &&
        g_handles[idx].surf.state != CAPY_SURF_DISPLAYING) {
      uint32_t nw = (uint32_t)ev.x, nh = (uint32_t)ev.y;
      (void)capy_surf_resize_reset(&g_handles[idx].surf, nw, nh, nw * 4u);
    }
    *user_out = ev; /* CR3 is the caller's; direct copy is sound */
    return 1;
  }
  if (r == 0) return 0;
  return -1;
}

int64_t sys_window_present(struct syscall_frame *f) {
  uint64_t handle = f->rdi;
  uint32_t pid = gfx_current_pid();
  int idx;

  if (pid == 0u) return -1;
  idx = gfx_resolve_owned(handle, pid);
  if (idx < 0) return -1;
  if (g_ops == NULL || g_ops->win_present == NULL) return -1;
  container_record_heartbeat(pid, gfx_tick_now());
  {
    struct capy_surface_slot *s = &g_handles[idx].surf;
    if (s->state == CAPY_SURF_DISPLAYING) return -1;
    if (s->state == CAPY_SURF_READY) {
      uint32_t gen = s->generation;
      if (capy_surf_acquire_display(s, gen) != 0) return -1;
      g_ops->win_present(g_handles[idx].backend_id);
      (void)capy_surf_release_display(s, gen);
      return 0;
    }
    g_ops->win_present(g_handles[idx].backend_id);
  }
  return 0;
}

int64_t sys_window_destroy(struct syscall_frame *f) {
  uint64_t handle = f->rdi;
  uint32_t pid = gfx_current_pid();
  int idx;

  if (pid == 0u) return -1;
  idx = gfx_resolve_owned(handle, pid);
  if (idx < 0) return -1;
  if (g_handles[idx].surf.state == CAPY_SURF_DISPLAYING) return -1;
  if (g_ops != NULL && g_ops->win_destroy != NULL)
    g_ops->win_destroy(g_handles[idx].backend_id);
  g_handles[idx].in_use = 0;
  g_handles[idx].owner_pid = 0u;
  g_handles[idx].backend_id = 0;
  gfx_surf_zero(&g_handles[idx].surf);
  container_set_window_count(pid, gfx_owner_window_count(pid));
  return 0;
}

/* ---- lifecycle ----------------------------------------------------------- */

void syscall_gfx_release_owner(uint32_t pid) {
  size_t i;
  if (pid == 0u) return; /* pid 0 never owns a window */
  for (i = 0u; i < GFX_MAX_HANDLES; ++i) {
    if (g_handles[i].in_use && g_handles[i].owner_pid == pid) {
      if (g_ops != NULL && g_ops->win_destroy != NULL)
        g_ops->win_destroy(g_handles[i].backend_id);
      g_handles[i].in_use = 0;
      g_handles[i].owner_pid = 0u;
      g_handles[i].backend_id = 0;
      gfx_surf_zero(&g_handles[i].surf);
    }
  }
  container_set_window_count(pid, 0u);
}

int syscall_gfx_get_surface_status(uint64_t handle, uint32_t pid,
                                   struct capy_surface_slot *out) {
  int idx;
  if (pid == 0u || !out) return -1;
  idx = gfx_resolve_owned(handle, pid);
  if (idx < 0) return -1;
  *out = g_handles[idx].surf;
  return 0;
}

int syscall_gfx_focus_owner(uint32_t pid) {
  size_t i;
  if (pid == 0u) return 0;
  for (i = 0u; i < GFX_MAX_HANDLES; ++i) {
    if (!g_handles[i].in_use || g_handles[i].owner_pid != pid) continue;
    if (g_ops != NULL && g_ops->win_focus != NULL)
      g_ops->win_focus(g_handles[i].backend_id);
    return 1;
  }
  return 0;
}

void syscall_gfx_register_handlers(void) {
  syscall_register(SYS_WINDOW_CREATE, sys_window_create);
  syscall_register(SYS_SURFACE_FILL, sys_surface_fill);
  syscall_register(SYS_SURFACE_BLIT, sys_surface_blit);
  syscall_register(SYS_WINDOW_POLL_EVENT, sys_window_poll_event);
  syscall_register(SYS_WINDOW_PRESENT, sys_window_present);
  syscall_register(SYS_WINDOW_DESTROY, sys_window_destroy);
}

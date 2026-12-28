/* P16 (Etapa 16B): revocable, origin-stamped IPC control framing helpers for
 * supervisor <-> renderer tab isolation. Pure C11 freestanding (no host libc).
 *
 * Security invariants:
 *   - Only the supervisor PID bound at context creation may navigate (change
 *     origin or bump nav_gen) or revoke the context.
 *   - Encoded frames ALWAYS carry the supervisor-assigned origin tuple and
 *     nav_gen from the kernel slot; renderers cannot spoof another origin.
 *   - Validation rejects revoked contexts, wrong peers, mismatched ABI/size,
 *     stale origin_gen or nav_gen, and opaque-origin cross-equality. */
#include "kernel/shm_ipc.h"

#include "kernel/process.h"
#include "kernel/syscall.h"
#include "kernel/syscall_native_abi.h"
#include "kernel/syscall_numbers.h"
#include "memory/vmm.h"

#include <stddef.h>
#include <stdint.h>

struct ipc_origin_ctx {
  uint8_t used;
  uint8_t revoked;
  uint16_t pad;
  uint32_t ctx_gen;
  uint32_t origin_gen;
  uint32_t supervisor_pid;
  uint32_t renderer_pid;
  uint64_t nav_gen;
  struct capy_origin_id origin;
};

static struct ipc_origin_ctx g_octxs[CAPY_IPC_CTRL_MAX_CTXS];
static uint32_t g_octx_next_gen = 1u;
static volatile unsigned char g_octx_lock = 0;

static inline uint64_t oc_lock(void) {
  uint64_t flags = 0u;
#if defined(__x86_64__) && !defined(UNIT_TEST)
  __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags) :: "memory");
#endif
  while (__atomic_test_and_set(&g_octx_lock, __ATOMIC_ACQUIRE)) {
#if defined(__x86_64__) && !defined(UNIT_TEST)
    __asm__ volatile("pause" ::: "memory");
#endif
  }
  return flags;
}

static inline void oc_unlock(uint64_t flags) {
  __atomic_clear(&g_octx_lock, __ATOMIC_RELEASE);
#if defined(__x86_64__) && !defined(UNIT_TEST)
  if (flags & 0x200u) __asm__ volatile("sti" ::: "memory");
#else
  (void)flags;
#endif
}

static void oc_zero(void *p, size_t n) {
  uint8_t *b = (uint8_t *)p;
  for (size_t i = 0u; i < n; ++i) b[i] = 0u;
}

static char oc_lower(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static int oc_streq(const char *a, const char *b, size_t cap) {
  for (size_t i = 0u; i < cap; ++i) {
    if (a[i] != b[i]) return 0;
    if (a[i] == '\0') return 1;
  }
  return 0;
}

static int oc_copy_lower(const char *src, char *dst, size_t cap, int is_scheme) {
  size_t i = 0u;
  if (!src || !dst || cap < 2u || src[0] == '\0') return CAPY_ERR_INVAL;
  while (src[i] != '\0') {
    char c = oc_lower(src[i]);
    if (i + 1u >= cap) return CAPY_ERR_BADSIZE;
    if (is_scheme) {
      int ok = (c >= 'a' && c <= 'z') || (i > 0u && ((c >= '0' && c <= '9') ||
               c == '+' || c == '-' || c == '.'));
      if (!ok) return CAPY_ERR_INVAL;
    } else {
      unsigned char uc = (unsigned char)c;
      if (uc <= 0x20u || uc >= 0x7Fu || c == '/' || c == '?' || c == '#' ||
          c == '@' || c == '\\') {
        return CAPY_ERR_INVAL;
      }
    }
    dst[i] = c;
    i++;
  }
  dst[i] = '\0';
  return 0;
}

static uint16_t oc_default_port(const char *scheme) {
  if (oc_streq(scheme, "https", CAPY_ORIGIN_SCHEME_MAX) ||
      oc_streq(scheme, "wss", CAPY_ORIGIN_SCHEME_MAX)) {
    return 443u;
  }
  if (oc_streq(scheme, "http", CAPY_ORIGIN_SCHEME_MAX) ||
      oc_streq(scheme, "ws", CAPY_ORIGIN_SCHEME_MAX)) {
    return 80u;
  }
  return 0u;
}

void capy_ipc_origin_init(void) {
  uint64_t flags = oc_lock();
  oc_zero(g_octxs, sizeof(g_octxs));
  g_octx_next_gen = 1u;
  oc_unlock(flags);
}

int capy_ipc_origin_normalize(const char *scheme, const char *host,
                              uint16_t port, uint32_t flags,
                              uint64_t opaque_nonce,
                              struct capy_origin_id *out) {
  if (!out) return CAPY_ERR_INVAL;
  if ((flags & ~CAPY_IPC_ORIGIN_OPAQUE) != 0u) return CAPY_ERR_FLAGS;
  oc_zero(out, sizeof(*out));
  out->flags = flags;
  if ((flags & CAPY_IPC_ORIGIN_OPAQUE) != 0u) {
    if (opaque_nonce == 0u) return CAPY_ERR_INVAL;
    out->opaque_nonce = opaque_nonce;
    out->scheme[0] = 'n'; out->scheme[1] = 'u';
    out->scheme[2] = 'l'; out->scheme[3] = 'l';
    out->scheme[4] = '\0';
    out->host[0] = '\0';
    out->port = 0u;
    return 0;
  }
  if (oc_copy_lower(scheme, out->scheme, sizeof(out->scheme), 1) != 0) {
    oc_zero(out, sizeof(*out));
    return CAPY_ERR_INVAL;
  }
  if (oc_copy_lower(host, out->host, sizeof(out->host), 0) != 0) {
    oc_zero(out, sizeof(*out));
    return CAPY_ERR_INVAL;
  }
  out->port = (port != 0u) ? port : oc_default_port(out->scheme);
  return 0;
}

int capy_ipc_origin_eq(const struct capy_origin_id *a,
                       const struct capy_origin_id *b) {
  if (!a || !b) return 0;
  if ((a->flags & CAPY_IPC_ORIGIN_OPAQUE) != (b->flags & CAPY_IPC_ORIGIN_OPAQUE)) {
    return 0;
  }
  if ((a->flags & CAPY_IPC_ORIGIN_OPAQUE) != 0u) {
    return (a->opaque_nonce != 0u && a->opaque_nonce == b->opaque_nonce) ? 1 : 0;
  }
  if (a->port != b->port) return 0;
  if (!oc_streq(a->scheme, b->scheme, CAPY_ORIGIN_SCHEME_MAX)) return 0;
  if (!oc_streq(a->host, b->host, CAPY_ORIGIN_HOST_MAX)) return 0;
  return 1;
}

static struct ipc_origin_ctx *oc_lookup_locked(struct capy_gen_handle h) {
  struct ipc_origin_ctx *c;
  if (h.id == 0u || h.id > CAPY_IPC_CTRL_MAX_CTXS) return NULL;
  c = &g_octxs[h.id - 1u];
  if (!c->used || c->ctx_gen != h.generation) return NULL;
  return c;
}

int capy_ipc_origin_ctx_create(uint32_t supervisor_pid, uint32_t renderer_pid,
                               const struct capy_origin_id *origin,
                               uint64_t nav_gen,
                               struct capy_gen_handle *out_ctx) {
  uint64_t flags;
  if (!origin || !out_ctx || supervisor_pid == 0u || renderer_pid == 0u ||
      supervisor_pid == renderer_pid || nav_gen == 0u) {
    return CAPY_ERR_INVAL;
  }
  if ((origin->flags & ~CAPY_IPC_ORIGIN_OPAQUE) != 0u) return CAPY_ERR_FLAGS;
  flags = oc_lock();
  for (size_t i = 0u; i < CAPY_IPC_CTRL_MAX_CTXS; ++i) {
    if (!g_octxs[i].used) {
      uint32_t gen = g_octx_next_gen++;
      if (g_octx_next_gen == 0u) g_octx_next_gen = 1u;
      oc_zero(&g_octxs[i], sizeof(g_octxs[i]));
      g_octxs[i].used = 1u;
      g_octxs[i].ctx_gen = gen;
      g_octxs[i].origin_gen = 1u;
      g_octxs[i].supervisor_pid = supervisor_pid;
      g_octxs[i].renderer_pid = renderer_pid;
      g_octxs[i].nav_gen = nav_gen;
      g_octxs[i].origin = *origin;
      out_ctx->id = (uint32_t)(i + 1u);
      out_ctx->generation = gen;
      oc_unlock(flags);
      return 0;
    }
  }
  oc_unlock(flags);
  return CAPY_ERR_NOMEM;
}

int capy_ipc_origin_ctx_navigate(uint32_t caller_pid,
                                 struct capy_gen_handle ctx,
                                 const struct capy_origin_id *new_origin,
                                 uint64_t new_nav_gen) {
  uint64_t flags;
  struct ipc_origin_ctx *c;
  if (!new_origin || new_nav_gen == 0u) return CAPY_ERR_INVAL;
  if ((new_origin->flags & ~CAPY_IPC_ORIGIN_OPAQUE) != 0u) return CAPY_ERR_FLAGS;
  flags = oc_lock();
  c = oc_lookup_locked(ctx);
  if (!c || c->revoked) {
    oc_unlock(flags);
    return CAPY_ERR_STALE;
  }
  if (caller_pid != c->supervisor_pid) {
    oc_unlock(flags);
    return CAPY_ERR_ACCESS;
  }
  if (new_nav_gen <= c->nav_gen) {
    oc_unlock(flags);
    return CAPY_ERR_STALE;
  }
  c->origin = *new_origin;
  c->nav_gen = new_nav_gen;
  c->origin_gen++;
  if (c->origin_gen == 0u) c->origin_gen = 1u;
  oc_unlock(flags);
  return 0;
}

int capy_ipc_origin_ctx_revoke(uint32_t caller_pid, struct capy_gen_handle ctx) {
  uint64_t flags = oc_lock();
  struct ipc_origin_ctx *c = oc_lookup_locked(ctx);
  if (!c) {
    oc_unlock(flags);
    return CAPY_ERR_STALE;
  }
  if (caller_pid != c->supervisor_pid) {
    oc_unlock(flags);
    return CAPY_ERR_ACCESS;
  }
  c->revoked = 1u;
  c->origin_gen++;
  if (c->origin_gen == 0u) c->origin_gen = 1u;
  oc_unlock(flags);
  return 0;
}

int capy_ipc_ctrl_encode_origin_frame(uint32_t caller_pid,
                                      struct capy_gen_handle ctx,
                                      uint32_t msg_type, uint32_t flags_in,
                                      struct capy_gen_handle shm_h,
                                      uint64_t offset, uint64_t length,
                                      uint32_t payload_checksum,
                                      struct capy_ipc_ctrl_frame *out_frame) {
  uint64_t flags;
  struct ipc_origin_ctx *c;
  if (!out_frame) return CAPY_ERR_INVAL;
  if ((flags_in & ~CAPY_IPC_FLAG_ACK) != 0u) return CAPY_ERR_FLAGS;
  if (length > UINT64_MAX - offset) return CAPY_ERR_BADSIZE;
  flags = oc_lock();
  c = oc_lookup_locked(ctx);
  if (!c || c->revoked) {
    oc_unlock(flags);
    return CAPY_ERR_STALE;
  }
  if (caller_pid != c->supervisor_pid && caller_pid != c->renderer_pid) {
    oc_unlock(flags);
    return CAPY_ERR_ACCESS;
  }
  oc_zero(out_frame, sizeof(*out_frame));
  out_frame->abi_version = CAPY_IPC_CTRL_ABI_VERSION;
  out_frame->struct_size = (uint32_t)sizeof(*out_frame);
  out_frame->msg_type = msg_type;
  out_frame->flags = flags_in;
  out_frame->ctx_id = ctx.id;
  out_frame->origin_gen = c->origin_gen;
  out_frame->nav_gen = c->nav_gen;
  out_frame->shm_id = shm_h.id;
  out_frame->shm_gen = shm_h.generation;
  out_frame->offset = offset;
  out_frame->length = length;
  out_frame->payload_checksum = payload_checksum;
  out_frame->origin = c->origin;
  oc_unlock(flags);
  return 0;
}

int capy_ipc_ctrl_validate_frame(uint32_t receiver_pid,
                                 struct capy_gen_handle ctx,
                                 const struct capy_ipc_ctrl_frame *frame,
                                 uint64_t expected_nav_gen,
                                 struct capy_origin_id *out_origin) {
  uint64_t flags;
  struct ipc_origin_ctx *c;
  if (!frame) return CAPY_ERR_INVAL;
  if (frame->abi_version != CAPY_IPC_CTRL_ABI_VERSION) return CAPY_ERR_NOSYS;
  if (frame->struct_size != (uint32_t)sizeof(*frame)) return CAPY_ERR_BADSIZE;
  if ((frame->flags & ~CAPY_IPC_FLAG_ACK) != 0u) return CAPY_ERR_FLAGS;
  if (frame->length > UINT64_MAX - frame->offset) return CAPY_ERR_BADSIZE;
  flags = oc_lock();
  c = oc_lookup_locked(ctx);
  if (!c || c->revoked) {
    oc_unlock(flags);
    return CAPY_ERR_STALE;
  }
  if (receiver_pid != c->supervisor_pid && receiver_pid != c->renderer_pid) {
    oc_unlock(flags);
    return CAPY_ERR_ACCESS;
  }
  if (frame->ctx_id != ctx.id || frame->origin_gen != c->origin_gen ||
      frame->nav_gen != c->nav_gen ||
      (expected_nav_gen != 0u && frame->nav_gen != expected_nav_gen)) {
    oc_unlock(flags);
    return CAPY_ERR_STALE;
  }
  if (!capy_ipc_origin_eq(&frame->origin, &c->origin)) {
    oc_unlock(flags);
    return CAPY_ERR_ACCESS;
  }
  if (out_origin) *out_origin = c->origin;
  oc_unlock(flags);
  return 0;
}

void capy_ipc_origin_on_process_exit(uint32_t pid) {
  uint64_t flags;
  if (pid == 0u) return;
  flags = oc_lock();
  for (size_t i = 0u; i < CAPY_IPC_CTRL_MAX_CTXS; ++i) {
    if (g_octxs[i].used &&
        (g_octxs[i].supervisor_pid == pid || g_octxs[i].renderer_pid == pid)) {
      oc_zero(&g_octxs[i], sizeof(g_octxs[i]));
    }
  }
  oc_unlock(flags);
}

uint32_t capy_ipc_origin_active_count(void) {
  uint32_t n = 0u;
  uint64_t flags = oc_lock();
  for (size_t i = 0u; i < CAPY_IPC_CTRL_MAX_CTXS; ++i) {
    if (g_octxs[i].used && !g_octxs[i].revoked) n++;
  }
  oc_unlock(flags);
  return n;
}

/* ---- Wave 15: SYS_SHM_CTL (70) & SYS_IPC_CTL (71) ------------------------ */

#define OC_USER_TOP_LIMIT 0x0000800000000000ULL

static int oc_user_ptr_ok(uint64_t addr, uint64_t bytes) {
  if (addr == 0u || addr >= OC_USER_TOP_LIMIT) return 0;
  if (bytes > (OC_USER_TOP_LIMIT - addr)) return 0;
  return 1;
}

int64_t sys_shm_ctl(struct syscall_frame *f) {
  struct process *proc = process_current();
  struct capy_shm_ctl_req req;
  struct capy_gen_handle h;
  if (!f || !proc) return CAPY_ERR_INVAL;
  if (!oc_user_ptr_ok(f->rdi, (uint64_t)sizeof(req))) return CAPY_ERR_FAULT;
#ifndef UNIT_TEST
  if (!proc->address_space ||
      !vmm_user_range_accessible(proc->address_space, f->rdi, sizeof(req), 0)) {
    return CAPY_ERR_FAULT;
  }
#endif
  req = *(const struct capy_shm_ctl_req *)(uintptr_t)f->rdi;
  if (req.struct_size != (uint32_t)sizeof(req)) return CAPY_ERR_BADSIZE;
  if (req.abi_version != CAPY_SHM_CTL_ABI_VERSION) return CAPY_ERR_NOSYS;
  if (req.flags != 0u) return CAPY_ERR_FLAGS;
  h.id = req.shm_id;
  h.generation = req.shm_gen;
  switch (req.op) {
    case CAPY_SHM_CTL_OP_GRANT:
      return (int64_t)shm_grant(proc->pid, h, req.target_pid, req.perms);
    case CAPY_SHM_CTL_OP_REVOKE:
      return (int64_t)shm_revoke(proc->pid, h);
    default:
      return CAPY_ERR_NOSYS;
  }
}

int64_t sys_ipc_ctl(struct syscall_frame *f) {
  struct process *proc = process_current();
  struct capy_ipc_ctl_req req;
  struct capy_gen_handle h;
  if (!f || !proc) return CAPY_ERR_INVAL;
  if (!oc_user_ptr_ok(f->rdi, (uint64_t)sizeof(req))) return CAPY_ERR_FAULT;
#ifndef UNIT_TEST
  if (!proc->address_space ||
      !vmm_user_range_accessible(proc->address_space, f->rdi, sizeof(req), 0)) {
    return CAPY_ERR_FAULT;
  }
#endif
  req = *(const struct capy_ipc_ctl_req *)(uintptr_t)f->rdi;
  if (req.struct_size != (uint32_t)sizeof(req)) return CAPY_ERR_BADSIZE;
  if (req.abi_version != CAPY_IPC_CTL_ABI_VERSION) return CAPY_ERR_NOSYS;
  if (req.flags != 0u) return CAPY_ERR_FLAGS;
  h.id = req.ch_id;
  h.generation = req.ch_gen;
  switch (req.op) {
    case CAPY_IPC_CTL_OP_CREATE: {
      struct capy_gen_handle out_h;
      int rc;
      if (!oc_user_ptr_ok(req.out_handle_ptr, (uint64_t)sizeof(out_h))) {
        return CAPY_ERR_FAULT;
      }
#ifndef UNIT_TEST
      if (!vmm_prepare_user_write(req.out_handle_ptr, sizeof(out_h))) {
        return CAPY_ERR_FAULT;
      }
#endif
      out_h.id = 0u;
      out_h.generation = 0u;
      rc = ipc_channel_create(proc->pid, req.peer_pid, &out_h);
      if (rc != 0) return (int64_t)rc;
      *(struct capy_gen_handle *)(uintptr_t)req.out_handle_ptr = out_h;
      return 0;
    }
    case CAPY_IPC_CTL_OP_ACK:
      return (int64_t)ipc_ack_buffer(proc->pid, h, req.seq);
    case CAPY_IPC_CTL_OP_CANCEL:
      return (int64_t)ipc_channel_cancel(proc->pid, h);
    case CAPY_IPC_CTL_OP_CLOSE:
      return (int64_t)ipc_channel_close(proc->pid, h);
    default:
      return CAPY_ERR_NOSYS;
  }
}

void syscall_shm_ipc_ctl_register(void) {
#ifndef UNIT_TEST
  syscall_register(SYS_SHM_CTL, sys_shm_ctl);
  syscall_register(SYS_IPC_CTL, sys_ipc_ctl);
#endif
}

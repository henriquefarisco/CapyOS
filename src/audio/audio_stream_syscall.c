/* P18b-c (Etapa 16B): SYS_AUDIO_STREAM (69) kernel syscall handler for
 * continuous per-client PCM audio (> 2 MiB, > 11 s, zero monolithic buffer).
 * Uses a bounded 8 KiB static staging chunk so ring-3/kernel stacks never
 * hold large PCM buffers. Respects Tier 0/1 slot reservations. */
#include "kernel/media_stream_abi.h"

#include "kernel/container.h"
#include "kernel/process.h"
#include "kernel/syscall.h"
#include "kernel/syscall_native_abi.h"
#include "kernel/syscall_numbers.h"
#include "memory/vmm.h"

#include <stddef.h>
#include <stdint.h>

#define AS_SYS_STAGE_FRAMES 2048u
#define AS_USER_TOP_LIMIT   0x0000800000000000ULL

static int16_t g_astream_stage[AS_SYS_STAGE_FRAMES * 2u];
static volatile unsigned char g_astream_stage_lock = 0u;
#ifndef UNIT_TEST
static unsigned char g_astream_marker_emitted = 0u;

static void as_dbgcon_putc(char c) {
#if defined(__x86_64__)
  __asm__ volatile("outb %0, $0xE9" : : "a"((uint8_t)c));
#else
  (void)c;
#endif
}

static void as_emit_active_marker(int32_t sid, uint32_t sample_rate) {
  static const char prefix[] = "[audio-stream] active sid=";
  static const char mid[] = " rate=";
  char num[12];
  size_t n = 0u;
  uint32_t v;
  if (__atomic_exchange_n(&g_astream_marker_emitted, 1u, __ATOMIC_ACQ_REL) != 0u) {
    return;
  }
  for (size_t i = 0u; prefix[i]; ++i) as_dbgcon_putc(prefix[i]);
  v = (sid < 0) ? 0u : (uint32_t)sid;
  if (v == 0u) {
    num[n++] = '0';
  } else {
    char rev[12];
    size_t r = 0u;
    while (v > 0u && r < sizeof(rev)) { rev[r++] = (char)('0' + (v % 10u)); v /= 10u; }
    while (r > 0u) num[n++] = rev[--r];
  }
  for (size_t i = 0u; i < n; ++i) as_dbgcon_putc(num[i]);
  for (size_t i = 0u; mid[i]; ++i) as_dbgcon_putc(mid[i]);
  n = 0u;
  v = sample_rate;
  if (v == 0u) {
    num[n++] = '0';
  } else {
    char rev[12];
    size_t r = 0u;
    while (v > 0u && r < sizeof(rev)) { rev[r++] = (char)('0' + (v % 10u)); v /= 10u; }
    while (r > 0u) num[n++] = rev[--r];
  }
  for (size_t i = 0u; i < n; ++i) as_dbgcon_putc(num[i]);
  as_dbgcon_putc('\n');
}
#endif

static inline uint64_t as_stage_lock(void) {
  uint64_t flags = 0u;
#if defined(__x86_64__) && !defined(UNIT_TEST)
  __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags) :: "memory");
#endif
  while (__atomic_test_and_set(&g_astream_stage_lock, __ATOMIC_ACQUIRE)) {
#if defined(__x86_64__) && !defined(UNIT_TEST)
    __asm__ volatile("pause" ::: "memory");
#endif
  }
  return flags;
}

static inline void as_stage_unlock(uint64_t flags) {
  __atomic_clear(&g_astream_stage_lock, __ATOMIC_RELEASE);
#if defined(__x86_64__) && !defined(UNIT_TEST)
  if (flags & 0x200u) __asm__ volatile("sti" ::: "memory");
#else
  (void)flags;
#endif
}

static void as_zero(void *p, size_t n) {
  uint8_t *b = (uint8_t *)p;
  for (size_t i = 0u; i < n; ++i) b[i] = 0u;
}

static int as_user_ptr_ok(uint64_t addr, size_t bytes) {
  if (addr == 0u || addr >= AS_USER_TOP_LIMIT) return 0;
  if (bytes > (size_t)(AS_USER_TOP_LIMIT - addr)) return 0;
  return 1;
}

static int as_kick_audio_engine(void) {
#ifndef UNIT_TEST
  extern int audio_service_ensure_astream_running(void) __attribute__((weak));
  if (audio_service_ensure_astream_running) {
    return audio_service_ensure_astream_running();
  }
#endif
  return 0;
}

static int64_t as_handle_write(const struct process *proc,
                               const struct capy_audio_stream_req *req) {
  uint32_t total = req->frames;
  uint32_t ch = req->channels;
  uint32_t done = 0u;
  size_t sample_bytes;
  if (total == 0u) return 0;
  if (total > CAPY_AUDIO_STREAM_MAX_WRITE_FRAMES) return CAPY_ERR_BADSIZE;
  if (ch != 1u && ch != 2u) return CAPY_ERR_INVAL;
  sample_bytes = (size_t)total * (size_t)ch * sizeof(int16_t);
  if (!as_user_ptr_ok(req->pcm_ptr, sample_bytes)) return CAPY_ERR_FAULT;
#ifndef UNIT_TEST
  if (!proc->address_space ||
      !vmm_user_range_accessible(proc->address_space, req->pcm_ptr,
                                 sample_bytes, 0)) {
    return CAPY_ERR_FAULT;
  }
#endif
  while (done < total) {
    uint32_t chunk = total - done;
    size_t samples;
    const int16_t *src;
    int rc;
    uint64_t lock_flags;
    if (chunk > AS_SYS_STAGE_FRAMES) chunk = AS_SYS_STAGE_FRAMES;
    samples = (size_t)chunk * (size_t)ch;
    src = (const int16_t *)(uintptr_t)(req->pcm_ptr +
          (uint64_t)done * (uint64_t)ch * sizeof(int16_t));
    lock_flags = as_stage_lock();
    for (size_t i = 0u; i < samples; ++i) g_astream_stage[i] = src[i];
    rc = capy_astream_write(req->stream_id, proc->pid, g_astream_stage, chunk);
    as_stage_unlock(lock_flags);
    if (rc < 0) return (done > 0u) ? (int64_t)done : (int64_t)rc;
    if (rc == 0) {
      if (done == 0u) return CAPY_ERR_AGAIN;
      break;
    }
    done += (uint32_t)rc;
    if ((uint32_t)rc < chunk) break;
  }
  if (done > 0u) {
#ifndef UNIT_TEST
    as_emit_active_marker(req->stream_id, req->sample_rate);
#endif
    (void)as_kick_audio_engine();
  }
  return (int64_t)done;
}

int64_t sys_audio_stream(struct syscall_frame *f) {
  struct process *proc = process_current();
  struct capy_audio_stream_req req;
  uint32_t tier = 0u;
  uint64_t ua;
  if (!f || !proc) return CAPY_ERR_INVAL;
  ua = f->rdi;
  if (!as_user_ptr_ok(ua, sizeof(req))) return CAPY_ERR_FAULT;
#ifndef UNIT_TEST
  if (!proc->address_space ||
      !vmm_user_range_accessible(proc->address_space, ua, sizeof(req), 0)) {
    return CAPY_ERR_FAULT;
  }
#endif
  req = *(const struct capy_audio_stream_req *)(uintptr_t)ua;
  if (req.struct_size != (uint32_t)sizeof(req)) return CAPY_ERR_BADSIZE;
  if (req.abi_version != CAPY_AUDIO_STREAM_ABI_VERSION) return CAPY_ERR_NOSYS;

  if (proc->container_id != 0u) {
    tier = (uint32_t)container_get_tier(proc->container_id);
  } else if (proc->main_thread) {
    tier = proc->main_thread->qos_tier;
  }

  switch (req.op) {
    case CAPY_AUDIO_STREAM_OP_OPEN: {
      int id;
      if (req.flags != 0u) return CAPY_ERR_FLAGS;
      id = capy_astream_open_for_tier(proc->pid, proc->container_id, tier,
                                      req.sample_rate, req.channels);
      return (int64_t)id;
    }
    case CAPY_AUDIO_STREAM_OP_WRITE:
      if (req.flags != 0u) return CAPY_ERR_FLAGS;
      return as_handle_write(proc, &req);
    case CAPY_AUDIO_STREAM_OP_PAUSE:
      if ((req.flags & ~CAPY_AUDIO_STREAM_FLAG_PAUSED) != 0u) {
        return CAPY_ERR_FLAGS;
      }
      return (int64_t)capy_astream_set_paused(
          req.stream_id, proc->pid, (req.flags & CAPY_AUDIO_STREAM_FLAG_PAUSED) != 0u);
    case CAPY_AUDIO_STREAM_OP_MUTE:
      if ((req.flags & ~CAPY_AUDIO_STREAM_FLAG_MUTED) != 0u) {
        return CAPY_ERR_FLAGS;
      }
      return (int64_t)capy_astream_set_muted(
          req.stream_id, proc->pid, (req.flags & CAPY_AUDIO_STREAM_FLAG_MUTED) != 0u);
    case CAPY_AUDIO_STREAM_OP_FLUSH:
      if (req.flags != 0u) return CAPY_ERR_FLAGS;
      return (int64_t)capy_astream_flush(req.stream_id, proc->pid);
    case CAPY_AUDIO_STREAM_OP_CLOSE:
      if (req.flags != 0u) return CAPY_ERR_FLAGS;
      return (int64_t)capy_astream_close(req.stream_id, proc->pid);
    case CAPY_AUDIO_STREAM_OP_STATUS: {
      struct capy_audio_stream_status st;
      int rc;
      if (req.flags != 0u) return CAPY_ERR_FLAGS;
      if (!as_user_ptr_ok(req.status_ptr, sizeof(st))) return CAPY_ERR_FAULT;
#ifndef UNIT_TEST
      if (!vmm_prepare_user_write(req.status_ptr, sizeof(st))) {
        return CAPY_ERR_FAULT;
      }
#endif
      as_zero(&st, sizeof(st));
      rc = capy_astream_status_owned(req.stream_id, proc->pid, &st);
      if (rc != 0) return (int64_t)rc;
      *(struct capy_audio_stream_status *)(uintptr_t)req.status_ptr = st;
      return 0;
    }
    default:
      return CAPY_ERR_NOSYS;
  }
}

void syscall_audio_stream_register(void) {
  syscall_register(SYS_AUDIO_STREAM, sys_audio_stream);
}

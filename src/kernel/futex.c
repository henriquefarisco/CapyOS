/* P10 (Etapa 16B): SMP-safe native futex queue + thread/TLS syscall surface.
 * Uses inline atomic spinlock so host ASan/UBSan tests compile identically. */
#include "kernel/futex.h"

#include "kernel/process.h"
#include "kernel/syscall.h"
#include "kernel/syscall_native_abi.h"
#include "kernel/syscall_numbers.h"
#include "kernel/task.h"
#include "memory/vmm.h"

#include <stddef.h>
#include <stdint.h>

struct futex_waiter {
  uint8_t used;
  uint8_t woken;
  uint16_t pad;
  uint32_t tid;
  uint64_t key;
  uint64_t deadline_us;
};

struct futex_thread_rec {
  uint8_t used;
  uint8_t exited;
  uint8_t detached;
  uint8_t joining;
  uint32_t tgid;
  uint32_t tid;
  int exit_code;
};

static struct futex_waiter g_waiters[FUTEX_MAX_WAITERS];
static struct futex_thread_rec g_trecs[FUTEX_THREAD_RECORDS_MAX];
static volatile unsigned char g_futex_lock = 0;

static inline uint64_t fx_lock(void) {
  uint64_t flags = 0;
#if defined(__x86_64__) && !defined(UNIT_TEST)
  __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags) :: "memory");
#endif
  while (__atomic_test_and_set(&g_futex_lock, __ATOMIC_ACQUIRE)) {
#if defined(__x86_64__) && !defined(UNIT_TEST)
    __asm__ volatile("pause" ::: "memory");
#endif
  }
  return flags;
}

static inline void fx_unlock(uint64_t flags) {
  __atomic_clear(&g_futex_lock, __ATOMIC_RELEASE);
#if defined(__x86_64__) && !defined(UNIT_TEST)
  if (flags & 0x200u) __asm__ volatile("sti" ::: "memory");
#else
  (void)flags;
#endif
}

void futex_init(void) {
  uint64_t flags = fx_lock();
  for (size_t i = 0u; i < FUTEX_MAX_WAITERS; ++i) {
    g_waiters[i].used = 0u;
    g_waiters[i].woken = 0u;
    g_waiters[i].tid = 0u;
    g_waiters[i].key = 0u;
    g_waiters[i].deadline_us = 0u;
  }
  for (size_t i = 0u; i < FUTEX_THREAD_RECORDS_MAX; ++i) {
    g_trecs[i].used = 0u;
    g_trecs[i].exited = 0u;
    g_trecs[i].detached = 0u;
    g_trecs[i].joining = 0u;
    g_trecs[i].tgid = 0u;
    g_trecs[i].tid = 0u;
    g_trecs[i].exit_code = 0;
  }
  fx_unlock(flags);
}

int futex_wait_prepare(uint64_t key, uint32_t observed_val, uint32_t expected,
                       uint32_t tid, uint64_t deadline_us) {
  uint64_t flags = fx_lock();
  if (observed_val != expected) {
    fx_unlock(flags);
    return CAPY_ERR_AGAIN;
  }
  for (size_t i = 0u; i < FUTEX_MAX_WAITERS; ++i) {
    if (!g_waiters[i].used) {
      g_waiters[i].used = 1u;
      g_waiters[i].woken = 0u;
      g_waiters[i].tid = tid;
      g_waiters[i].key = key;
      g_waiters[i].deadline_us = deadline_us;
      fx_unlock(flags);
      return (int)i;
    }
  }
  fx_unlock(flags);
  return CAPY_ERR_NOMEM;
}

uint32_t futex_wake(uint64_t key, uint32_t max_waiters,
                    uint32_t *out_tids, size_t out_cap) {
  uint32_t woken = 0u;
  uint64_t flags = fx_lock();
  if (max_waiters == 0u) {
    fx_unlock(flags);
    return 0u;
  }
  for (size_t i = 0u; i < FUTEX_MAX_WAITERS && woken < max_waiters; ++i) {
    if (g_waiters[i].used && !g_waiters[i].woken && g_waiters[i].key == key) {
      g_waiters[i].woken = 1u;
      if (out_tids && woken < out_cap) out_tids[woken] = g_waiters[i].tid;
      woken++;
    }
  }
  fx_unlock(flags);
  return woken;
}

int futex_check_waiter(int slot, uint64_t now_us) {
  uint64_t flags;
  if (slot < 0 || (size_t)slot >= FUTEX_MAX_WAITERS) return CAPY_ERR_INVAL;
  flags = fx_lock();
  if (!g_waiters[slot].used) {
    fx_unlock(flags);
    return 1;
  }
  if (g_waiters[slot].woken) {
    g_waiters[slot].used = 0u;
    g_waiters[slot].woken = 0u;
    fx_unlock(flags);
    return 1;
  }
  if (g_waiters[slot].deadline_us > 0u && now_us >= g_waiters[slot].deadline_us) {
    g_waiters[slot].used = 0u;
    fx_unlock(flags);
    return CAPY_ERR_TIMEDOUT;
  }
  fx_unlock(flags);
  return 0;
}

void futex_remove_waiter(uint32_t tid) {
  uint64_t flags = fx_lock();
  for (size_t i = 0u; i < FUTEX_MAX_WAITERS; ++i) {
    if (g_waiters[i].used && g_waiters[i].tid == tid) {
      g_waiters[i].used = 0u;
      g_waiters[i].woken = 0u;
    }
  }
  fx_unlock(flags);
}

uint32_t futex_cleanup_range(uint64_t key_start, uint64_t key_end) {
  uint32_t removed = 0u;
  uint64_t flags = fx_lock();
  for (size_t i = 0u; i < FUTEX_MAX_WAITERS; ++i) {
    if (g_waiters[i].used && g_waiters[i].key >= key_start &&
        g_waiters[i].key < key_end) {
      g_waiters[i].used = 0u;
      g_waiters[i].woken = 0u;
      removed++;
    }
  }
  fx_unlock(flags);
  return removed;
}

uint32_t futex_waiter_count(void) {
  uint32_t cnt = 0u;
  uint64_t flags = fx_lock();
  for (size_t i = 0u; i < FUTEX_MAX_WAITERS; ++i) {
    if (g_waiters[i].used) cnt++;
  }
  fx_unlock(flags);
  return cnt;
}

int futex_validate_thread_args(uint64_t entry_rip, uint64_t user_rsp,
                               uint64_t tls_base) {
  if (entry_rip == 0u || entry_rip >= 0x0000800000000000ULL) return CAPY_ERR_INVAL;
  if (user_rsp < 4096u || user_rsp >= 0x0000800000000000ULL) return CAPY_ERR_INVAL;
  if ((user_rsp & 0xFULL) != 0u) return CAPY_ERR_INVAL;
  if (tls_base >= 0x0000800000000000ULL) return CAPY_ERR_INVAL;
  return 0;
}

int futex_validate_guard_page(uint64_t user_rsp, uint64_t guard_va) {
  if (guard_va == 0u) return 0;
  if (guard_va >= 0x0000800000000000ULL) return CAPY_ERR_INVAL;
  if ((guard_va & (uint64_t)(VMM_PAGE_SIZE - 1u)) != 0u) return CAPY_ERR_INVAL;
  if (user_rsp < 16u + (uint64_t)VMM_PAGE_SIZE) return CAPY_ERR_INVAL;
  if (guard_va + (uint64_t)VMM_PAGE_SIZE > user_rsp - 16u) return CAPY_ERR_INVAL;
  return 0;
}

void futex_thread_rec_reset(void) {
  uint64_t flags = fx_lock();
  for (size_t i = 0u; i < FUTEX_THREAD_RECORDS_MAX; ++i) {
    g_trecs[i].used = 0u;
    g_trecs[i].exited = 0u;
    g_trecs[i].detached = 0u;
    g_trecs[i].joining = 0u;
    g_trecs[i].tgid = 0u;
    g_trecs[i].tid = 0u;
    g_trecs[i].exit_code = 0;
  }
  fx_unlock(flags);
}

int futex_thread_rec_register(uint32_t tgid, uint32_t tid, uint8_t detached) {
  uint64_t flags;
  if (tgid == 0u || tid == 0u) return CAPY_ERR_INVAL;
  flags = fx_lock();
  for (size_t i = 0u; i < FUTEX_THREAD_RECORDS_MAX; ++i) {
    if (!g_trecs[i].used) {
      g_trecs[i].used = 1u;
      g_trecs[i].exited = 0u;
      g_trecs[i].detached = detached ? 1u : 0u;
      g_trecs[i].joining = 0u;
      g_trecs[i].tgid = tgid;
      g_trecs[i].tid = tid;
      g_trecs[i].exit_code = 0;
      fx_unlock(flags);
      return 0;
    }
  }
  fx_unlock(flags);
  return CAPY_ERR_NOMEM;
}

void futex_thread_rec_mark_exit(uint32_t tgid, uint32_t tid, int exit_code) {
  uint64_t flags;
  if (tgid == 0u || tid == 0u) return;
  flags = fx_lock();
  for (size_t i = 0u; i < FUTEX_THREAD_RECORDS_MAX; ++i) {
    if (g_trecs[i].used && g_trecs[i].tgid == tgid && g_trecs[i].tid == tid) {
      if (g_trecs[i].detached && !g_trecs[i].joining) {
        g_trecs[i].used = 0u;
        g_trecs[i].exited = 0u;
        g_trecs[i].detached = 0u;
        g_trecs[i].tgid = 0u;
        g_trecs[i].tid = 0u;
        g_trecs[i].exit_code = 0;
      } else {
        g_trecs[i].exited = 1u;
        g_trecs[i].exit_code = exit_code;
      }
      break;
    }
  }
  fx_unlock(flags);
}

int futex_thread_rec_join_begin(uint32_t tgid, uint32_t tid,
                                int *out_exited, int *out_code) {
  uint64_t flags;
  if (tgid == 0u || tid == 0u) return CAPY_ERR_INVAL;
  flags = fx_lock();
  for (size_t i = 0u; i < FUTEX_THREAD_RECORDS_MAX; ++i) {
    if (g_trecs[i].used && g_trecs[i].tgid == tgid && g_trecs[i].tid == tid) {
      if (g_trecs[i].detached || g_trecs[i].joining) {
        fx_unlock(flags);
        return CAPY_ERR_INVAL;
      }
      g_trecs[i].joining = 1u;
      if (out_exited) *out_exited = g_trecs[i].exited ? 1 : 0;
      if (out_code) *out_code = g_trecs[i].exit_code;
      fx_unlock(flags);
      return 0;
    }
  }
  fx_unlock(flags);
  return CAPY_ERR_STALE;
}

void futex_thread_rec_join_finish(uint32_t tgid, uint32_t tid) {
  uint64_t flags = fx_lock();
  for (size_t i = 0u; i < FUTEX_THREAD_RECORDS_MAX; ++i) {
    if (g_trecs[i].used && g_trecs[i].tgid == tgid && g_trecs[i].tid == tid) {
      g_trecs[i].used = 0u;
      g_trecs[i].exited = 0u;
      g_trecs[i].detached = 0u;
      g_trecs[i].joining = 0u;
      g_trecs[i].tgid = 0u;
      g_trecs[i].tid = 0u;
      g_trecs[i].exit_code = 0;
      break;
    }
  }
  fx_unlock(flags);
}

void futex_thread_rec_on_process_exit(uint32_t tgid) {
  uint64_t flags;
  if (tgid == 0u) return;
  flags = fx_lock();
  for (size_t i = 0u; i < FUTEX_THREAD_RECORDS_MAX; ++i) {
    if (g_trecs[i].used && g_trecs[i].tgid == tgid) {
      uint32_t tid = g_trecs[i].tid;
      for (size_t w = 0u; w < FUTEX_MAX_WAITERS; ++w) {
        if (g_waiters[w].used && g_waiters[w].tid == tid) {
          g_waiters[w].used = 0u;
          g_waiters[w].woken = 0u;
        }
      }
      g_trecs[i].used = 0u;
      g_trecs[i].exited = 0u;
      g_trecs[i].detached = 0u;
      g_trecs[i].joining = 0u;
      g_trecs[i].tgid = 0u;
      g_trecs[i].tid = 0u;
      g_trecs[i].exit_code = 0;
    }
  }
  fx_unlock(flags);
}

uint32_t futex_thread_rec_count(void) {
  uint32_t cnt = 0u;
  uint64_t flags = fx_lock();
  for (size_t i = 0u; i < FUTEX_THREAD_RECORDS_MAX; ++i) {
    if (g_trecs[i].used) cnt++;
  }
  fx_unlock(flags);
  return cnt;
}

#ifdef CAPYOS_THREADS_SMOKE
void futex_threads_smoke_emit(const char *marker) {
  if (!marker) return;
#if defined(__x86_64__) && !defined(UNIT_TEST)
  for (size_t i = 0u; marker[i]; ++i) {
    __asm__ volatile("outb %0, $0xE9" : : "a"((uint8_t)marker[i]));
  }
#endif
}
#endif

#ifndef UNIT_TEST
#include "arch/x86_64/timebase.h"
#include "kernel/arch_sched_hooks.h"
#include "kernel/scheduler.h"

extern void enter_user_mode_arg(uint64_t rip, uint64_t rsp, uint64_t arg)
    __attribute__((noreturn));

#define FX_SPAWN_SLOTS 16u
struct fx_spawn_args {
  uint8_t used;
  uint64_t rip;
  uint64_t rsp;
  uint64_t arg;
  uint64_t tls_base;
  uint64_t cr3;
  struct vmm_address_space *as;
};
static struct fx_spawn_args g_spawn_slots[FX_SPAWN_SLOTS];

static void fx_write_fs_base(uint64_t base);

static void fx_reset_fpu_regs(const struct task *t) {
  /* Restore task's clean architectural reset image (FCW=0x037f, MXCSR=0x1f80,
   * zeroed x87/MMX/XMM registers) so a spawned thread never inherits parent FPU. */
  if (t) {
    __asm__ volatile("fxrstor64 %0" :: "m"(t->context.fx_state) : "memory");
  }
}

static void fx_thread_user_trampoline(void *slot_ptr) {
  struct fx_spawn_args *sl = (struct fx_spawn_args *)slot_ptr;
  struct fx_spawn_args copy;
  struct task *me = task_current();
  if (!sl || !me) task_exit(CAPY_ERR_INVAL);
  uint64_t flags = fx_lock();
  copy = *sl;
  sl->used = 0u;
  fx_unlock(flags);
  me->fs_base = copy.tls_base;
  arch_sched_apply_kernel_stack(me);
  fx_write_fs_base(copy.tls_base);
  fx_reset_fpu_regs(me);
  if (copy.as) vmm_switch_address_space(copy.as);
#ifdef CAPYOS_THREADS_SMOKE
  futex_threads_smoke_emit("[threads] trampoline enter\n");
#endif
  enter_user_mode_arg(copy.rip, copy.rsp, copy.arg);
}

static void fx_write_fs_base(uint64_t base) {
  uint32_t lo = (uint32_t)(base & 0xFFFFFFFFULL);
  uint32_t hi = (uint32_t)(base >> 32);
  /* IA32_FS_BASE (0xC0000100) only; privileged GS / KERNEL_GS_BASE untouched. */
  __asm__ volatile("wrmsr" :: "c"(0xC0000100u), "a"(lo), "d"(hi) : "memory");
}

static int64_t sys_futex_impl(struct syscall_frame *f) {
  struct process *proc = process_current();
  struct task *me = task_current();
  uint32_t *uaddr = (uint32_t *)f->rdi;
  uint32_t op = (uint32_t)f->rsi;
  uint32_t val = (uint32_t)f->rdx;
  uint64_t timeout_us = f->r10;
  uint64_t key;
  if (!proc || !me || !uaddr || !proc->address_space) return CAPY_ERR_INVAL;
  if (((uintptr_t)uaddr & 3u) != 0u) return CAPY_ERR_INVAL;
  if (!vmm_user_range_accessible(proc->address_space, (uint64_t)(uintptr_t)uaddr, 4u, 0)) {
    return CAPY_ERR_FAULT;
  }
  /* Key uniquely scopes to (address space PML4, user virtual address). */
  key = (proc->address_space->pml4_phys << 16) ^ (uint64_t)(uintptr_t)uaddr;

  if (op == FUTEX_OP_WAKE) {
    uint32_t tids[16];
    uint32_t remaining = val;
    uint32_t total_woken = 0u;
    while (remaining > 0u) {
      uint32_t batch = (remaining > 16u) ? 16u : remaining;
      uint32_t n = futex_wake(key, batch, tids, 16u);
      if (n == 0u) break;
      for (uint32_t i = 0u; i < n; ++i) {
        struct task *wt = task_by_pid(tids[i]);
        if (wt) task_wake(wt);
      }
      total_woken += n;
      remaining -= n;
      if (n < batch) break;
    }
    return (int64_t)total_woken;
  }
  if (op == FUTEX_OP_WAIT) {
    uint64_t now = x64_timebase_now_us();
    uint64_t deadline = (timeout_us > 0u) ? (now + timeout_us) : 0u;
    uint32_t wait_tid = me->tid ? me->tid : me->pid;
    int slot = futex_wait_prepare(key, __atomic_load_n(uaddr, __ATOMIC_ACQUIRE),
                                  val, wait_tid, deadline);
    if (slot < 0) return (int64_t)slot;
    for (;;) {
      int st = futex_check_waiter(slot, x64_timebase_now_us());
      if (st == 1) return 0;
      if (st < 0) return (int64_t)st;
      if (timeout_us == 0u) {
        task_block(me, (void *)(uintptr_t)key);
        if (futex_check_waiter(slot, x64_timebase_now_us()) == 1) {
          task_wake(me);
          return 0;
        }
        task_yield();
      } else if (scheduler_can_sleep_current()) {
        task_sleep(1u);
      } else {
        task_yield();
      }
    }
  }
  return CAPY_ERR_NOSYS;
}

static int64_t sys_set_tls_impl(struct syscall_frame *f) {
  struct task *me = task_current();
  uint64_t base = f->rdi;
  if (!me) return CAPY_ERR_INVAL;
  if (base >= 0x0000800000000000ULL) return CAPY_ERR_INVAL; /* canonical user only */
  me->fs_base = base;
  fx_write_fs_base(base);
  return 0;
}

static int64_t sys_thread_create_impl(struct syscall_frame *f) {
  struct process *proc = process_current();
  struct task *me = task_current();
  uint64_t entry_rip = f->rdi;
  uint64_t user_rsp = f->rsi;
  uint64_t arg = f->rdx;
  uint64_t tls_base = f->r10;
  uint32_t tflags = (uint32_t)f->r8;
  uint64_t guard_va = f->r9;
  int vrc, slot_idx = -1;
  uint64_t flags;
  struct task *t;
  if (!proc || !me || !proc->address_space) return CAPY_ERR_INVAL;
  if ((tflags & ~CAPY_THREAD_FLAG_VALID_MASK) != 0u) return CAPY_ERR_FLAGS;
  if (proc->thread_count >= FUTEX_MAX_THREADS_PER_PROC) return CAPY_ERR_NOMEM;
  vrc = futex_validate_thread_args(entry_rip, user_rsp, tls_base);
  if (vrc != 0) return (int64_t)vrc;
  vrc = futex_validate_guard_page(user_rsp, guard_va);
  if (vrc != 0) return (int64_t)vrc;
  if (!vmm_user_range_accessible(proc->address_space, entry_rip, 1u, 0) ||
      !vmm_user_range_accessible(proc->address_space, user_rsp - 16u, 16u, 1)) {
    return CAPY_ERR_FAULT;
  }
  /* Optional explicit guard page must be unmapped (never writable/present). */
  if (guard_va != 0u &&
      vmm_user_range_accessible(proc->address_space, guard_va,
                                (size_t)VMM_PAGE_SIZE, 0)) {
    return CAPY_ERR_INVAL;
  }
  flags = fx_lock();
  for (size_t i = 0u; i < FX_SPAWN_SLOTS; ++i) {
    if (!g_spawn_slots[i].used) {
      g_spawn_slots[i].used = 1u;
      g_spawn_slots[i].rip = entry_rip;
      g_spawn_slots[i].rsp = user_rsp;
      g_spawn_slots[i].arg = arg;
      g_spawn_slots[i].tls_base = tls_base;
      g_spawn_slots[i].cr3 = proc->address_space->pml4_phys;
      g_spawn_slots[i].as = proc->address_space;
      slot_idx = (int)i;
      break;
    }
  }
  fx_unlock(flags);
  if (slot_idx < 0) return CAPY_ERR_AGAIN;

  t = task_create(me->name, fx_thread_user_trampoline,
                  &g_spawn_slots[slot_idx], me->priority);
  if (!t) {
    flags = fx_lock();
    g_spawn_slots[slot_idx].used = 0u;
    fx_unlock(flags);
    return CAPY_ERR_NOMEM;
  }
  if (futex_thread_rec_register(proc->pid, t->pid,
                                (uint8_t)((tflags & CAPY_THREAD_FLAG_DETACHED) != 0u)) != 0) {
    (void)task_kill(t->pid);
    flags = fx_lock();
    g_spawn_slots[slot_idx].used = 0u;
    fx_unlock(flags);
    return CAPY_ERR_NOMEM;
  }
  t->tgid = proc->pid;
  t->tid = t->pid;
  t->ppid = proc->ppid;
  t->uid = me->uid;
  t->gid = me->gid;
  t->container_id = proc->container_id;
  t->qos_tier = me->qos_tier;
  t->active_session = me->active_session;
  t->ap_eligible = 0u; /* Keep BSP until multi-vCPU guest smoke passes. */
  t->is_thread = 1u;
  t->detached = (uint8_t)((tflags & CAPY_THREAD_FLAG_DETACHED) != 0u);
  t->fs_base = tls_base;
  t->cr3 = proc->address_space->pml4_phys;
  t->context.cr3 = proc->address_space->pml4_phys;
  flags = fx_lock();
  t->group_next = proc->extra_threads;
  proc->extra_threads = t;
  proc->thread_count++;
  fx_unlock(flags);
  scheduler_add(t);
  return (int64_t)t->tid;
}

static int64_t sys_thread_exit_impl(struct syscall_frame *f) {
  struct task *me = task_current();
  int code = f ? (int)f->rdi : 0;
  if (me) {
    uint32_t tid = me->tid ? me->tid : me->pid;
    futex_remove_waiter(tid);
    if (me->is_thread && me->tgid != 0u) {
      futex_thread_rec_mark_exit(me->tgid, tid, code);
      task_unblock_channel((void *)(uintptr_t)(((uint64_t)me->tgid << 32) | tid));
    }
    task_unblock_channel((void *)me);
  }
  task_exit(code);
}

static int64_t sys_thread_join_impl(struct syscall_frame *f) {
  struct process *proc = process_current();
  struct task *me = task_current();
  uint32_t target_tid = (uint32_t)f->rdi;
  int *out_code = (int *)f->rsi;
  int exited = 0, exit_code = 0, rc;
  uint64_t wait_key;
  struct task *prev = NULL, *cur;
  uint64_t flags;
  if (!proc || !me || target_tid == 0u || target_tid == (me->tid ? me->tid : me->pid)) {
    return CAPY_ERR_INVAL;
  }
  if (out_code) {
    uint64_t ua = (uint64_t)(uintptr_t)out_code;
    if (ua >= 0x0000800000000000ULL ||
        !vmm_prepare_user_write(ua, sizeof(*out_code))) {
      return CAPY_ERR_FAULT;
    }
  }
  rc = futex_thread_rec_join_begin(proc->pid, target_tid, &exited, &exit_code);
  if (rc != 0) return (int64_t)rc;
  wait_key = ((uint64_t)proc->pid << 32) | target_tid;
  while (!exited) {
    flags = fx_lock();
    for (size_t i = 0u; i < FUTEX_THREAD_RECORDS_MAX; ++i) {
      if (g_trecs[i].used && g_trecs[i].tgid == proc->pid &&
          g_trecs[i].tid == target_tid && g_trecs[i].exited) {
        exited = 1;
        exit_code = g_trecs[i].exit_code;
        break;
      }
    }
    fx_unlock(flags);
    if (exited) break;
    task_block(me, (void *)(uintptr_t)wait_key);
    flags = fx_lock();
    for (size_t i = 0u; i < FUTEX_THREAD_RECORDS_MAX; ++i) {
      if (g_trecs[i].used && g_trecs[i].tgid == proc->pid &&
          g_trecs[i].tid == target_tid && g_trecs[i].exited) {
        exited = 1;
        exit_code = g_trecs[i].exit_code;
        break;
      }
    }
    fx_unlock(flags);
    if (exited) {
      task_wake(me);
      break;
    }
    task_yield();
  }
  if (out_code) *out_code = exit_code;
  flags = fx_lock();
  prev = NULL;
  cur = proc->extra_threads;
  while (cur && cur->tid != target_tid) {
    prev = cur;
    cur = cur->group_next;
  }
  if (cur && cur->is_thread && cur->tgid == proc->pid) {
    cur->join_done = 1u;
    if (prev) prev->group_next = cur->group_next;
    else proc->extra_threads = cur->group_next;
    cur->group_next = NULL;
  }
  if (proc->thread_count > 1u) proc->thread_count--;
  fx_unlock(flags);
  if (cur && cur->is_thread && cur->tgid == proc->pid) {
    (void)task_kill(cur->pid);
  }
  futex_thread_rec_join_finish(proc->pid, target_tid);
  return 0;
}

void syscall_futex_register(void) {
  futex_init();
  syscall_register(SYS_FUTEX, sys_futex_impl);
  syscall_register(SYS_THREAD_CREATE, sys_thread_create_impl);
  syscall_register(SYS_THREAD_EXIT, sys_thread_exit_impl);
  syscall_register(SYS_THREAD_JOIN, sys_thread_join_impl);
  syscall_register(SYS_SET_TLS, sys_set_tls_impl);
}
#else
void syscall_futex_register(void) { futex_init(); }
#endif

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

static struct futex_waiter g_waiters[FUTEX_MAX_WAITERS];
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

static void fx_thread_user_trampoline(void *slot_ptr) {
  struct fx_spawn_args *sl = (struct fx_spawn_args *)slot_ptr;
  struct fx_spawn_args copy;
  struct task *me = task_current();
  uint64_t flags = fx_lock();
  copy = *sl;
  sl->used = 0u;
  fx_unlock(flags);
  if (me) {
    me->fs_base = copy.tls_base;
    arch_sched_apply_kernel_stack(me);
  }
  fx_write_fs_base(copy.tls_base);
  if (copy.as) vmm_switch_address_space(copy.as);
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
    uint32_t n = futex_wake(key, val, tids, 16u);
    for (uint32_t i = 0u; i < n && i < 16u; ++i) {
      struct task *wt = task_by_pid(tids[i]);
      if (wt) task_wake(wt);
    }
    return (int64_t)n;
  }
  if (op == FUTEX_OP_WAIT) {
    uint64_t now = x64_timebase_now_us();
    uint64_t deadline = (timeout_us > 0u) ? (now + timeout_us) : 0u;
    int slot = futex_wait_prepare(key, __atomic_load_n(uaddr, __ATOMIC_ACQUIRE),
                                  val, me->pid, deadline);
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
      }
      task_yield();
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
  int vrc, slot_idx = -1;
  uint64_t flags;
  struct task *t;
  if (!proc || !me || !proc->address_space) return CAPY_ERR_INVAL;
  if (proc->thread_count >= FUTEX_MAX_THREADS_PER_PROC) return CAPY_ERR_NOMEM;
  vrc = futex_validate_thread_args(entry_rip, user_rsp, tls_base);
  if (vrc != 0) return (int64_t)vrc;
  if (!vmm_user_range_accessible(proc->address_space, entry_rip, 1u, 0) ||
      !vmm_user_range_accessible(proc->address_space, user_rsp - 16u, 16u, 1)) {
    return CAPY_ERR_FAULT;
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
  t->tgid = proc->pid;
  t->tid = t->pid;
  t->ppid = proc->ppid;
  t->uid = me->uid;
  t->gid = me->gid;
  t->container_id = proc->container_id;
  t->qos_tier = me->qos_tier;
  t->active_session = me->active_session;
  t->ap_eligible = 0u; /* BSP until task_current() is per-CPU */
  t->is_thread = 1u;
  t->fs_base = tls_base;
  t->cr3 = proc->address_space->pml4_phys;
  t->context.cr3 = proc->address_space->pml4_phys;
  t->group_next = proc->extra_threads;
  proc->extra_threads = t;
  proc->thread_count++;
  scheduler_add(t);
  return (int64_t)t->tid;
}

static int64_t sys_thread_exit_impl(struct syscall_frame *f) {
  struct task *me = task_current();
  if (me) {
    futex_remove_waiter(me->pid);
    task_unblock_channel((void *)me);
  }
  task_exit((int)f->rdi);
}

static int64_t sys_thread_join_impl(struct syscall_frame *f) {
  struct process *proc = process_current();
  struct task *me = task_current();
  uint32_t target_tid = (uint32_t)f->rdi;
  int *out_code = (int *)f->rsi;
  struct task *prev = NULL, *cur;
  if (!proc || !me || target_tid == 0u || target_tid == me->tid) {
    return CAPY_ERR_INVAL;
  }
  if (out_code &&
      !vmm_prepare_user_write((uint64_t)(uintptr_t)out_code, sizeof(*out_code))) {
    return CAPY_ERR_FAULT;
  }
  cur = proc->extra_threads;
  while (cur && cur->tid != target_tid) {
    prev = cur;
    cur = cur->group_next;
  }
  if (!cur || !cur->is_thread || cur->tgid != proc->pid ||
      cur->detached || cur->join_done) {
    return CAPY_ERR_INVAL;
  }
  while (cur->state != TASK_STATE_ZOMBIE && cur->state != TASK_STATE_DEAD) {
    task_block(me, (void *)cur);
    if (cur->state == TASK_STATE_ZOMBIE || cur->state == TASK_STATE_DEAD) {
      task_wake(me);
      break;
    }
    task_yield();
  }
  if (out_code) *out_code = cur->exit_code;
  cur->join_done = 1u;
  if (prev) prev->group_next = cur->group_next;
  else proc->extra_threads = cur->group_next;
  cur->group_next = NULL;
  if (proc->thread_count > 1u) proc->thread_count--;
  (void)task_kill(cur->pid);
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

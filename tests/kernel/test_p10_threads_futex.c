/* T10 (P10, Etapa 16B) — PID/TID separation, TLS isolation, multithread
 * fork/exec fail-closed rejection, 10,000 futex wake-before/during/after
 * cycles (zero lost wakeups), timeout cleanup, unmap cleanup, and already-
 * exited child reap under ASan/UBSan + LeakSanitizer. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kernel/container.h"
#include "kernel/futex.h"
#include "kernel/process.h"
#include "kernel/scheduler.h"
#include "kernel/syscall_native_abi.h"
#include "kernel/task.h"
#include "memory/pmm.h"
#include "memory/vmm.h"

extern void stub_vmm_set_active_address_space(const struct vmm_address_space *as);
extern void process_set_current(struct process *p);

void arch_sched_apply_kernel_stack(struct task *next) { (void)next; }
void x64_task_save_fpu(struct task *t) { (void)t; }
void x64_task_restore_fpu(struct task *t) { (void)t; }
int scheduler_fairness_smoke_try_latch_global(int src, int dst) {
  (void)src; (void)dst; return 0;
}
void scheduler_fairness_smoke_emit_marker(void) {}
void context_switch(struct task_context *old_ctx, struct task_context *new_ctx) {
  (void)old_ctx; (void)new_ctx;
}
int elf_validate(const uint8_t *data, size_t size) {
  (void)data; (void)size; return -1;
}
int elf_load_into_process(struct process *proc, const uint8_t *data, size_t size) {
  (void)proc; (void)data; (void)size; return -1;
}

static void setup_world(void) {
  struct pmm_region reg = { .base = 0x00400000ULL, .length = 64ULL * 1024ULL * 1024ULL, .type = 1u };
  stub_vmm_set_active_address_space(NULL);
  process_set_current(NULL);
  pmm_init(&reg, 1u);
  pmm_frame_refcount_init();
  task_system_init();
  scheduler_init(SCHED_POLICY_PRIORITY);
  process_system_init();
  container_init();
  futex_init();
}

int main(void) {
  int f = 0;
  setup_world();

  /* 1. 10,000 futex cycles: wake-before-wait, wake-during-wait, wake-after-wait. */
  for (uint32_t i = 0u; i < 10000u; ++i) {
    uint64_t key = 0x100000ULL + (i & 7u) * 4u;
    uint32_t woken_tid = 0u;
    int slot;
    /* Before wait: observed != expected -> immediate CAPY_ERR_AGAIN. */
    if (futex_wait_prepare(key, 1u, 0u, 100u + i, 0u) != CAPY_ERR_AGAIN) f++;
    /* Enqueue then wake immediately (during/after race). */
    slot = futex_wait_prepare(key, 0u, 0u, 100u + i, 0u);
    if (slot < 0) { f++; continue; }
    if (futex_wake(key, 1u, &woken_tid, 1u) != 1u || woken_tid != 100u + i) f++;
    if (futex_check_waiter(slot, 1000u) != 1) f++;
  }
  if (futex_waiter_count() != 0u) f++;

  /* 2. Timeout expiration + unmap range cleanup + explicit TID removal. */
  {
    int s1 = futex_wait_prepare(0x2000ULL, 0u, 0u, 11u, 500u);
    int s2 = futex_wait_prepare(0x3000ULL, 0u, 0u, 12u, 0u);
    int s3 = futex_wait_prepare(0x3004ULL, 0u, 0u, 13u, 0u);
    if (s1 < 0 || s2 < 0 || s3 < 0) f++;
    if (futex_check_waiter(s1, 499u) != 0) f++;
    if (futex_check_waiter(s1, 500u) != CAPY_ERR_TIMEDOUT) f++;
    if (futex_cleanup_range(0x3000ULL, 0x3004ULL) != 1u) f++;
    futex_remove_waiter(13u);
    if (futex_waiter_count() != 0u) f++;
  }

  /* 3. PID vs TID separation, independent TLS fs_base, multithread fork/exec fail-closed. */
  {
    struct process *p = process_create_root("mt-proc", 1000, 1000);
    struct task *t[3];
    if (!p || !p->main_thread || p->thread_count != 1u) {
      f++;
    } else {
      if (p->main_thread->tgid != p->pid) f++;
      p->main_thread->fs_base = 0x70001000ULL;
      for (int i = 0; i < 3; ++i) {
        t[i] = task_create("worker", NULL, NULL, TASK_PRIORITY_NORMAL);
        if (!t[i]) { f++; break; }
        t[i]->tgid = p->pid;
        t[i]->is_thread = 1u;
        t[i]->fs_base = 0x70002000ULL + (uint64_t)i * 0x1000ULL;
        t[i]->group_next = p->extra_threads;
        p->extra_threads = t[i];
        p->thread_count++;
      }
      if (p->thread_count != 4u) f++;
      /* Distinct TIDs sharing same TGID and distinct TLS bases. */
      if (t[0]->tid == t[1]->tid || t[1]->tid == t[2]->tid) f++;
      if (t[0]->tgid != p->pid || t[2]->tgid != p->pid) f++;
      if (t[0]->fs_base == t[1]->fs_base || t[0]->fs_base == p->main_thread->fs_base) f++;
      /* P10b: process_current() resolves child threads via tgid. */
      task_set_current(t[1]);
      if (process_current() != p) f++;
      task_set_current(NULL);
      /* Fork and exec MUST fail closed while thread_count > 1. */
      if (process_fork(p) != NULL) f++;
      {
        uint32_t dummy = 0u;
        if (process_exec_replace_stream(p, (const struct elf_reader *)&dummy, NULL) == 0) f++;
      }
      process_destroy(p);
      if (p->state != PROC_STATE_UNUSED || p->thread_count != 0u) f++;
    }
  }

  /* 4. Already-zombie child is reaped cleanly without blocking. */
  {
    struct process *c = process_create_root("done-child", 1000, 1000);
    int st = -1;
    if (!c) {
      f++;
    } else {
      uint32_t cid = c->pid;
      c->exit_code = 42;
      c->state = PROC_STATE_ZOMBIE;
      if (process_wait(cid, &st) != 0 || st != 42) f++;
      if (process_by_pid(cid) != NULL) f++;
    }
  }

  /* 5. P10b: thread clone argument validator enforces canonical user & alignment. */
  if (futex_validate_thread_args(0x00401000ULL, 0x00500000ULL, 0x00600000ULL) != 0) f++;
  if (futex_validate_thread_args(0u, 0x00500000ULL, 0u) == 0) f++;
  if (futex_validate_thread_args(0xFFFF800000001000ULL, 0x00500000ULL, 0u) == 0) f++;
  if (futex_validate_thread_args(0x00401000ULL, 0x00500008ULL, 0u) == 0) f++; /* misaligned */
  if (futex_validate_thread_args(0x00401000ULL, 2048u, 0u) == 0) f++;
  if (futex_validate_thread_args(0x00401000ULL, 0x00500000ULL, 0xFFFF800000000000ULL) == 0) f++;

  /* 6. P10b: guard page validator rejects overlap, unaligned, and kernel VAs. */
  if (futex_validate_guard_page(0x00500000ULL, 0u) != 0) f++;
  if (futex_validate_guard_page(0x00500000ULL, 0x004FE000ULL) != 0) f++;
  if (futex_validate_guard_page(0x00500000ULL, 0x004FF000ULL) == 0) f++; /* overlaps [rsp-16,rsp) */
  if (futex_validate_guard_page(0x00500000ULL, 0x004FE100ULL) == 0) f++; /* unaligned */
  if (futex_validate_guard_page(0x00500000ULL, 0xFFFF800000000000ULL) == 0) f++;

  /* 7. P10b: detached exit-record table survives zombie reap, blocks double-join,
   *    cleans detached threads and process-exit orphans without leaks. */
  {
    int exited = 0, code = 0;
    futex_thread_rec_reset();
    if (futex_thread_rec_register(50u, 51u, 0u) != 0) f++;
    if (futex_thread_rec_register(50u, 52u, 1u) != 0) f++; /* detached */
    if (futex_thread_rec_register(50u, 53u, 0u) != 0) f++;
    if (futex_thread_rec_count() != 3u) f++;
    /* Detached thread clears itself immediately on exit; join refused. */
    futex_thread_rec_mark_exit(50u, 52u, 7);
    if (futex_thread_rec_join_begin(50u, 52u, &exited, &code) == 0) f++;
    if (futex_thread_rec_count() != 2u) f++;
    /* Joinable thread records exit_code even after task slot would be reaped. */
    futex_thread_rec_mark_exit(50u, 51u, 99);
    if (futex_thread_rec_join_begin(50u, 51u, &exited, &code) != 0 ||
        !exited || code != 99) f++;
    /* Double-join refused while joining. */
    if (futex_thread_rec_join_begin(50u, 51u, &exited, &code) == 0) f++;
    futex_thread_rec_join_finish(50u, 51u);
    if (futex_thread_rec_join_begin(50u, 51u, &exited, &code) != CAPY_ERR_STALE) f++;
    /* Process exit cleans remaining thread records & waiters. */
    if (futex_wait_prepare(0x9000ULL, 0u, 0u, 53u, 0u) < 0) f++;
    futex_thread_rec_on_process_exit(50u);
    if (futex_thread_rec_count() != 0u || futex_waiter_count() != 0u) f++;
  }

  /* 8. Batched futex_wake (>16 waiters) drains all waiters without stranding. */
  {
    uint64_t bkey = 0xCAFE0000ULL;
    int slots[20];
    uint32_t tids[16];
    uint32_t total_woken = 0u;
    uint32_t remaining = 20u;
    for (uint32_t i = 0u; i < 20u; ++i) {
      slots[i] = futex_wait_prepare(bkey, 0u, 0u, 500u + i, 0u);
      if (slots[i] < 0) f++;
    }
    while (remaining > 0u) {
      uint32_t batch = (remaining > 16u) ? 16u : remaining;
      uint32_t n = futex_wake(bkey, batch, tids, 16u);
      if (n == 0u) break;
      total_woken += n;
      remaining -= n;
      if (n < batch) break;
    }
    if (total_woken != 20u) f++;
    for (uint32_t i = 0u; i < 20u; ++i) {
      if (slots[i] >= 0 && futex_check_waiter(slots[i], 1000u) != 1) f++;
    }
    if (futex_waiter_count() != 0u) f++;
  }

  /* 9. Wave 16: multi-waiter futex timeout/wake stress (64 waiters across 4 keys). */
  {
    enum { STRESS_N = 64 };
    int slots[STRESS_N];
    uint32_t tids[16];
    uint32_t woken_total = 0u;
    uint32_t timed_total = 0u;
    for (uint32_t i = 0u; i < STRESS_N; ++i) {
      uint64_t k = 0xBEEF0000ULL + (uint64_t)(i & 3u) * 8u;
      /* Even indices get a short deadline (250 us); odd get longer (5000 us). */
      uint64_t dl = (i & 1u) ? 5000u : 250u;
      slots[i] = futex_wait_prepare(k, 0u, 0u, 1000u + i, dl);
      if (slots[i] < 0) f++;
    }
    if (futex_waiter_count() != STRESS_N) f++;
    /* Wake 8 per key in batches; remaining waiters must expire cleanly at t=5000. */
    for (uint32_t k_idx = 0u; k_idx < 4u; ++k_idx) {
      uint64_t k = 0xBEEF0000ULL + (uint64_t)k_idx * 8u;
      uint32_t n = futex_wake(k, 8u, tids, 16u);
      woken_total += n;
    }
    for (uint32_t i = 0u; i < STRESS_N; ++i) {
      if (slots[i] >= 0) {
        int rc = futex_check_waiter(slots[i], 5000u);
        if (rc == 1) { /* accounted in woken_total */ }
        else if (rc == CAPY_ERR_TIMEDOUT) timed_total++;
        else f++;
      }
    }
    if (woken_total != 32u || timed_total != 32u) f++;
    if (futex_waiter_count() != 0u) f++;
  }

  printf("[test_p10_threads_futex] failures=%d\n", f);
  return f ? 1 : 0;
}

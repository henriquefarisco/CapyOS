#pragma GCC optimize("O0")
#include "kernel/scheduler.h"
#include "kernel/irq_spinlock.h"
#include "kernel/scheduler_smoke.h"
#include "kernel/task.h"
#include "kernel/arch_sched_hooks.h"
#include <stddef.h>
#ifndef UNIT_TEST
#include "kernel/scheduler_work.h"
#include "kernel/container.h"
#endif
#ifdef CAPYOS_FP_TIMER_SMOKE
#include "drivers/serial/serial_com1.h"
#include "drivers/io.h"
static unsigned fp_timer_preemptions;
#endif

#ifdef CAPYOS_THREAD_CRASH_SURVIVES_SMOKE
#include "kernel/thread_crash_smoke.h"
#endif

static struct task *run_queue_head = NULL;
static struct task *run_queue_tail = NULL;
static struct irq_spinlock g_sched_lock = IRQ_SPINLOCK_INIT;
static struct task *idle_task = NULL;
static enum scheduler_policy current_policy = SCHED_POLICY_COOPERATIVE;
static struct scheduler_stats stats;
static int sched_running = 0;
/* Etapa 7 / Slice 7.5 (alpha.309): preempt guard. While the count is
 * non-zero, scheduler_tick still does its cheap bookkeeping (total_ticks,
 * sleeper wake-ups) but DEFERS the two actions that hand shared kernel
 * state to another execution context mid-operation: IRQ-context zombie
 * reaping (task_kill -> process_destroy -> teardown observers, e.g. the
 * gfx observer destroying compositor windows) and quantum-exhaustion
 * preemption (context_switch out of the running task). The desktop
 * runtime brackets each frame with this guard so the compositor/window
 * table is never mutated by a ring-3 gfx process (or a reaper) while the
 * frame walk is mid-flight -- the VMware field crash of alpha.308 ("solid
 * wallpaper" hang when the graphical browser spawned into a live session)
 * was exactly that interleaving. Voluntary switches (task_yield,
 * task_sleep) are unaffected: the guarded task chooses its own safe
 * points. Single-CPU: only the guarded task mutates the counter; the tick
 * IRQ merely reads it (aligned u32 -> atomic on x86). */
static volatile uint32_t preempt_disable_count = 0;

void scheduler_preempt_disable(void) { preempt_disable_count++; }

void scheduler_preempt_enable(void) {
  if (preempt_disable_count > 0u) preempt_disable_count--;
}

int scheduler_preempt_disabled(void) {
  return preempt_disable_count != 0u;
}
#ifdef CAPYOS_SCHEDULER_FAIRNESS_SMOKE
static int fairness_smoke_helpers_started = 0;
#endif

/* SCHED_DEFAULT_QUANTUM is defined in include/kernel/scheduler.h so that
 * task_create() can reuse the same constant when initialising
 * quantum_remaining (M4 phase 8a). */

extern void context_switch(struct task_context *old, struct task_context *new_ctx);
extern void task_set_current(struct task *t);

void scheduler_init(enum scheduler_policy policy) {
  uint64_t flags = irq_spin_lock(&g_sched_lock);
  run_queue_head = NULL;
  run_queue_tail = NULL;
  idle_task = NULL;
  current_policy = policy;
  stats.total_switches = 0;
  stats.total_ticks = 0;
  stats.idle_ticks = 0;
  stats.runnable_count = 0;
  stats.blocked_count = 0;
  stats.sleeping_count = 0;
  sched_running = 0;
#ifdef CAPYOS_SCHEDULER_FAIRNESS_SMOKE
  fairness_smoke_helpers_started = 0;
#endif
  irq_spin_unlock(&g_sched_lock, flags);
}

static inline uint64_t sched_irq_save_disable(void) {
  return irq_spin_lock(&g_sched_lock);
}

static inline void sched_irq_restore(uint64_t flags) {
  irq_spin_unlock(&g_sched_lock, flags);
}

static void idle_entry(void *arg) {
  (void)arg;
  for (;;) {
#if defined(UNIT_TEST) || !defined(__x86_64__)
    /* Host build cannot emit `hlt`. The idle entry is never called by
     * unit tests; this break stops the otherwise infinite loop should
     * a misuse ever invoke it. */
    break;
#else
    __asm__ volatile("hlt");
#endif
  }
}

void scheduler_add(struct task *t) {
  uint64_t flags;
  if (!t) return;
  flags = sched_irq_save_disable();
  t->next = NULL;
  t->prev = run_queue_tail;
  if (run_queue_tail) {
    run_queue_tail->next = t;
  } else {
    run_queue_head = t;
  }
  run_queue_tail = t;
  sched_irq_restore(flags);
}

void scheduler_remove(struct task *t) {
  uint64_t flags;
  struct task *cursor = NULL;
  if (!t) return;
  flags = sched_irq_save_disable();
  for (cursor = run_queue_head; cursor; cursor = cursor->next) {
    if (cursor == t) break;
  }
  if (!cursor) {
    t->next = NULL;
    t->prev = NULL;
    sched_irq_restore(flags);
    return;
  }
  if (t->prev) t->prev->next = t->next;
  else run_queue_head = t->next;
  if (t->next) t->next->prev = t->prev;
  else run_queue_tail = t->prev;
  t->next = NULL;
  t->prev = NULL;
  sched_irq_restore(flags);
}

static int task_outranks(const struct task *cand, const struct task *best) {
  if (!cand) return 0;
  if (!best) return 1;
  if (cand->qos_tier != best->qos_tier) return cand->qos_tier < best->qos_tier;
  return cand->priority > best->priority;
}

struct task *scheduler_pick_next(void) {
  struct task *best = NULL;

  if (current_policy == SCHED_POLICY_PRIORITY) {
    for (struct task *t = run_queue_head; t; t = t->next) {
      if (t->state == TASK_STATE_READY && task_outranks(t, best)) {
        best = t;
      }
    }
  } else {
    for (struct task *t = run_queue_head; t; t = t->next) {
      if (t->state == TASK_STATE_READY) {
        best = t;
        break;
      }
    }
  }

  return best ? best : idle_task;
}

static struct task *scheduler_pick_next_after(struct task *current) {
  struct task *t = NULL;
  if (!current) return scheduler_pick_next();
  for (t = current->next; t; t = t->next) {
    if (t->state == TASK_STATE_READY) return t;
  }
  for (t = run_queue_head; t && t != current; t = t->next) {
    if (t->state == TASK_STATE_READY) return t;
  }
  return idle_task;
}

static struct task *scheduler_pick_priority_after(struct task *current) {
  struct task *best = NULL;
  struct task *t = NULL;
  if (!current) return scheduler_pick_next();
  for (t = current->next; t; t = t->next) {
    if (t->state != TASK_STATE_READY) continue;
    if (task_outranks(t, best)) best = t;
  }
  for (t = run_queue_head; t && t != current; t = t->next) {
    if (t->state != TASK_STATE_READY) continue;
    if (task_outranks(t, best)) best = t;
  }
  return best ? best : idle_task;
}

static struct task *scheduler_pick_next_for_current(struct task *current) {
  if (current_policy == SCHED_POLICY_PRIORITY) {
    return scheduler_pick_priority_after(current);
  }
  return scheduler_pick_next_after(current);
}

#ifndef UNIT_TEST
static struct task *pick_ap_client(struct task *current,
                                   struct task *next) {
  static size_t cursor;
  if (!current || current->priority != TASK_PRIORITY_HIGH ||
      (next && next->priority == TASK_PRIORITY_REALTIME)) return next;
  /* A high-priority thread giving up the BSP can service a user task's
   * kernel boundary. Rotate so several AP clients can make progress. */
  for (size_t i = 0; i < TASK_MAX_COUNT; ++i) {
    cursor = (cursor + 1u) % TASK_MAX_COUNT;
    struct task *task = task_at_index(cursor);
    if (task != current && task->state == TASK_STATE_READY && task->ap_eligible &&
        !container_is_throttled(task->container_id))
      return task;
  }
  return next;
}

static void collect_user_tasks(void) {
  for (struct task *t = run_queue_head; t; t = t->next) {
    if (t->state == TASK_STATE_ON_AP && scheduler_work_user_returned(t))
      t->state = TASK_STATE_READY;
  }
}
#endif

static void schedule(int voluntary) {
#ifdef UNIT_TEST
  (void)voluntary;
#endif
  uint64_t flags = sched_irq_save_disable();
  struct task *current = task_current();
#ifndef UNIT_TEST
  collect_user_tasks();
  for (struct task *t = run_queue_head; t; t = t->next) {
    if (t != current && t->state == TASK_STATE_READY && t->ap_user_boundary &&
        !container_is_throttled(t->container_id))
      (void)scheduler_work_dispatch_user(t);
  }
#endif
  struct task *next = scheduler_pick_next_for_current(current);
#ifndef UNIT_TEST
  if (voluntary) next = pick_ap_client(current, next);
#endif

  if (!next || next == current) {
    sched_irq_restore(flags);
    return;
  }

  if (current && current->state == TASK_STATE_RUNNING) {
    current->state = TASK_STATE_READY;
  }

  next->state = TASK_STATE_RUNNING;
  next->ap_user_boundary = 0;
  task_set_current(next);
  stats.total_switches++;
  if (current &&
      scheduler_fairness_smoke_try_latch_global(current->pid, next->pid)) {
    scheduler_fairness_smoke_emit_marker();
  }

  if (next == idle_task) {
    stats.idle_ticks++;
  }

  /* M4 phase 8f.2: arch-side preparation for `next`. On x86_64 this
   * updates IA32_GS_BASE-backed cpu_local.kernel_rsp AND the TSS
   * RSP0 to point at the new task's per-task kernel stack so any
   * subsequent syscall or IRQ from ring 3 lands on the right
   * stack. The host stub in tests/stub_arch_sched_hooks.c records
   * the call so test_context_switch can lock the contract. */
  arch_sched_apply_kernel_stack(next);

  /* Release sched_lock before context_switch (new tasks enter
   * task_entry_trampoline and never return here). Keep IRQs masked until
   * context_switch completes. */
  irq_spin_release_keep_irq(&g_sched_lock);
  if (current) {
    context_switch(&current->context, &next->context);
  }
  irq_spin_restore_flags(flags);
}

/* The syscall result and user FP image are already on the kernel stack
 * when this call yields. The next dispatch may resume the return on an AP. */
void scheduler_user_boundary(void) {
  struct task *current = task_current();
  if (!current || !current->ap_eligible || scheduler_preempt_disabled()) return;
  current->ap_user_boundary = 1;
  scheduler_yield();
  current->ap_user_boundary = 0;
}

void scheduler_yield(void) {
  if (!sched_running) return;
  schedule(1);
}

#ifdef CAPYOS_SCHEDULER_FAIRNESS_SMOKE
static void fairness_smoke_helper_entry(void *arg) {
  (void)arg;
  for (;;) scheduler_yield();
}

static void fairness_smoke_maybe_start_helpers(void) {
  struct task *a = NULL;
  struct task *b = NULL;
  if (fairness_smoke_helpers_started || !task_current()) return;
  a = task_create_kernel("sched-fair-1", fairness_smoke_helper_entry, NULL);
  b = task_create_kernel("sched-fair-2", fairness_smoke_helper_entry, NULL);
  if (!a || !b) {
    if (a) task_kill(a->pid);
    if (b) task_kill(b->pid);
    return;
  }
  scheduler_add(a);
  scheduler_add(b);
  fairness_smoke_helpers_started = 1;
}
#endif

void scheduler_block_current(void *channel) {
  uint64_t flags = sched_irq_save_disable();
  struct task *current = task_current();
  if (!current) {
    sched_irq_restore(flags);
    return;
  }
  current->state = TASK_STATE_BLOCKED;
  current->wait_channel = channel;
  stats.blocked_count++;
  irq_spin_release_keep_irq(&g_sched_lock);
  schedule(0);
  irq_spin_restore_flags(flags);
}

void scheduler_unblock(void *channel) {
  uint64_t flags = sched_irq_save_disable();
  for (struct task *t = run_queue_head; t; t = t->next) {
    if (t->state == TASK_STATE_BLOCKED && t->wait_channel == channel) {
      t->state = TASK_STATE_READY;
      t->wait_channel = NULL;
      if (stats.blocked_count > 0) stats.blocked_count--;
    }
  }
  sched_irq_restore(flags);
}

void scheduler_sleep_current(uint64_t ticks) {
  uint64_t flags = sched_irq_save_disable();
  struct task *current = task_current();
  if (!current) {
    sched_irq_restore(flags);
    return;
  }
  current->state = TASK_STATE_SLEEPING;
  current->wake_tick = stats.total_ticks + ticks;
  stats.sleeping_count++;
  irq_spin_release_keep_irq(&g_sched_lock);
  schedule(0);
  irq_spin_restore_flags(flags);
}

void scheduler_tick(void) {
  uint32_t dead_pids[16];
  size_t dead_n = 0u;
  uint64_t tick_now;
  uint64_t sleep_ticks = 0u;
  int do_schedule = 0;
  uint64_t flags = sched_irq_save_disable();
  stats.total_ticks++;
  tick_now = stats.total_ticks;

#ifdef CAPYOS_THREAD_CRASH_SURVIVES_SMOKE
  int emit_crash_marker = thread_crash_smoke_try_latch_tick_global();
#endif

  for (struct task *t = run_queue_head; t; t = t->next) {
    if (t->state == TASK_STATE_SLEEPING && t->wake_tick <= tick_now) {
      t->state = TASK_STATE_READY;
      t->wake_tick = 0;
      if (stats.sleeping_count > 0) stats.sleeping_count--;
    }
  }

  /* Guard held: skip zombie reaping and preemption for this tick. */
  if (preempt_disable_count != 0u) {
    sched_irq_restore(flags);
#ifndef UNIT_TEST
    container_note_tick(tick_now);
#endif
#ifdef CAPYOS_THREAD_CRASH_SURVIVES_SMOKE
    if (emit_crash_marker) thread_crash_smoke_emit_marker();
#endif
    return;
  }

  /* Collect zombies while holding sched_lock; call task_kill OUTSIDE
   * sched_lock to preserve lock hierarchy task_lock -> sched_lock. */
  {
    struct task *cur = task_current();
    for (struct task *t = run_queue_head; t && dead_n < 16u; t = t->next) {
      if ((t->state == TASK_STATE_ZOMBIE || t->state == TASK_STATE_DEAD) &&
          t != cur && (!t->is_thread || t->detached || t->join_done)) {
        dead_pids[dead_n++] = t->pid;
      }
    }
  }
  sched_irq_restore(flags);

#ifndef UNIT_TEST
  container_note_tick(tick_now);
#endif
#ifdef CAPYOS_THREAD_CRASH_SURVIVES_SMOKE
  if (emit_crash_marker) thread_crash_smoke_emit_marker();
#endif
  for (size_t k = 0u; k < dead_n; ++k) (void)task_kill(dead_pids[k]);

  flags = sched_irq_save_disable();
  uint32_t runnable = 0;
  for (struct task *t = run_queue_head; t; t = t->next) {
    if (t->state == TASK_STATE_READY || t->state == TASK_STATE_RUNNING)
      runnable++;
  }
  stats.runnable_count = runnable;

  if (current_policy != SCHED_POLICY_COOPERATIVE) {
    struct task *current = task_current();
    if (current && current->state == TASK_STATE_RUNNING && current != idle_task) {
#ifndef UNIT_TEST
      uint32_t cid = current->container_id;
#endif
      if (current->cpu_quota_ticks > 0u &&
          current->cpu_window_ticks > current->cpu_quota_ticks) {
        if (current->cpu_window_start == 0u ||
            stats.total_ticks >=
                current->cpu_window_start + current->cpu_window_ticks) {
          current->cpu_window_start = stats.total_ticks;
          current->cpu_used_ticks = 0u;
        }
        current->cpu_used_ticks++;
        if (current->cpu_used_ticks >= current->cpu_quota_ticks) {
          int can_sleep = 0;
          if (sched_running && stats.total_ticks != 0) {
            for (struct task *t = run_queue_head; t; t = t->next) {
              if (t != current && t->state == TASK_STATE_READY) { can_sleep = 1; break; }
            }
            if (!can_sleep && idle_task) can_sleep = 1;
          }
          if (can_sleep) {
            uint64_t end_tick =
                current->cpu_window_start + current->cpu_window_ticks;
            sleep_ticks = (end_tick > stats.total_ticks)
                              ? (end_tick - stats.total_ticks)
                              : 1u;
            current->quantum_remaining = current->quantum_ticks;
          }
        }
      }
      if (sleep_ticks == 0u) {
        if (current->quantum_remaining > 0) current->quantum_remaining--;
        if (current->quantum_remaining == 0) {
          current->quantum_remaining = current->quantum_ticks;
#ifdef CAPYOS_FP_TIMER_SMOKE
          if (runnable == 2 && ++fp_timer_preemptions == 128u) {
            const char *marker = "[fp-timer] quantum-expirations=128\n";
            for (const char *p = marker; *p; ++p) outb(0xe9, (uint8_t)*p);
            com1_puts(marker);
          }
#endif
          do_schedule = 1;
        } else if (current_policy == SCHED_POLICY_PRIORITY) {
          for (struct task *t = run_queue_head; t; t = t->next) {
            if (t->state == TASK_STATE_READY && t->priority > current->priority) {
              current->quantum_remaining = current->quantum_ticks;
              do_schedule = 1;
              break;
            }
          }
        }
      }
      sched_irq_restore(flags);
#ifndef UNIT_TEST
      (void)container_account_cpu_tick(cid, 0);
#endif
      if (sleep_ticks > 0u) {
        scheduler_sleep_current(sleep_ticks);
      } else if (do_schedule) {
        schedule(0);
      }
      return;
    }
    do_schedule = 1;
  }
  sched_irq_restore(flags);
  if (do_schedule) schedule(0);
}

void scheduler_set_running(int running) {
  uint64_t flags = sched_irq_save_disable();
  sched_running = running ? 1 : 0;
  sched_irq_restore(flags);
#ifdef CAPYOS_SCHEDULER_FAIRNESS_SMOKE
  if (running) fairness_smoke_maybe_start_helpers();
#endif
#ifdef CAPYOS_THREAD_CRASH_SURVIVES_SMOKE
  if (running) thread_crash_smoke_maybe_start_helper();
#endif
}

void scheduler_set_policy(enum scheduler_policy policy) {
  uint64_t flags = sched_irq_save_disable();
  current_policy = policy;
  sched_irq_restore(flags);
}

void scheduler_stats_get(struct scheduler_stats *out) {
  if (!out) return;
  uint64_t flags = sched_irq_save_disable();
  *out = stats;
  sched_irq_restore(flags);
}

int scheduler_running(void) {
  uint64_t flags = sched_irq_save_disable();
  int r = sched_running;
  sched_irq_restore(flags);
  return r;
}

int scheduler_can_sleep_current(void) {
  uint64_t flags = sched_irq_save_disable();
  struct task *current = task_current();
  int ok = 0;
  if (sched_running && current && stats.total_ticks != 0 &&
      current->state == TASK_STATE_RUNNING) {
    for (struct task *t = run_queue_head; t; t = t->next) {
      if (t != current && t->state == TASK_STATE_READY) { ok = 1; break; }
    }
    if (!ok && idle_task && current_policy != SCHED_POLICY_COOPERATIVE) ok = 1;
  }
  sched_irq_restore(flags);
  return ok;
}

void scheduler_start(void) {
  idle_task = task_create_kernel("idle", idle_entry, NULL);
  if (idle_task) {
    idle_task->priority = TASK_PRIORITY_IDLE;
    scheduler_add(idle_task);
  }

  sched_running = 1;

  struct task *first = scheduler_pick_next();
  if (first) {
    first->state = TASK_STATE_RUNNING;
    task_set_current(first);
  }

  for (;;) {
#if defined(UNIT_TEST) || !defined(__x86_64__)
    /* Host build cannot emit `hlt`. scheduler_start is declared noreturn
     * and is never called by unit tests; a plain infinite loop preserves
     * the noreturn contract without requiring an x86 instruction. */
    ;
#else
    __asm__ volatile("hlt");
#endif
  }
}

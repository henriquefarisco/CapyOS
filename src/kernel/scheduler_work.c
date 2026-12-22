#include "kernel/scheduler_work.h"

#include "arch/x86_64/apic.h"
#include "arch/x86_64/cpu_local.h"
#include "arch/x86_64/smp.h"
#include "kernel/scheduler.h"
#include "kernel/container.h"
#include "kernel/arch_sched_hooks.h"
#include "memory/vmm.h"

enum work_state { WORK_UNUSED, WORK_QUEUED, WORK_RUNNING, WORK_FINISHED, WORK_DONE };

struct work_cpu {
  struct scheduler_work *head, *tail;
  struct scheduler_work *current;
  struct task_context dispatch;
  struct scheduler_work_stats stats;
  unsigned pending;
};

static struct work_cpu queues[SMP_MAX_CPUS];
static struct scheduler_work users[TASK_MAX_COUNT];
static unsigned online = 1;
static unsigned migrations;
static int suspended;
static unsigned char queue_lock;

extern void context_switch(struct task_context *old, struct task_context *next);

static inline uint64_t irq_disable(void) {
  uint64_t flags;
  __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags) :: "memory");
  return flags;
}

static inline void irq_restore(uint64_t flags) {
  if (flags & 0x200u) __asm__ volatile("sti" ::: "memory");
}

static uint64_t lock_queues(void) {
  uint64_t flags = irq_disable();
  while (__atomic_test_and_set(&queue_lock, __ATOMIC_ACQUIRE))
    __asm__ volatile("pause");
  return flags;
}

static void unlock_queues(uint64_t flags) {
  __atomic_clear(&queue_lock, __ATOMIC_RELEASE);
  irq_restore(flags);
}

static void enqueue(struct work_cpu *cpu, struct scheduler_work *work) {
  work->next = NULL;
  if (!cpu->head || work->priority_tier < cpu->head->priority_tier) {
    work->next = cpu->head;
    cpu->head = work;
    if (!cpu->tail) cpu->tail = work;
  } else {
    struct scheduler_work *prev = cpu->head;
    while (prev->next && prev->next->priority_tier <= work->priority_tier) {
      prev = prev->next;
    }
    work->next = prev->next;
    prev->next = work;
    if (!work->next) cpu->tail = work;
  }
  ++cpu->pending;
}

static struct scheduler_work *dequeue(struct work_cpu *cpu) {
  struct scheduler_work *work = cpu->head;
  cpu->head = work->next;
  if (!cpu->head) cpu->tail = NULL;
  work->next = NULL;
  --cpu->pending;
  return work;
}

static struct scheduler_work *take_work(unsigned cpu) {
  if (queues[cpu].head) return dequeue(&queues[cpu]);
  if (cpu == 0) return NULL;
  unsigned busiest = cpu;
  for (unsigned i = 1; i < SMP_MAX_CPUS; ++i) {
    if (queues[i].pending > queues[busiest].pending) busiest = i;
  }
  if (busiest == cpu) return NULL;
  ++migrations;
  return dequeue(&queues[busiest]);
}

unsigned scheduler_work_cpu(void) { return cpu_local_index(); }

static void switch_to_dispatch(int finished) {
  unsigned index = scheduler_work_cpu();
  struct work_cpu *cpu = &queues[index];
  struct scheduler_work *work = cpu->current;
  if (!work) return;
  if (finished) __atomic_store_n(&work->state, WORK_FINISHED, __ATOMIC_RELAXED);
  struct task_context *context = work->user_task ? &work->user_task->context : &work->context;
  context_switch(context, &cpu->dispatch);
}

static void __attribute__((used, noreturn)) work_entry(void) {
  struct scheduler_work *work = queues[scheduler_work_cpu()].current;
  work->entry(work->argument);
  (void)irq_disable();
  switch_to_dispatch(1);
  __builtin_unreachable();
}

static void __attribute__((naked)) work_trampoline(void) {
  /* IRETQ enters with a 16-byte aligned stack, then CALL sets up SysV. */
  __asm__ volatile("call work_entry; ud2");
}

static unsigned least_loaded_ap(void) {
  unsigned target = 0;
  unsigned lightest = UINT32_MAX;
  for (unsigned i = 1; i < SMP_MAX_CPUS; ++i) {
    if (!(online & (1u << i))) continue;
    unsigned load = queues[i].pending + (queues[i].current != NULL);
    if (load >= lightest) continue;
    target = i;
    lightest = load;
  }
  return target;
}

static struct scheduler_work *user_work(const struct task *task) {
  return &users[task - task_at_index(0)];
}

int scheduler_work_dispatch_user(struct task *task) {
  uint64_t flags = lock_queues();
  unsigned cpu = suspended ? 0 : least_loaded_ap();
  if (!cpu) {
    unlock_queues(flags);
    return -1;
  }
  struct scheduler_work *work = user_work(task);
  work->user_task = task;
  work->cancel_user = 0;
  work->priority_tier = (uint8_t)(task->qos_tier <= 3u ? task->qos_tier : 2u);
  __atomic_store_n(&work->state, WORK_QUEUED, __ATOMIC_RELAXED);
  task->state = TASK_STATE_ON_AP;
  task->ap_user_boundary = 0;
  enqueue(&queues[cpu], work);
  unlock_queues(flags);
  (void)smp_wake_cpu(cpu);
  return 0;
}

int scheduler_work_user_returned(const struct task *task) {
  return scheduler_work_done(user_work(task));
}

void scheduler_work_cancel_user(struct task *task) {
  struct scheduler_work *work = user_work(task);
  uint64_t flags = lock_queues();
  __atomic_store_n(&work->cancel_user, 1, __ATOMIC_RELAXED);
  for (unsigned cpu = 1; cpu < SMP_MAX_CPUS; ++cpu) {
    struct work_cpu *queue = &queues[cpu];
    struct scheduler_work *prev = NULL;
    for (struct scheduler_work *w = queue->head; w; prev = w, w = w->next) {
      if (w != work) continue;
      if (prev) prev->next = w->next;
      else queue->head = w->next;
      if (queue->tail == w) queue->tail = prev;
      --queue->pending;
      __atomic_store_n(&work->state, WORK_DONE, __ATOMIC_RELEASE);
      break;
    }
  }
  unlock_queues(flags);
  /* An active AP returns from its syscall, exception or local timer with
   * interrupts masked. Completion is published after restoring kernel CR3. */
  while (!scheduler_work_user_returned(task)) __asm__ volatile("pause");
}

void scheduler_work_return_user_to_bsp(void) {
  unsigned cpu = scheduler_work_cpu();
  struct scheduler_work *work = queues[cpu].current;
  if (cpu && work && work->user_task) switch_to_dispatch(1);
}

static int submit_with_tier(struct scheduler_work *work, void *stack,
                            task_entry_fn entry, void *argument,
                            int requested_cpu, uint8_t priority_tier) {
  if (!work || !stack || !entry) return -1;
  uint64_t flags = lock_queues();
  unsigned state = __atomic_load_n(&work->state, __ATOMIC_ACQUIRE);
  if (suspended || (requested_cpu < 0 && online == 1u) ||
      (state != WORK_UNUSED && state != WORK_DONE)) {
    unlock_queues(flags);
    return -1;
  }

  work->context = (struct task_context){0};
  work->context.rsp = ((uintptr_t)stack + SCHED_WORK_STACK_BYTES) & ~(uintptr_t)15u;
  work->context.rip = (uintptr_t)work_trampoline;
  work->context.rflags = 0x202;
  work->context.fx_state[0] = 0x7f;
  work->context.fx_state[1] = 0x03;
  work->context.fx_state[24] = 0x80;
  work->context.fx_state[25] = 0x1f;
  work->entry = entry;
  work->argument = argument;
  work->priority_tier = priority_tier <= 3u ? priority_tier : 2u;
  __atomic_store_n(&work->state, WORK_QUEUED, __ATOMIC_RELAXED);

  /* Keep desktop and device work on CPU 0 unless routed explicitly. */
  unsigned target = requested_cpu < 0 ? least_loaded_ap() : (unsigned)requested_cpu;
  if (!(online & (1u << target))) target = 0;
  enqueue(&queues[target], work);
  unlock_queues(flags);
  if (target) (void)smp_wake_cpu(target);
  return 0;
}

static int submit(struct scheduler_work *work, void *stack,
                  task_entry_fn entry, void *argument, int requested_cpu) {
  return submit_with_tier(work, stack, entry, argument, requested_cpu, 2u);
}

int scheduler_work_submit(struct scheduler_work *work, void *stack,
                          task_entry_fn entry, void *argument) {
  return submit_with_tier(work, stack, entry, argument, -1, 2u);
}

int scheduler_work_submit_tier(struct scheduler_work *work, void *stack,
                               task_entry_fn entry, void *argument,
                               uint8_t priority_tier) {
  return submit_with_tier(work, stack, entry, argument, -1, priority_tier);
}

int scheduler_work_submit_idle_ap(struct scheduler_work *work, void *stack,
                                  task_entry_fn entry, void *argument,
                                  uint8_t priority_tier) {
  if (!work || !stack || !entry) return -1;
  uint64_t flags = lock_queues();
  unsigned state = __atomic_load_n(&work->state, __ATOMIC_ACQUIRE);
  if (suspended || online == 1u ||
      (state != WORK_UNUSED && state != WORK_DONE)) {
    unlock_queues(flags);
    return -1;
  }

  unsigned target = 0u;
  for (unsigned i = 1u; i < SMP_MAX_CPUS; ++i) {
    if (!(online & (1u << i))) continue;
    if (queues[i].pending == 0u && queues[i].current == NULL) {
      target = i;
      break;
    }
  }
  if (target == 0u) {
    unlock_queues(flags);
    return -1;
  }

  work->context = (struct task_context){0};
  work->context.rsp =
      ((uintptr_t)stack + SCHED_WORK_STACK_BYTES) & ~(uintptr_t)15u;
  work->context.rip = (uintptr_t)work_trampoline;
  work->context.rflags = 0x202;
  work->context.fx_state[0] = 0x7f;
  work->context.fx_state[1] = 0x03;
  work->context.fx_state[24] = 0x80;
  work->context.fx_state[25] = 0x1f;
  work->entry = entry;
  work->argument = argument;
  work->priority_tier = priority_tier <= 3u ? priority_tier : 2u;
  __atomic_store_n(&work->state, WORK_QUEUED, __ATOMIC_RELAXED);

  enqueue(&queues[target], work);
  unlock_queues(flags);
  (void)smp_wake_cpu(target);
  return 0;
}

int scheduler_work_done(const struct scheduler_work *work) {
  return work && __atomic_load_n(&work->state, __ATOMIC_ACQUIRE) == WORK_DONE;
}

static int dispatch(unsigned index) {
  struct work_cpu *cpu = &queues[index];
  uint64_t flags = lock_queues();
  struct scheduler_work *work = suspended ? NULL : take_work(index);
  if (!work) {
    unlock_queues(flags);
    return 0;
  }
  cpu->current = work;
  if (work->user_task) ++cpu->stats.user_slices;
  else ++cpu->stats.slices;
  __atomic_store_n(&work->state, WORK_RUNNING, __ATOMIC_RELAXED);
  /* No lock across the context switch. The selected context remains private
   * until the outgoing CPU has returned to its dispatcher and saved it. */
  unlock_queues(0);
  struct task_context *context = &work->context;
  if (work->user_task) {
    arch_sched_apply_kernel_stack(work->user_task);
    context = &work->user_task->context;
  }
  context_switch(&cpu->dispatch, context);

  int finished = (__atomic_load_n(&work->state, __ATOMIC_RELAXED) == WORK_FINISHED) ||
                 (work->user_task && __atomic_load_n(&work->cancel_user, __ATOMIC_RELAXED));
  int ap_throttled = (!finished && work->user_task)
      ? container_account_cpu_tick(work->user_task->container_id, 1)
      : 0;

  (void)lock_queues();
  cpu->current = NULL;
  if (finished) {
    if (!work->user_task) ++cpu->stats.completed;
    __atomic_store_n(&work->state, WORK_DONE, __ATOMIC_RELEASE);
  } else if (ap_throttled) {
    /* Throttled by container CPU quota window: keep ap_user_boundary=1 so it
     * returns to APs (not BSP) once the next quota window opens. */
    work->user_task->ap_user_boundary = 1u;
    __atomic_store_n(&work->state, WORK_DONE, __ATOMIC_RELEASE);
  } else {
    __atomic_store_n(&work->state, WORK_QUEUED, __ATOMIC_RELAXED);
    enqueue(cpu, work);
  }
  unlock_queues(flags);
  return 1;
}

void scheduler_work_secondary(unsigned cpu) {
  queues[cpu].dispatch.cr3 = vmm_kernel_pml4_phys();
  apic_timer_start_secondary(SCHEDULER_TICK_HZ, SMP_WORK_TIMER_VECTOR);
  for (;;) {
    __asm__ volatile("cli" ::: "memory");
    if (!dispatch(cpu)) __asm__ volatile("sti; hlt" ::: "memory");
  }
}

int scheduler_work_tick(void) {
  struct work_cpu *cpu = &queues[scheduler_work_cpu()];
  if (cpu != &queues[0])
    __atomic_add_fetch(&cpu->stats.ticks, 1u, __ATOMIC_RELAXED);
  if (!cpu->current) return 0;
  switch_to_dispatch(0);
  return 1;
}

void scheduler_work_set_online(unsigned cpu, int enabled) {
  uint64_t flags = lock_queues();
  if (enabled) online |= 1u << cpu;
  else online &= ~(1u << cpu);
  unlock_queues(flags);
}

unsigned scheduler_work_migrations(void) {
  uint64_t flags = lock_queues();
  unsigned result = migrations;
  unlock_queues(flags);
  return result;
}

void scheduler_work_stats(unsigned cpu, struct scheduler_work_stats *out) {
  uint64_t flags = lock_queues();
  out->slices = queues[cpu].stats.slices;
  out->completed = queues[cpu].stats.completed;
  out->user_slices = queues[cpu].stats.user_slices;
  out->ticks = __atomic_load_n(&queues[cpu].stats.ticks, __ATOMIC_RELAXED);
  unlock_queues(flags);
}

int scheduler_work_suspend(void) {
  uint64_t flags = lock_queues();
  /* No work context may survive a suspend that loses all APs. A caller
   * can retry after outstanding jobs complete. */
  for (unsigned cpu = 0; cpu < SMP_MAX_CPUS; ++cpu) {
    if (queues[cpu].pending || queues[cpu].current) {
      unlock_queues(flags);
      return -1;
    }
  }
  suspended = 1;
  unlock_queues(flags);
  return 0;
}

void scheduler_work_resume(void) {
  uint64_t flags = lock_queues();
  suspended = 0;
  unlock_queues(flags);
}

#ifdef CAPYOS_SMP_LOAD_SMOKE
int scheduler_work_smoke_bsp(struct scheduler_work *work, void *stack,
                             task_entry_fn entry, void *argument) {
  if (work && submit(work, stack, entry, argument, 0) != 0) return -1;
  return dispatch(0);
}
int scheduler_work_smoke_seed(struct scheduler_work *work, void *stack,
                              task_entry_fn entry, void *argument) {
  return submit(work, stack, entry, argument, 1);
}
#endif

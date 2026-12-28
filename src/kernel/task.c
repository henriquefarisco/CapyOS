#pragma GCC optimize("O0")
#include "kernel/task.h"
#include "kernel/irq_spinlock.h"
#include "kernel/scheduler.h"
#include "memory/kmem.h"
#include "memory/vmm.h"
#include <stddef.h>
#if defined(__x86_64__) && !defined(UNIT_TEST)
#include "arch/x86_64/cpu_local.h"
#include "kernel/scheduler_work.h"
#endif

#define TASK_MAX_CPUS 16u

static struct task task_table[TASK_MAX_COUNT];
static struct irq_spinlock g_task_lock = IRQ_SPINLOCK_INIT;
static uint32_t next_pid = 1;
static struct task *per_cpu_current[TASK_MAX_CPUS];
static uint32_t task_active_count = 0;

static unsigned task_cur_slot(void) {
#if defined(__x86_64__) && !defined(UNIT_TEST)
  unsigned idx = cpu_local_index();
  return idx < TASK_MAX_CPUS ? idx : 0u;
#else
  return 0u;
#endif
}

#if defined(__x86_64__) && !defined(UNIT_TEST)
__attribute__((naked, noreturn))
static void task_entry_trampoline(void) {
  __asm__ volatile(
      "movq 8(%rsp), %rdi\n"
      "movq 16(%rsp), %rax\n"
      "call *%rax\n"
      "xorl %edi, %edi\n"
      "call task_exit\n"
  );
}
#else
__attribute__((noreturn))
static void task_entry_trampoline(void) {
  task_exit(0);
}
#endif

void task_system_init(void) {
  uint64_t flags = irq_spin_lock(&g_task_lock);
  for (int i = 0; i < TASK_MAX_COUNT; i++) {
    task_table[i].state = TASK_STATE_UNUSED;
    task_table[i].pid = 0;
  }
  next_pid = 1;
  for (unsigned c = 0u; c < TASK_MAX_CPUS; ++c) {
    __atomic_store_n(&per_cpu_current[c], NULL, __ATOMIC_RELAXED);
  }
  task_active_count = 0;
  irq_spin_unlock(&g_task_lock, flags);
}

static struct task *task_alloc(void) {
  for (int i = 0; i < TASK_MAX_COUNT; i++) {
    if (task_table[i].state == TASK_STATE_UNUSED) {
      return &task_table[i];
    }
  }
  return NULL;
}

static void task_name_copy(char *dst, const char *src, size_t max) {
  size_t i = 0;
  while (i < max - 1 && src[i]) { dst[i] = src[i]; i++; }
  dst[i] = '\0';
}

static void task_context_init_fx(struct task_context *context) {
  /* Architectural reset image for FXRSTOR. Reserved bytes remain zero.
   * FCW=0x037f masks x87 exceptions; MXCSR=0x1f80 masks SSE exceptions and
   * selects round-to-nearest. Do not inherit the creator's live FP state. */
  for (size_t i = 0; i < sizeof(context->fx_state); ++i)
    context->fx_state[i] = 0;
  context->fx_state[0] = 0x7f;
  context->fx_state[1] = 0x03;
  context->fx_state[24] = 0x80;
  context->fx_state[25] = 0x1f;
}

struct task *task_create(const char *name, task_entry_fn entry, void *arg,
                         enum task_priority priority) {
  uint64_t flags = irq_spin_lock(&g_task_lock);
  struct task *t = task_alloc();
  if (!t) {
    irq_spin_unlock(&g_task_lock, flags);
    return NULL;
  }

  t->pid = next_pid++;
  struct task *cur = __atomic_load_n(&per_cpu_current[task_cur_slot()], __ATOMIC_RELAXED);
  t->ppid = cur ? cur->pid : 0;
  task_name_copy(t->name, name, TASK_NAME_MAX);
  t->state = TASK_STATE_CREATED;
  irq_spin_unlock(&g_task_lock, flags);
  t->priority = priority;
  t->uid = 0;
  t->gid = 0;
  t->cpu_time_ns = 0;
  t->wake_tick = 0;
  t->cpu_window_start = 0;
  t->cpu_quota_ticks = 0;
  t->cpu_window_ticks = 0;
  t->cpu_used_ticks = 0;
  t->exit_code = 0;
  t->ap_eligible = 0;
  t->ap_user_boundary = 0;
  t->qos_tier = 0u;
  t->container_id = 0u;
  t->tid = t->pid;
  t->tgid = t->pid;
  t->fs_base = 0u;
  t->is_thread = 0u;
  t->detached = 0u;
  t->join_done = 0u;
  t->reserved_pad = 0u;
  t->group_next = NULL;
  /* M4 phase 8a: every task gets a fresh quantum so the very first
   * preemptive tick after schedule(t) does not immediately context-switch
   * away (which would happen if quantum_remaining were 0 from kmalloc-zero
   * and the tick decremented-and-checked in the same pass). */
  t->quantum_remaining = SCHED_DEFAULT_QUANTUM;
  t->quantum_ticks = SCHED_DEFAULT_QUANTUM;
  t->next = NULL;
  t->prev = NULL;
  t->wait_channel = NULL;
  t->active_session = cur ? cur->active_session : NULL;

  t->kernel_stack_size = TASK_KERNEL_STACK_SIZE;
  t->kernel_stack = (uint8_t *)kmalloc(t->kernel_stack_size);
  if (!t->kernel_stack) {
    flags = irq_spin_lock(&g_task_lock);
    t->state = TASK_STATE_UNUSED;
    irq_spin_unlock(&g_task_lock, flags);
    return NULL;
  }

  t->user_stack = NULL;
  t->user_stack_size = 0;

  /* Every task starts as a kernel task.  User-process loaders replace this
   * value with their process PML4 before the task is made runnable in ring 3.
   *
   * A zero CR3 used to mean "leave whatever address space happens to be
   * active" in context_switch.  After a ring-3 app yielded, a kernel worker
   * could therefore run on the app's tables and the orphan reaper could free
   * the very PML4 still loaded in CR3.  Bind both copies explicitly to the
   * kernel PML4.  During the pre-VMM bootstrap the getter may return zero;
   * production creates scheduled tasks only after vmm_init, while host tests
   * provide a deterministic stub value. */
  uint64_t kernel_cr3 = vmm_kernel_pml4_phys();
  t->cr3 = kernel_cr3;

  uint64_t stack_top = (uint64_t)(t->kernel_stack + t->kernel_stack_size);
  stack_top &= ~0xFULL;

  /* context_switch enters task_entry_trampoline with IRETQ rather than CALL.
   * Reserve one padding word so that trampoline RSP is 16-byte aligned; its
   * subsequent `call *entry` then gives the C worker the SysV-required
   * RSP%16==8 on function entry. Without this word, large struct copies in a
   * worker use aligned MOVAPS against an 8-byte-misaligned stack and #GP. */
  stack_top -= sizeof(uint64_t);
  *(uint64_t *)stack_top = 0;
  stack_top -= sizeof(uint64_t);
  *(uint64_t *)stack_top = (uint64_t)entry;
  stack_top -= sizeof(uint64_t);
  *(uint64_t *)stack_top = (uint64_t)arg;
  stack_top -= sizeof(uint64_t);
  *(uint64_t *)stack_top = 0;

  t->context.rsp = stack_top;
  t->context.rbp = stack_top;
  t->context.rip = (uint64_t)task_entry_trampoline;
  t->context.rflags = 0x202;
  t->context.rbx = 0;
  t->context.r12 = 0;
  t->context.r13 = 0;
  t->context.r14 = 0;
  t->context.r15 = 0;
  t->context.cr3 = kernel_cr3;
  task_context_init_fx(&t->context);

  flags = irq_spin_lock(&g_task_lock);
  t->state = TASK_STATE_READY;
  task_active_count++;
  irq_spin_unlock(&g_task_lock, flags);
  return t;
}

struct task *task_create_kernel(const char *name, task_entry_fn entry,
                                void *arg) {
  return task_create(name, entry, arg, TASK_PRIORITY_NORMAL);
}

struct task *task_current(void) {
  return __atomic_load_n(&per_cpu_current[task_cur_slot()], __ATOMIC_ACQUIRE);
}

void task_set_current(struct task *t) {
  __atomic_store_n(&per_cpu_current[task_cur_slot()], t, __ATOMIC_RELEASE);
}

struct task *task_by_pid(uint32_t pid) {
  struct task *found = NULL;
  uint64_t flags = irq_spin_lock(&g_task_lock);
  for (int i = 0; i < TASK_MAX_COUNT; i++) {
    if (task_table[i].state != TASK_STATE_UNUSED && task_table[i].pid == pid) {
      found = &task_table[i];
      break;
    }
  }
  irq_spin_unlock(&g_task_lock, flags);
  return found;
}

struct task *task_at_index(size_t index) {
  if (index >= TASK_MAX_COUNT) {
    return NULL;
  }
  return &task_table[index];
}

int task_kill(uint32_t pid) {
  uint8_t *ks = NULL;
  uint8_t *us = NULL;
  struct task *t = NULL;
  int need_cancel_ap = 0;
  uint64_t flags = irq_spin_lock(&g_task_lock);
  for (int i = 0; i < TASK_MAX_COUNT; i++) {
    if (task_table[i].state != TASK_STATE_UNUSED && task_table[i].pid == pid) {
      t = &task_table[i];
      break;
    }
  }
  if (!t || t->state == TASK_STATE_UNUSED) {
    irq_spin_unlock(&g_task_lock, flags);
    return -1;
  }
  for (unsigned c = 0u; c < TASK_MAX_CPUS; ++c) {
    if (__atomic_load_n(&per_cpu_current[c], __ATOMIC_ACQUIRE) == t) {
      irq_spin_unlock(&g_task_lock, flags);
      return -2;
    }
  }
#if defined(__x86_64__) && !defined(UNIT_TEST)
  if (t->state == TASK_STATE_ON_AP) need_cancel_ap = 1;
#endif
  /* Lock order: task_lock -> sched_lock (never invert). */
  scheduler_remove(t);
  t->state = TASK_STATE_DEAD;
  ks = t->kernel_stack;
  us = t->user_stack;
  t->kernel_stack = NULL;
  t->user_stack = NULL;
  t->state = TASK_STATE_UNUSED;
  t->active_session = NULL;
  if (task_active_count > 0) task_active_count--;
  irq_spin_unlock(&g_task_lock, flags);
#if defined(__x86_64__) && !defined(UNIT_TEST)
  if (need_cancel_ap) scheduler_work_cancel_user(t);
#else
  (void)need_cancel_ap;
#endif
  if (ks) kfree(ks);
  if (us) kfree(us);
  return 0;
}

void task_exit(int code) {
  struct task *cur = per_cpu_current[task_cur_slot()];
  if (cur) {
    cur->exit_code = code;
    cur->state = TASK_STATE_ZOMBIE;
  }
  task_yield();
#if defined(UNIT_TEST) || !defined(__x86_64__)
  for (;;) { /* unreachable in tests */ }
#else
  /* SYS_EXIT enters with interrupts masked. If every other task is asleep
   * and there is no idle task, yield can return without switching away.
   * Let the timer wake a runnable task before trying to yield again. */
  for (;;) {
    __asm__ volatile("sti; hlt; cli" ::: "memory");
    task_yield();
  }
#endif
}

void task_yield(void) {
  extern void scheduler_yield(void);
  scheduler_yield();
}

void task_sleep(uint64_t ticks) {
  if (!per_cpu_current[task_cur_slot()]) return;
  extern void scheduler_sleep_current(uint64_t ticks);
  extern int scheduler_can_sleep_current(void);
  extern void scheduler_yield(void);
  /* alpha.311: if this task cannot be woken by a timer tick (no APIC tick on
   * this platform -- e.g. VMware, where the tick never advances -- or nothing
   * else is runnable), a real sleep would block it FOREVER. Degrade to a
   * cooperative yield so the caller stays runnable and keeps making progress.
   * This mirrors the desktop runtime's own guarded task_sleep and is exactly
   * the case that left the ring-3 graphical browser (capygfx) sleeping forever
   * after its first poll iteration, so it never observed WINDOW_CLOSE and never
   * exited. scheduler_sleep_current keeps its original contract (used directly
   * elsewhere and unit-tested), so only the ring-3 sleep path (capy_sleep ->
   * SYS_SLEEP -> task_sleep) gains the guard. */
  if (!scheduler_can_sleep_current()) {
    scheduler_yield();
    return;
  }
  scheduler_sleep_current(ticks);
}

void task_wake(struct task *t) {
  uint64_t flags;
  if (!t) return;
  flags = irq_spin_lock(&g_task_lock);
  if (t->state == TASK_STATE_SLEEPING || t->state == TASK_STATE_BLOCKED) {
    t->state = TASK_STATE_READY;
  }
  irq_spin_unlock(&g_task_lock, flags);
}

void task_block(struct task *t, void *channel) {
  uint64_t flags;
  if (!t) return;
  flags = irq_spin_lock(&g_task_lock);
  t->wait_channel = channel;
  t->state = TASK_STATE_BLOCKED;
  irq_spin_unlock(&g_task_lock, flags);
}

void task_unblock_channel(void *channel) {
  uint64_t flags = irq_spin_lock(&g_task_lock);
  for (int i = 0; i < TASK_MAX_COUNT; i++) {
    if (task_table[i].state == TASK_STATE_BLOCKED &&
        task_table[i].wait_channel == channel) {
      task_table[i].state = TASK_STATE_READY;
      task_table[i].wait_channel = NULL;
    }
  }
  irq_spin_unlock(&g_task_lock, flags);
}

void task_set_cpu_quota(struct task *t, uint32_t quota_ticks,
                        uint32_t window_ticks) {
  if (!t) return;
  t->cpu_quota_ticks = quota_ticks;
  t->cpu_window_ticks = window_ticks;
  t->cpu_used_ticks = 0u;
  t->cpu_window_start = 0u;
}

size_t task_count(void) {
  uint64_t flags = irq_spin_lock(&g_task_lock);
  size_t c = task_active_count;
  irq_spin_unlock(&g_task_lock, flags);
  return c;
}

static void task_itoa(uint32_t v, char *buf, int sz) {
  int pos = 0;
  if (v == 0) { buf[0] = '0'; buf[1] = 0; return; }
  char tmp[12]; int tp = 0;
  while (v > 0 && tp < 11) { tmp[tp++] = '0' + (v % 10); v /= 10; }
  for (int i = tp - 1; i >= 0 && pos < sz - 1; i--) buf[pos++] = tmp[i];
  buf[pos] = 0;
}

static const char *state_names[] = {
  "unused", "created", "ready", "running", "blocked", "sleeping", "zombie", "dead", "running"
};

void task_list(void (*print)(const char *)) {
  char buf[128];
  print("PID  STATE     PRI  NAME\n");
  for (int i = 0; i < TASK_MAX_COUNT; i++) {
    uint64_t flags = irq_spin_lock(&g_task_lock);
    if (task_table[i].state == TASK_STATE_UNUSED) {
      irq_spin_unlock(&g_task_lock, flags);
      continue;
    }
    uint32_t pid = task_table[i].pid;
    enum task_state state = task_table[i].state;
    enum task_priority pri = task_table[i].priority;
    char name[TASK_NAME_MAX];
    task_name_copy(name, task_table[i].name, TASK_NAME_MAX);
    irq_spin_unlock(&g_task_lock, flags);
    char pid_str[8]; task_itoa(pid, pid_str, 8);
    int p = 0;
    for (int j = 0; pid_str[j] && p < 120; j++) buf[p++] = pid_str[j];
    while (p < 5) buf[p++] = ' ';
    const char *st = (state <= TASK_STATE_ON_AP) ? state_names[state] : "?";
    for (int j = 0; st[j] && p < 120; j++) buf[p++] = st[j];
    while (p < 15) buf[p++] = ' ';
    char pri_str[4]; task_itoa(pri, pri_str, 4);
    for (int j = 0; pri_str[j] && p < 120; j++) buf[p++] = pri_str[j];
    while (p < 20) buf[p++] = ' ';
    for (int j = 0; name[j] && p < 126; j++) buf[p++] = name[j];
    buf[p++] = '\n'; buf[p] = 0;
    print(buf);
  }
}

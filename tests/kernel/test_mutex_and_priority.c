#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kernel/scheduler.h"
#include "kernel/spinlock.h"
#include "kernel/task.h"

static int g_failures = 0;
#define CHECK(cond, msg)                                                      \
  do {                                                                        \
    if (!(cond)) {                                                            \
      fprintf(stderr, "FAIL: %s (%s:%d)\n", (msg), __FILE__, __LINE__);       \
      ++g_failures;                                                           \
    }                                                                         \
  } while (0)

static struct task_context *g_last_old = NULL;
static struct task_context *g_last_new = NULL;
static uint32_t g_ctx_switches = 0;
static struct mutex g_test_mutex = MUTEX_INIT;
static struct task *g_sim_owner = NULL;
static struct task *g_sim_contender = NULL;
static int g_unlock_on_switch = 0;

void arch_sched_apply_kernel_stack(struct task *next) { (void)next; }
void x64_task_save_fpu(struct task *t) { (void)t; }
void x64_task_restore_fpu(struct task *t) { (void)t; }
int scheduler_fairness_smoke_try_latch_global(int src) { (void)src; return 0; }
void scheduler_fairness_smoke_emit_marker(void) {}
uint64_t vmm_kernel_pml4_phys(void) { return 0; }

void context_switch(struct task_context *old_ctx,
                    struct task_context *new_ctx) {
  g_last_old = old_ctx;
  g_last_new = new_ctx;
  g_ctx_switches++;
  if (g_unlock_on_switch && g_sim_contender && g_sim_owner) {
    CHECK(g_sim_contender->state == TASK_STATE_BLOCKED &&
              g_sim_contender->wait_channel == &g_test_mutex,
          "contended mutex_lock blocked contender on mutex wait channel before switch");
    g_unlock_on_switch = 0;
    task_set_current(g_sim_owner);
    mutex_unlock(&g_test_mutex);
    CHECK(g_sim_contender->state == TASK_STATE_READY,
          "mutex_unlock woke blocked contender via task_unblock_channel");
    task_set_current(g_sim_contender);
  }
}

static void dummy_entry(void *arg) { (void)arg; }

static void test_mutex_preserves_runqueue_order(void) {
  task_system_init();
  scheduler_init(SCHED_POLICY_PRIORITY);
  g_ctx_switches = 0;

  struct task *idle_t = task_create("idle", dummy_entry, NULL, TASK_PRIORITY_IDLE);
  struct task *worker_t = task_create("worker", dummy_entry, NULL, TASK_PRIORITY_LOW);
  struct task *ui_t = task_create("desktop", dummy_entry, NULL, TASK_PRIORITY_HIGH);
  struct task *other_t = task_create("net", dummy_entry, NULL, TASK_PRIORITY_NORMAL);
  CHECK(idle_t && worker_t && ui_t && other_t, "tasks created");

  scheduler_add(idle_t);
  scheduler_add(worker_t);
  scheduler_add(ui_t);
  scheduler_add(other_t);
  scheduler_set_running(1);

  /* Worker acquires mutex cleanly while other_t stays READY in run_queue. */
  task_set_current(worker_t);
  worker_t->state = TASK_STATE_RUNNING;
  mutex_init(&g_test_mutex);
  mutex_lock(&g_test_mutex);
  CHECK(g_test_mutex.locked == 1u && g_test_mutex.owner_pid == worker_t->pid,
        "mutex_lock sets owner cleanly");

  /* Contended UI blocks on &g_test_mutex, yields via schedule(), worker releases
   * in simulated context switch, waking UI which then acquires ownership. */
  g_sim_owner = worker_t;
  g_sim_contender = ui_t;
  g_unlock_on_switch = 1;
  task_set_current(ui_t);
  ui_t->state = TASK_STATE_RUNNING;
  mutex_lock(&g_test_mutex);
  CHECK(g_test_mutex.locked == 1u && g_test_mutex.owner_pid == ui_t->pid,
        "contended UI acquired mutex after wakeup without busy-spin deadlock");
  CHECK(other_t->state == TASK_STATE_RUNNING && g_last_new == &other_t->context,
        "uninvolved higher-priority task remained reachable in run_queue and was selected");
  CHECK(g_ctx_switches > 0u, "contended mutex yielded to scheduler cleanly");
  g_sim_owner = NULL;
  g_sim_contender = NULL;
  mutex_unlock(&g_test_mutex);
  CHECK(g_test_mutex.locked == 0u, "mutex cleanly released");
}

static void test_priority_preemption_on_tick(void) {
  task_system_init();
  scheduler_init(SCHED_POLICY_PRIORITY);
  g_ctx_switches = 0;

  struct task *worker_t = task_create("worker", dummy_entry, NULL, TASK_PRIORITY_LOW);
  struct task *ui_t = task_create("desktop", dummy_entry, NULL, TASK_PRIORITY_HIGH);
  CHECK(worker_t && ui_t, "priority test tasks created");

  scheduler_add(worker_t);
  scheduler_add(ui_t);
  scheduler_set_running(1);

  /* Simulate low-priority worker running mid-quantum while high-priority UI is READY. */
  task_set_current(worker_t);
  worker_t->state = TASK_STATE_RUNNING;
  worker_t->quantum_remaining = SCHED_DEFAULT_QUANTUM;
  ui_t->state = TASK_STATE_READY;

  uint32_t before = g_ctx_switches;
  scheduler_tick();
  CHECK(g_ctx_switches > before && g_last_new == &ui_t->context,
        "SCHED_POLICY_PRIORITY immediately preempts lower-priority task on tick");
}

static void test_semaphore_blocking_and_wake(void) {
  task_system_init();
  scheduler_init(SCHED_POLICY_PRIORITY);
  g_ctx_switches = 0;

  struct task *t1 = task_create("t1", dummy_entry, NULL, TASK_PRIORITY_NORMAL);
  struct task *t2 = task_create("t2", dummy_entry, NULL, TASK_PRIORITY_LOW);
  CHECK(t1 && t2, "semaphore test tasks created");
  scheduler_add(t1);
  scheduler_add(t2);
  scheduler_set_running(1);

  struct semaphore sem;
  semaphore_init(&sem, 1);
  task_set_current(t1);
  t1->state = TASK_STATE_RUNNING;
  semaphore_down(&sem);
  CHECK(sem.count == 0, "semaphore_down consumes count");

  task_block(t2, &sem);
  semaphore_up(&sem);
  CHECK(sem.count == 1 && t2->state == TASK_STATE_READY,
        "semaphore_up wakes blocked task");
}

static void test_schedule_irq_contract(void) {
  char buf[32768];
  FILE *f = fopen("src/kernel/scheduler.c", "rb");
  if (!f) f = fopen("../../src/kernel/scheduler.c", "rb");
  CHECK(f != NULL, "scheduler.c opens for IRQ-safety contract check");
  if (!f) return;
  size_t n = fread(buf, 1, sizeof(buf) - 1u, f);
  fclose(f);
  buf[n] = '\0';

  const char *fn = strstr(buf, "static void schedule(");
  const char *fn_end = fn ? strstr(fn, "void scheduler_yield(void)") : NULL;
  const char *irq_save = fn ? strstr(fn, "sched_irq_save_disable()") : NULL;
  const char *set_cur = fn ? strstr(fn, "task_set_current(next)") : NULL;
  const char *rel_keep_irq = fn ? strstr(fn, "irq_spin_release_keep_irq(&g_sched_lock)") : NULL;
  const char *ctx_sw = fn ? strstr(fn, "context_switch(&current->context, &next->context)") : NULL;
  const char *irq_rest = ctx_sw ? strstr(ctx_sw, "irq_spin_restore_flags(flags)") : NULL;
  CHECK(fn && fn_end && irq_save && set_cur && rel_keep_irq && ctx_sw &&
            irq_rest && irq_save < set_cur && set_cur < rel_keep_irq &&
            rel_keep_irq < ctx_sw && ctx_sw < irq_rest && irq_rest < fn_end,
        "schedule() brackets state transitions and context_switch with IRQ disable/restore");
}

int main(void) {
  test_mutex_preserves_runqueue_order();
  test_priority_preemption_on_tick();
  test_semaphore_blocking_and_wake();
  test_schedule_irq_contract();
  if (g_failures == 0) printf("[PASS] test_mutex_and_priority\n");
  return g_failures;
}

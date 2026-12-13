#include <stdint.h>
#include <stdio.h>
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

void arch_sched_apply_kernel_stack(struct task *next) { (void)next; }
void x64_task_save_fpu(struct task *t) { (void)t; }
void x64_task_restore_fpu(struct task *t) { (void)t; }
int scheduler_fairness_smoke_try_latch_global(int src, int dst) {
  (void)src;
  (void)dst;
  return 0;
}
void scheduler_fairness_smoke_emit_marker(void) {}
uint64_t vmm_kernel_pml4_phys(void) { return 0x1000ULL; }

static struct task *g_last_next = NULL;
static uint32_t g_switches = 0;

void context_switch(struct task_context *old_ctx, struct task_context *new_ctx) {
  (void)old_ctx;
  (void)new_ctx;
  g_last_next = task_current();
  g_switches++;
}

static void dummy_entry(void *arg) { (void)arg; }

static void test_tier_priority_ordering(void) {
  task_system_init();
  scheduler_init(SCHED_POLICY_PRIORITY);
  g_last_next = NULL;
  g_switches = 0;

  struct task *bg = task_create("tier3-bg", dummy_entry, NULL, TASK_PRIORITY_HIGH);
  struct task *app = task_create("tier2-app", dummy_entry, NULL, TASK_PRIORITY_REALTIME);
  struct task *desk = task_create("tier1-desk", dummy_entry, NULL, TASK_PRIORITY_NORMAL);
  struct task *core = task_create("tier0-core", dummy_entry, NULL, TASK_PRIORITY_LOW);
  CHECK(bg && app && desk && core, "created 4 tasks across tiers");

  bg->qos_tier = 3u;
  app->qos_tier = 2u;
  desk->qos_tier = 1u;
  core->qos_tier = 0u;

  scheduler_add(bg);
  scheduler_add(app);
  scheduler_add(desk);
  scheduler_add(core);

  struct task *picked = scheduler_pick_next();
  CHECK(picked == core, "Tier 0 outranks Tier 1..3 regardless of legacy priority");

  core->state = TASK_STATE_BLOCKED;
  picked = scheduler_pick_next();
  CHECK(picked == desk, "Tier 1 Desktop outranks Tier 2 App even if App had higher priority");

  desk->state = TASK_STATE_BLOCKED;
  picked = scheduler_pick_next();
  CHECK(picked == app, "Tier 2 App outranks Tier 3 Background Worker");

  task_kill(bg->pid);
  task_kill(app->pid);
  task_kill(desk->pid);
  task_kill(core->pid);
}

static void test_cpu_quota_sleep_preempts_burn(void) {
  task_system_init();
  scheduler_init(SCHED_POLICY_PRIORITY);
  g_switches = 0;

  struct task *desk = task_create("desktop", dummy_entry, NULL, TASK_PRIORITY_HIGH);
  struct task *burn = task_create("cpu-burn", dummy_entry, NULL, TASK_PRIORITY_NORMAL);
  struct task *idle = task_create("idle-bg", dummy_entry, NULL, TASK_PRIORITY_IDLE);
  CHECK(desk && burn && idle, "desktop, burn, and idle created");
  desk->qos_tier = 1u;
  burn->qos_tier = 2u;
  idle->qos_tier = 3u;
  task_set_cpu_quota(burn, 3u, 10u);

  scheduler_add(desk);
  scheduler_add(burn);
  scheduler_add(idle);
  scheduler_set_running(1);

  burn->state = TASK_STATE_RUNNING;
  task_set_current(burn);
  desk->state = TASK_STATE_READY;

  /* Tick 1 preempts burn -> desk because Tier 1 outranks Tier 2! */
  scheduler_tick();
  CHECK(task_current() == desk, "Tier 1 immediately preempts Tier 2 burn on tick");

  /* Simulate desk sleeping while idle exists: burn consumes 3 quota ticks -> sleeps. */
  desk->state = TASK_STATE_SLEEPING;
  desk->wake_tick = 100u;
  burn->state = TASK_STATE_RUNNING;
  task_set_current(burn);
  scheduler_tick();
  scheduler_tick();
  scheduler_tick();
  CHECK(burn->state == TASK_STATE_SLEEPING,
        "Tier 2 burn sleeping after hitting 3-tick quota in 10-tick window");
  task_set_current(NULL);
  task_kill(desk->pid);
  task_kill(burn->pid);
  task_kill(idle->pid);
}

int main(void) {
  test_tier_priority_ordering();
  test_cpu_quota_sleep_preempts_burn();
  if (g_failures == 0) printf("[PASS] test_smp_scheduler\n");
  return g_failures;
}

#include <stdio.h>
#include <string.h>
#include "kernel/task.h"
#include "kernel/scheduler.h"
#include "memory/vmm.h"

static int tests_run = 0;
static int tests_passed = 0;

#define TEST(name) \
  do { tests_run++; printf("  %-40s ", name); } while (0)
#define PASS() \
  do { printf("OK\n"); tests_passed++; } while (0)
#define FAIL(msg) \
  do { printf("FAIL: %s\n", msg); } while (0)

static int dummy_ran = 0;
static void dummy_entry(void *arg) {
  (void)arg;
  dummy_ran = 1;
}

void test_task_init(void) {
  TEST("task_system_init");
  task_system_init();
  if (task_count() == 0) { PASS(); }
  else { FAIL("count should be 0"); }
}

void test_task_create(void) {
  TEST("task_create returns valid task");
  struct task *t = task_create("test", dummy_entry, NULL, TASK_PRIORITY_NORMAL);
  if (t && t->pid > 0 && t->state == TASK_STATE_READY) { PASS(); }
  else { FAIL("task not created properly"); }

  TEST("task_count increments");
  if (task_count() == 1) { PASS(); }
  else { FAIL("count should be 1"); }

  TEST("task_by_pid finds task");
  struct task *found = task_by_pid(t->pid);
  if (found == t) { PASS(); }
  else { FAIL("task not found by pid"); }

  TEST("kernel task stack fits background HTTPS/TLS work");
  if (t && t->kernel_stack_size >= 65536u) { PASS(); }
  else { FAIL("kernel stack too small for background HTTPS/TLS call chains"); }

  TEST("fresh kernel task stack honors SysV call alignment");
  if (t && (t->context.rsp & 0xFu) == 0u &&
      ((uint64_t *)(uintptr_t)t->context.rsp)[2] ==
          (uint64_t)(uintptr_t)dummy_entry) {
    PASS();
  } else {
    FAIL("trampoline stack would misalign a C worker entry");
  }


  TEST("fresh task owns architectural reset FP/SIMD state");
  if (t && ((uintptr_t)t->context.fx_state & 0xFu) == 0u &&
      t->context.fx_state[0] == 0x7fu &&
      t->context.fx_state[1] == 0x03u &&
      t->context.fx_state[24] == 0x80u &&
      t->context.fx_state[25] == 0x1fu) {
    PASS();
  } else {
    FAIL("invalid FXSAVE reset image or alignment");
  }
}

void test_kernel_task_binds_kernel_cr3(void) {
  task_system_init();
  struct task *t = task_create_kernel("kernel-cr3", dummy_entry, NULL);
  uint64_t expected = vmm_kernel_pml4_phys();

  TEST("kernel task binds the initialized kernel CR3");
  if (t && expected != 0u && t->cr3 == expected &&
      t->context.cr3 == expected) { PASS(); }
  else { FAIL("kernel task retained implicit/zero CR3"); }
}

void test_task_kill(void) {
  task_system_init();
  struct task *t = task_create("killme", dummy_entry, NULL, TASK_PRIORITY_NORMAL);
  uint32_t pid = t->pid;

  TEST("task_kill removes task");
  int r = task_kill(pid);
  if (r == 0 && task_by_pid(pid) == NULL) { PASS(); }
  else { FAIL("task not killed"); }

  TEST("task_count decrements after kill");
  if (task_count() == 0) { PASS(); }
  else { FAIL("count should be 0"); }
}

void test_task_kill_unlinks_run_queue(void) {
  task_system_init();
  scheduler_init(SCHED_POLICY_COOPERATIVE);
  struct task *t = task_create("queued", dummy_entry, NULL, TASK_PRIORITY_NORMAL);
  uint32_t pid = t->pid;
  scheduler_add(t);
  (void)task_kill(pid);
  struct task *next = task_create("next", dummy_entry, NULL, TASK_PRIORITY_NORMAL);
  if (next) scheduler_add(next);

  TEST("task_kill unlinks queued task");
  if (next && scheduler_pick_next() == next &&
      next->next == NULL && next->prev == NULL) { PASS(); }
  else { FAIL("queued task left stale links"); }
  scheduler_init(SCHED_POLICY_COOPERATIVE);
}

void test_scheduler_tick_reaps_zombie_run_queue(void) {
  task_system_init();
  scheduler_init(SCHED_POLICY_COOPERATIVE);
  struct task *zombie =
      task_create("zombie", dummy_entry, NULL, TASK_PRIORITY_NORMAL);
  struct task *next = task_create("survivor", dummy_entry, NULL,
                                  TASK_PRIORITY_NORMAL);
  uint32_t zombie_pid = zombie ? zombie->pid : 0u;
  if (zombie) scheduler_add(zombie);
  if (next) scheduler_add(next);
  if (zombie) zombie->state = TASK_STATE_ZOMBIE;
  scheduler_tick();

  TEST("scheduler_tick reaps zombie run-queue task");
  if (zombie_pid != 0u && task_by_pid(zombie_pid) == NULL &&
      next && scheduler_pick_next() == next && task_count() == 1) {
    PASS();
  }
  else { FAIL("zombie task was not safely reaped"); }
  scheduler_init(SCHED_POLICY_COOPERATIVE);
}

void test_task_name(void) {
  task_system_init();
  TEST("task name preserved");
  struct task *t = task_create("myname", dummy_entry, NULL, TASK_PRIORITY_HIGH);
  if (t && strcmp(t->name, "myname") == 0) { PASS(); }
  else { FAIL("name mismatch"); }
}

void test_task_max(void) {
  task_system_init();
  TEST("task_create up to TASK_MAX_COUNT");
  int created = 0;
  for (int i = 0; i < TASK_MAX_COUNT + 5; i++) {
    struct task *t = task_create("bulk", dummy_entry, NULL, TASK_PRIORITY_NORMAL);
    if (t) created++;
  }
  if (created == TASK_MAX_COUNT) { PASS(); }
  else { FAIL("should create exactly TASK_MAX_COUNT"); }
}

int test_task_run(void) {
  printf("[test_task]\n");
  tests_run = 0;
  tests_passed = 0;
  test_task_init();
  test_task_create();
  test_kernel_task_binds_kernel_cr3();
  test_task_kill();
  test_task_kill_unlinks_run_queue();
  test_scheduler_tick_reaps_zombie_run_queue();
  test_task_name();
  test_task_max();
  printf("  %d/%d passed\n", tests_passed, tests_run);
  return tests_run - tests_passed;
}

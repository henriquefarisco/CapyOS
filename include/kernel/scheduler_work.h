#ifndef KERNEL_SCHEDULER_WORK_H
#define KERNEL_SCHEDULER_WORK_H

#include <stdint.h>
#include "kernel/task.h"

#define SCHED_WORK_STACK_BYTES (32u * 1024u)

/* Kernel work eligible for the SMP queues must use only owned or explicitly
 * synchronized memory. In particular it cannot call BSP-only VFS, PMM,
 * driver or compositor APIs. The caller owns work, stack and argument
 * through completion and may reuse them only after scheduler_work_done(). */
struct scheduler_work {
  struct task_context context;
  struct scheduler_work *next;
  struct task *user_task;
  int cancel_user;
  task_entry_fn entry;
  void *argument;
  unsigned state;
  uint8_t priority_tier;
};

struct scheduler_work_stats {
  unsigned slices, completed, ticks, user_slices;
};

int scheduler_work_submit(struct scheduler_work *work, void *stack,
                          task_entry_fn entry, void *argument);
int scheduler_work_submit_tier(struct scheduler_work *work, void *stack,
                               task_entry_fn entry, void *argument,
                               uint8_t priority_tier);
int scheduler_work_submit_idle_ap(struct scheduler_work *work, void *stack,
                                  task_entry_fn entry, void *argument,
                                  uint8_t priority_tier);
/* Only the BSP submits, collects or cancels task contexts. On an AP, the
 * first syscall or user exception returns that task to the BSP before any
 * shared kernel state can be touched. */
int scheduler_work_dispatch_user(struct task *task);
int scheduler_work_user_returned(const struct task *task);
void scheduler_work_cancel_user(struct task *task);
void scheduler_work_return_user_to_bsp(void);
int scheduler_work_done(const struct scheduler_work *work);
unsigned scheduler_work_cpu(void);
unsigned scheduler_work_migrations(void);
void scheduler_work_stats(unsigned cpu, struct scheduler_work_stats *out);
void scheduler_work_set_online(unsigned cpu, int online);
void scheduler_work_secondary(unsigned cpu) __attribute__((noreturn));
int scheduler_work_tick(void);
int scheduler_work_suspend(void);
void scheduler_work_resume(void);

#ifdef CAPYOS_SMP_LOAD_SMOKE
int scheduler_work_smoke_bsp(struct scheduler_work *work, void *stack,
                             task_entry_fn entry, void *argument);
int scheduler_work_smoke_seed(struct scheduler_work *work, void *stack,
                              task_entry_fn entry, void *argument);
void scheduler_work_smoke(void);
#ifdef CAPYOS_DESKTOP_LOAD_SMOKE
void scheduler_work_smoke_desktop_start(void);
void scheduler_work_smoke_desktop_cursor(int32_t x, int32_t y);
void scheduler_work_smoke_desktop_stop(void);
void scheduler_work_smoke_browser_ready(void);
int scheduler_work_smoke_desktop_done(void);
void scheduler_work_smoke_desktop_app(unsigned index);
enum scheduler_work_desktop_phase {
  DESKTOP_LOAD_LAUNCH,
  DESKTOP_LOAD_BACKGROUND,
  DESKTOP_LOAD_INPUT,
  DESKTOP_LOAD_PAINT,
  DESKTOP_LOAD_OTHER_TASKS,
  DESKTOP_LOAD_PHASES
};
void scheduler_work_smoke_desktop_phase(enum scheduler_work_desktop_phase phase);
#endif
#endif

#endif

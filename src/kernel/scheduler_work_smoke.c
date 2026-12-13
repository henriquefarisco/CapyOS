#include "kernel/scheduler_work.h"

#ifdef CAPYOS_SMP_LOAD_SMOKE
#include "arch/x86_64/smp.h"
#include "arch/x86_64/timebase.h"
#include "drivers/serial/serial_com1.h"
#include "drivers/input/mouse.h"

enum { WAVE_SIZE = 16, WAVES = 3 };
static struct scheduler_work work[WAVE_SIZE + 1];
static _Alignas(16) uint8_t stacks[WAVE_SIZE + 1][SCHED_WORK_STACK_BYTES];
static unsigned running, overlap;
static uint64_t outputs[WAVE_SIZE + 1];
static void burn(void *argument);
static void number(unsigned value);

#ifdef CAPYOS_DESKTOP_LOAD_SMOKE
static int desktop_running;
static unsigned rendered;
static uint64_t worst_gap;
static uint64_t last_frame;
static uint64_t phase_start;
static uint64_t phase_max[DESKTOP_LOAD_PHASES];
static uint64_t app_start;
static uint64_t app_max;
static unsigned slow_app;
static int browser_ready;
static unsigned missed;

void scheduler_work_smoke_desktop_phase(enum scheduler_work_desktop_phase phase) {
  const uint64_t now = x64_timebase_now_us();
  const uint64_t duration = now - phase_start;
  if (duration > phase_max[phase]) phase_max[phase] = duration;
  phase_start = now;
}

void scheduler_work_smoke_desktop_start(void) {
  desktop_running = 1;
  for (unsigned i = 1; i <= WAVE_SIZE; ++i) {
    if (scheduler_work_smoke_seed(&work[i], stacks[i], burn,
                                  (void *)(uintptr_t)i) != 0) {
      com1_puts("[desktop-load] fail could not seed work\n");
      desktop_running = 0;
      return;
    }
  }
  mouse_set_position(200, 180);
  phase_start = last_frame = x64_timebase_now_us();
  app_start = phase_start;
}

void scheduler_work_smoke_desktop_cursor(int32_t x, int32_t y) {
  if (!desktop_running || x != 200 + (int32_t)(rendered & 1u) || y != 180)
    return;
  const uint64_t now = x64_timebase_now_us();
  if (now - last_frame >= 16000u) ++missed;
  if (now - last_frame > worst_gap) worst_gap = now - last_frame;
  last_frame = now;
  ++rendered;
  mouse_set_position(200 + (int32_t)(rendered & 1u), 180);
}

void scheduler_work_smoke_desktop_app(unsigned index) {
  const uint64_t now = x64_timebase_now_us();
  if (now - app_start > app_max) {
    app_max = now - app_start;
    slow_app = index;
  }
  app_start = now;
}

void scheduler_work_smoke_browser_ready(void) {
  browser_ready = 1;
}

int scheduler_work_smoke_desktop_done(void) {
  if (browser_ready) return 1;
  if (x64_timebase_now_us() - app_start < 20000000u) return 0;
  com1_puts("[desktop-load] fail browser deadline\n");
  return 1;
}

void scheduler_work_smoke_desktop_stop(void) {
  if (!desktop_running) return;
  desktop_running = 0;
  uint64_t trailing_gap = x64_timebase_now_us() - last_frame;
  if (trailing_gap >= 16000u) ++missed;
  if (trailing_gap > worst_gap) worst_gap = trailing_gap;
  for (unsigned i = 1; i <= WAVE_SIZE; ++i) {
    if (scheduler_work_done(&work[i])) continue;
    com1_puts("[desktop-load] fail work incomplete\n");
    return;
  }
  unsigned ap_user_slices = 0;
  for (unsigned cpu = 1; cpu < 4; ++cpu) {
    struct scheduler_work_stats stats;
    scheduler_work_stats(cpu, &stats);
    com1_puts("[desktop-load] user-cpu=");
    number(cpu);
    com1_puts(" slices=");
    number(stats.user_slices);
    com1_puts("\n");
    ap_user_slices += stats.user_slices;
  }
  for (unsigned i = 0; i < TASK_MAX_COUNT; ++i) {
    struct task *task = task_at_index(i);
    if (!task->ap_eligible || task->state == TASK_STATE_UNUSED) continue;
    com1_puts("[desktop-load] task=");
    number(task->pid);
    com1_puts(" state=");
    number(task->state);
    com1_puts(" boundary=");
    number(task->ap_user_boundary);
    com1_puts("\n");
  }
  if (!ap_user_slices) com1_puts("[desktop-load] fail no Ring-3 AP execution\n");
  static const char *const phase_names[DESKTOP_LOAD_PHASES] = {
    "launch", "background", "input", "paint", "other-tasks"
  };
  com1_puts("[desktop-load] max-phase-us");
  for (unsigned i = 0; i < DESKTOP_LOAD_PHASES; ++i) {
    com1_puts(" ");
    com1_puts(phase_names[i]);
    com1_puts("=");
    number((unsigned)phase_max[i]);
  }
  com1_puts(" slowest-app=");
  number(slow_app);
  com1_puts(" app-us=");
  number((unsigned)app_max);
  com1_puts("\n[desktop-load] cursor-frames=");
  number(rendered);
  com1_puts(" max-gap-us=");
  number((unsigned)worst_gap);
  com1_puts(" over-budget=");
  number(missed);
  com1_puts("\n");
  if (rendered >= 8u && worst_gap < 500000u)
    com1_puts("[desktop-load] cursor ready\n");
  else com1_puts("[desktop-load] fail cursor progress\n");
}

#endif

static void number(unsigned value) {
  char buf[10];
  unsigned n = 0;
  do {
    buf[n++] = (char)('0' + value % 10);
    value /= 10;
  } while (value);
  while (n) com1_putc(buf[--n]);
}

static void burn(void *argument) {
  unsigned index = (unsigned)(uintptr_t)argument;
  uint64_t value = 1 + index;
  if (__atomic_add_fetch(&running, 1u, __ATOMIC_ACQ_REL) > 1u)
    __atomic_store_n(&overlap, 1u, __ATOMIC_RELAXED);
  /* Fixed integer + FP work, no I/O or cooperative yield. The local timer
   * is the only way a CPU can run another task before this one finishes. */
  const uint64_t start = x64_timebase_now_us();
  do {
    for (unsigned i = 0; i < 4096; ++i)
      value = value * UINT64_C(2862933555777941757) + i;
    uint64_t restored;
    __asm__ volatile("movq %1, %%xmm12; pause; movq %%xmm12, %0"
                     : "=r"(restored) : "r"(value) : "xmm12");
    if (restored != value) break;
  } while (x64_timebase_now_us() - start < 150000u);
  if (x64_timebase_now_us() - start >= 150000u) outputs[index] = value | 1u;
  __atomic_sub_fetch(&running, 1u, __ATOMIC_RELEASE);
}

static int run_wave(void) {
  for (unsigned i = 0; i <= WAVE_SIZE; ++i) outputs[i] = 0;
  for (unsigned i = 1; i <= WAVE_SIZE; ++i) {
    if (scheduler_work_smoke_seed(&work[i], stacks[i], burn,
                                   (void *)(uintptr_t)i) != 0) return -1;
  }
  if (scheduler_work_smoke_bsp(&work[0], stacks[0], burn, NULL) <= 0) return -1;

  uint64_t start = x64_timebase_now_us();
  for (unsigned i = 0; i <= WAVE_SIZE; ++i) {
    while (!scheduler_work_done(&work[i])) {
      if (!i) (void)scheduler_work_smoke_bsp(NULL, NULL, NULL, NULL);
      if (x64_timebase_now_us() - start >= 8000000u) return -1;
      __asm__ volatile("pause");
    }
    if (!outputs[i]) return -1;
  }
  return 0;
}

void scheduler_work_smoke(void) {
  if (smp_online_count() != 4) {
    com1_puts("[smp-load] fail online cores\n");
    return;
  }
  for (unsigned wave = 1; wave <= WAVES; ++wave) {
    if (run_wave() != 0) {
      com1_puts("[smp-load] fail work incomplete\n");
      return;
    }
    com1_puts("[smp-load] progress=");
    number(wave * (WAVE_SIZE + 1));
    com1_puts("\n");
  }
  if (!__atomic_load_n(&overlap, __ATOMIC_RELAXED)) {
    com1_puts("[smp-load] fail no overlap\n");
    return;
  }
  unsigned completed = 0;
  for (unsigned cpu = 0; cpu < 4; ++cpu) {
    struct scheduler_work_stats stats;
    scheduler_work_stats(cpu, &stats);
    if (!stats.completed || (cpu != 0 && stats.slices <= stats.completed)) {
      com1_puts("[smp-load] fail no timer preemption or no completions\n");
      return;
    }
    completed += stats.completed;
    com1_puts("[smp-load] cpu=");
    number(cpu);
    com1_puts(" completed=");
    number(stats.completed);
    com1_puts(" slices=");
    number(stats.slices);
    com1_puts("\n");
  }
  com1_puts("[smp-load] pass completed=");
  number(completed);
  com1_puts(" migrations=");
  number(scheduler_work_migrations());
  com1_puts("\n");
}
#endif

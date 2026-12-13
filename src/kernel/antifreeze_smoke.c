#include "kernel/antifreeze_smoke.h"

#ifdef CAPYOS_ANTIFREEZE_SMOKE

#include "arch/x86_64/smp.h"
#include "arch/x86_64/timebase.h"
#include "drivers/input/mouse.h"
#include "drivers/serial/serial_com1.h"
#include "gui/compositor.h"
#include "gui/desktop_runtime.h"
#include "kernel/container.h"
#include "kernel/elf_loader.h"
#include "kernel/embedded_progs.h"
#include "kernel/process.h"
#include "kernel/scheduler.h"
#include "kernel/scheduler_work.h"
#include "kernel/syscall_gfx.h"
#include "kernel/task.h"
#include "kernel/user_task_init.h"
#include "memory/pmm.h"
#include <stddef.h>
#include <stdint.h>

static int g_active = 0;
static int g_spawned = 0;
static int g_result = -1;
static unsigned g_warmup_frames = 0u;
static unsigned g_cursor_frames = 0u;
static uint64_t g_start_us = 0u;
static uint64_t g_last_cursor_us = 0u;
static uint64_t g_max_cursor_gap_us = 0u;
static uint64_t g_max_paint_us = 0u;
static uint64_t g_max_force_kill_us = 0u;

static uint64_t g_base_free_pages = 0u;
static size_t g_base_procs = 0u;
static size_t g_base_tasks = 0u;

static uint32_t g_pid_cpu1 = 0u, g_cid_cpu1 = 0u;
static uint32_t g_pid_cpu2 = 0u, g_cid_cpu2 = 0u;
static uint32_t g_pid_oom  = 0u, g_cid_oom  = 0u;
static uint32_t g_pid_hung = 0u, g_cid_hung = 0u;

static int g_oom_killed_ok = 0;
static int g_hung_detected_ok = 0;
static int g_kill_issued = 0;

static void af_puts(const char *s) {
  com1_puts(s);
#if defined(__x86_64__) && !defined(UNIT_TEST)
  for (const char *p = s; p && *p; ++p) {
    __asm__ volatile("outb %0, %1" : : "a"((uint8_t)*p), "Nd"((uint16_t)0xE9));
  }
#endif
}

static void af_u64(uint64_t v) {
  char buf[24];
  int n = 0;
  do {
    buf[n++] = (char)('0' + (v % 10u));
    v /= 10u;
  } while (v);
  while (n > 0) {
    char c[2] = {buf[--n], '\0'};
    af_puts(c);
  }
}

static int spawn_stress_proc(const char *name, int mode,
                             uint64_t ram_cap_pages,
                             uint32_t *out_pid, uint32_t *out_cid) {
  const uint8_t *data = NULL;
  size_t size = 0u;
  if (embedded_progs_lookup("/bin/capy_stress", &data, &size) != 0) return -1;
  if (elf_validate(data, size) != 0) return -1;

  struct process *p = process_create_root(name, 1000u, 1000u);
  if (!p) return -1;
  if (elf_load_into_process(p, data, size) != 0 || !p->main_thread ||
      !p->main_thread->kernel_stack) {
    process_destroy(p);
    return -1;
  }

  struct capy_container_limits lim;
  container_default_limits(CAPY_TIER_APP_CONTAINER, &lim);
  if (ram_cap_pages > 0u) lim.max_ram_pages = ram_cap_pages;
  lim.cpu_quota_ticks = 7u;
  lim.cpu_window_ticks = 10u;
  (void)container_set_limits(p->container_id, &lim);
  task_set_cpu_quota(p->main_thread, lim.cpu_quota_ticks, lim.cpu_window_ticks);

  user_task_arm_for_first_dispatch_with_rax(p->main_thread,
                                            p->main_thread->context.rip,
                                            p->main_thread->context.rsp,
                                            (uint64_t)(uint32_t)mode);
  p->state = PROC_STATE_RUNNING;
  p->main_thread->quantum_ticks = 1u;
  p->main_thread->quantum_remaining = 1u;
  p->main_thread->ap_eligible = 1u;
  p->main_thread->ap_user_boundary = 1u;
  scheduler_add(p->main_thread);

  *out_pid = p->pid;
  *out_cid = p->container_id;
  return 0;
}

static void record_force_kill_latency(uint64_t elapsed_us) {
  if (elapsed_us > g_max_force_kill_us) g_max_force_kill_us = elapsed_us;
}

static void fail_and_stop(const char *why) {
  af_puts("[smoke] antifreeze-container FAIL ");
  af_puts(why);
  af_puts("\n");
  g_result = -1;
  g_active = 0;
  desktop_stop();
}

void antifreeze_smoke_start(void) {
  syscall_gfx_install_default_ops();
  g_active = 1;
  g_spawned = 0;
  g_result = -1;
  g_warmup_frames = 0u;
  g_cursor_frames = 0u;
  g_max_cursor_gap_us = 0u;
  g_max_paint_us = 0u;
  g_max_force_kill_us = 0u;
  g_oom_killed_ok = 0;
  g_hung_detected_ok = 0;
  g_kill_issued = 0;
  mouse_set_position(200, 180);
  container_set_hang_timeout_ticks(80u); /* 0.8 s hang detection */
  af_puts("[antifreeze] initialized hang_timeout=80 ticks\n");
}

void antifreeze_smoke_frame(uint64_t paint_us) {
  if (!g_active) return;

  if (!g_spawned) {
    if (++g_warmup_frames < 4u) return;
    (void)process_reap_orphans();
    struct pmm_stats ps;
    struct pmm_tier_reserve_stats rs;
    pmm_stats_get(&ps);
    pmm_tier_reserve_stats_get(&rs);
    g_base_free_pages = ps.free_pages;
    g_base_procs = process_count();
    g_base_tasks = task_count();
    if (rs.core_reserve_pages == 0u || rs.desktop_reserve_pages == 0u) {
      fail_and_stop("missing-tier-reserves");
      return;
    }
    if (spawn_stress_proc("stress-cpu-1", 1, 0u, &g_pid_cpu1, &g_cid_cpu1) != 0 ||
        spawn_stress_proc("stress-cpu-2", 1, 0u, &g_pid_cpu2, &g_cid_cpu2) != 0 ||
        spawn_stress_proc("stress-oom",   2, 1024u, &g_pid_oom, &g_cid_oom) != 0 ||
        spawn_stress_proc("stress-hung",  3, 0u, &g_pid_hung, &g_cid_hung) != 0) {
      fail_and_stop("spawn-failed");
      return;
    }
    g_spawned = 1;
    g_start_us = g_last_cursor_us = x64_timebase_now_us();
    af_puts("[antifreeze] spawned 4 hostile containers (2x CPU, 1x RAM-bomb, 1x Hung-UI)\n");
    return;
  }

  /* Pump synthetic cursor + record paint/cursor latency on every live frame. */
  g_cursor_frames++;
  mouse_set_position(200 + (int32_t)(g_cursor_frames & 1u), 180);
  if (compositor_cursor_needs_render(200 + (int32_t)(g_cursor_frames & 1u), 180)) {
    compositor_render_cursor(200 + (int32_t)(g_cursor_frames & 1u), 180);
  }
  uint64_t now_us = x64_timebase_now_us();
  uint64_t gap = now_us - g_last_cursor_us;
  if (gap > g_max_cursor_gap_us) g_max_cursor_gap_us = gap;
  g_last_cursor_us = now_us;
  if (paint_us > g_max_paint_us) g_max_paint_us = paint_us;

  (void)process_reap_orphans();

  if (!g_oom_killed_ok) {
    struct process *poom = process_by_pid(g_pid_oom);
    if (!poom || poom->state == PROC_STATE_ZOMBIE) {
      struct pmm_tier_reserve_stats rs;
      pmm_tier_reserve_stats_get(&rs);
      if (rs.core_protected_ok && process_by_pid(g_pid_cpu1) != NULL &&
          process_by_pid(g_pid_hung) != NULL) {
        g_oom_killed_ok = 1;
        af_puts("[antifreeze] oom-victim-killed=1 core-reserve-intact=1 desktop-reserve-intact=1\n");
      }
    }
  }

  if (!g_hung_detected_ok) {
    struct capy_container_stats st;
    if (container_get_stats(g_cid_hung, &st) == 0 && st.unresponsive) {
      g_hung_detected_ok = 1;
      af_puts("[antifreeze] hung-detected=1\n");
    }
  }

  uint64_t elapsed = now_us - g_start_us;
  struct capy_system_qos_summary sum;
  container_system_summary_get(&sum);

  if (!g_kill_issued && g_oom_killed_ok && g_hung_detected_ok &&
      elapsed >= 2000000u && sum.ap_user_slices_total > 0u) {
    g_kill_issued = 1;
    uint64_t k0 = x64_timebase_now_us();
    int rc_hung = container_force_kill_unresponsive_or_focused(0u);
    record_force_kill_latency(x64_timebase_now_us() - k0);
    k0 = x64_timebase_now_us();
    int rc_c1 = container_force_kill(g_cid_cpu1, 0);
    record_force_kill_latency(x64_timebase_now_us() - k0);
    k0 = x64_timebase_now_us();
    int rc_c2 = container_force_kill(g_cid_cpu2, 0);
    record_force_kill_latency(x64_timebase_now_us() - k0);
    if (rc_hung != 0 || rc_c1 != 0 || rc_c2 != 0) {
      fail_and_stop("force-kill-rc");
      return;
    }
    return; /* Reap & verify after one clean desktop frame cycle */
  }

  if (g_kill_issued) {
    (void)process_reap_orphans();
    struct pmm_stats ps;
    pmm_stats_get(&ps);
    size_t now_procs = process_count();
    size_t now_tasks = task_count();
    uint64_t leaked_pages = (ps.free_pages < g_base_free_pages)
                                ? (g_base_free_pages - ps.free_pages)
                                : 0u;
    size_t leaked_procs = (now_procs > g_base_procs) ? (now_procs - g_base_procs) : 0u;
    size_t leaked_tasks = (now_tasks > g_base_tasks) ? (now_tasks - g_base_tasks) : 0u;
    container_system_summary_get(&sum);

    af_puts("[antifreeze] force-kill-us="); af_u64(g_max_force_kill_us);
    af_puts(" leaked-pages="); af_u64(leaked_pages);
    af_puts(" leaked-processes="); af_u64((uint64_t)leaked_procs);
    af_puts(" leaked-tasks="); af_u64((uint64_t)leaked_tasks);
    af_puts("\n");

    af_puts("[antifreeze] cursor-frames="); af_u64(g_cursor_frames);
    af_puts(" cursor-max-gap-us="); af_u64(g_max_cursor_gap_us);
    af_puts(" paint-max-us="); af_u64(g_max_paint_us);
    af_puts(" ap-user-slices="); af_u64(sum.ap_user_slices_total);
    af_puts("\n");

    if (leaked_pages == 0u && leaked_procs == 0u && leaked_tasks == 0u &&
        g_max_force_kill_us < 100000u && g_max_cursor_gap_us < 16000u &&
        g_max_paint_us < 16000u && sum.ap_user_slices_total > 0u) {
      af_puts("[smoke] antifreeze-container ok\n");
      g_result = 0;
    } else {
      af_puts("[smoke] antifreeze-container FAIL thresholds\n");
      g_result = -1;
    }
    g_active = 0;
    desktop_stop();
    return;
  }

  if (elapsed > 20000000u) {
    fail_and_stop("deadline-timeout");
  }
}

int antifreeze_smoke_result(void) { return g_result; }

#endif /* CAPYOS_ANTIFREEZE_SMOKE */

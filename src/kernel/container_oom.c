#include "kernel/container.h"
#include "kernel/process.h"
#include "kernel/task.h"
#if defined(__x86_64__) && !defined(UNIT_TEST)
#include "arch/x86_64/timebase.h"
#include "drivers/serial/serial_com1.h"
#include "kernel/log/klog.h"
#include "kernel/scheduler_work.h"
#endif
#include <stddef.h>
#include <stdint.h>

static uint64_t oom_now_us(void) {
#if defined(__x86_64__) && !defined(UNIT_TEST)
  return x64_timebase_now_us();
#else
  return 1u;
#endif
}

static void oom_cancel_ap(struct task *t) {
#if defined(__x86_64__) && !defined(UNIT_TEST)
  if (t && t->state == TASK_STATE_ON_AP) {
    scheduler_work_cancel_user(t);
  }
#else
  (void)t;
#endif
}

uint32_t container_select_oom_victim(uint32_t requesting_container_id) {
  struct capy_container_stats req;
  if (requesting_container_id != 0u &&
      container_get_stats(requesting_container_id, &req) == 0 &&
      req.tier >= CAPY_TIER_APP_CONTAINER &&
      req.max_ram_pages > 0u && req.rss_pages >= req.max_ram_pages) {
    return req.id;
  }

  struct container_iter it;
  struct capy_container_stats st;
  uint32_t best_t3_id = 0u;
  uint64_t best_t3_score = 0u;
  uint32_t best_t2_id = 0u;
  uint64_t best_t2_score = 0u;

  for (int ok = container_iter_first(&it, &st); ok;
       ok = container_iter_next(&it, &st)) {
    if (st.state == CONTAINER_STATE_TERMINATING ||
        st.state == CONTAINER_STATE_OOM_KILLED) {
      continue;
    }
    if (st.tier < CAPY_TIER_APP_CONTAINER) continue; /* NEVER kill Core/Desktop */
    uint64_t score = st.rss_pages + (st.id == requesting_container_id ? 1u : 0u);
    if (st.max_ram_pages > 0u && st.rss_pages >= st.max_ram_pages) {
      score += 1ULL << 30;
    }
    if (st.tier == CAPY_TIER_BACKGROUND_WORKER) {
      if (best_t3_id == 0u || score > best_t3_score) {
        best_t3_id = st.id;
        best_t3_score = score;
      }
    } else if (st.tier == CAPY_TIER_APP_CONTAINER) {
      if (best_t2_id == 0u || score > best_t2_score) {
        best_t2_id = st.id;
        best_t2_score = score;
      }
    }
  }

  return best_t3_id ? best_t3_id : best_t2_id;
}

int container_force_kill(uint32_t container_id, int is_oom) {
  uint32_t owner_pid = 0u;
  if (container_internal_mark_terminating(container_id, is_oom, &owner_pid) != 0) {
    return -1;
  }

  uint64_t t0 = oom_now_us();
  int killed_any = 0;

  /* Collect and kill every process belonging to this container, stopping any
   * AP Ring-3 execution before freeing windows/FDs/address spaces. */
  for (size_t i = 0; i < PROCESS_MAX; ++i) {
    struct process *p = process_at_index(i);
    if (!p || p->state == PROC_STATE_UNUSED || p->container_id != container_id) {
      continue;
    }
    if (p->main_thread) oom_cancel_ap(p->main_thread);
    /* Self-termination cannot synchronously destroy its own active CR3 from
     * inside its own syscall; mark it orphaned/zombie for immediate reaper cleanup
     * when caller is inside that container, or kill non-current processes now. */
    if (p != process_current() &&
        (!p->main_thread || p->main_thread != task_current())) {
      process_orphan(p);
      if (process_kill(p->pid, 9) == 0) killed_any = 1;
    } else {
      for (int fd = 0; fd < PROCESS_FD_MAX; ++fd) process_fd_free(p, fd);
      killed_any = 1;
    }
  }

  (void)process_reap_orphans();
  uint64_t elapsed_us = oom_now_us() - t0;
  container_internal_note_kill(container_id, is_oom, elapsed_us);

#if defined(__x86_64__) && !defined(UNIT_TEST)
  klog_dec(KLOG_WARN,
           is_oom ? "[container] selective-oom killed pid="
                  : "[container] force-kill pid=",
           owner_pid);
#endif
  return killed_any ? 0 : 0;
}

int container_handle_oom_fault(uint32_t container_id) {
  uint32_t victim = container_select_oom_victim(container_id);
  if (victim == 0u) return -1;
  if (victim != container_id) {
    return container_force_kill(victim, 1);
  }
  /* Requesting container is itself the victim: mark OOM and let caller fault
   * handler abort the current Ring-3 task cleanly via process_exit(137). */
  uint32_t owner_pid = 0u;
  if (container_internal_mark_terminating(victim, 1, &owner_pid) == 0) {
    container_internal_note_kill(victim, 1, 0u);
#if defined(__x86_64__) && !defined(UNIT_TEST)
    klog_dec(KLOG_WARN, "[container] quota/oom terminated pid=", owner_pid);
#endif
  }
  return 0;
}

int container_force_kill_by_pid(uint32_t pid, int is_oom) {
  struct process *p = process_by_pid(pid);
  if (!p) return -1;
  if (p->container_id != 0u) {
    return container_force_kill(p->container_id, is_oom);
  }
  if (p->main_thread && p->main_thread->qos_tier < CAPY_TIER_APP_CONTAINER) {
    return -1;
  }
  oom_cancel_ap(p->main_thread);
  return process_kill(pid, 9);
}

int container_force_kill_unresponsive_or_focused(uint32_t focused_pid) {
  struct container_iter it;
  struct capy_container_stats st;
  uint32_t hung_id = 0u;
  for (int ok = container_iter_first(&it, &st); ok;
       ok = container_iter_next(&it, &st)) {
    if (st.tier >= CAPY_TIER_APP_CONTAINER && st.unresponsive) {
      if (focused_pid != 0u && st.owner_pid == focused_pid) {
        return container_force_kill(st.id, 0);
      }
      if (hung_id == 0u) hung_id = st.id;
    }
  }
  if (hung_id != 0u) return container_force_kill(hung_id, 0);
  if (focused_pid != 0u &&
      container_get_by_pid(focused_pid, &st) == 0 &&
      st.tier >= CAPY_TIER_APP_CONTAINER) {
    return container_force_kill(st.id, 0);
  }
  return -1;
}

#include "kernel/container.h"
#include "kernel/process.h"
#include "kernel/task.h"
#include "memory/pmm.h"
#include "memory/vmm.h"
#if defined(__x86_64__) && !defined(UNIT_TEST)
#include "arch/x86_64/smp.h"
#include "kernel/scheduler_work.h"
#endif
#include <stddef.h>
#include <stdint.h>

struct capy_container_slot {
  uint32_t id;
  uint32_t owner_pid;
  uint32_t process_count;
  uint32_t tier;
  enum container_state state;
  char name[CONTAINER_NAME_MAX];
  struct capy_container_limits limits;
  uint64_t rss_pages;
  uint64_t shm_pages;
  uint64_t shm_dup_pages;
  uint64_t peak_rss_pages;
  uint64_t cpu_ticks_bsp;
  uint64_t cpu_ticks_ap;
  uint64_t cpu_window_start_tick;
  uint32_t cpu_window_used;
  uint32_t cpu_throttled_count;
  uint32_t open_windows;
  uint32_t oom_events;
  uint8_t has_window;
  uint8_t unresponsive;
  uint64_t last_heartbeat_tick;
  uint64_t created_tick;
  uint64_t last_force_kill_us;
};

static struct capy_container_slot g_containers[CONTAINER_MAX];
static volatile unsigned char g_container_lock = 0;
static uint32_t g_next_container_id = 1u;
static uint64_t g_container_now_tick = 0u;
static uint64_t g_hang_timeout_ticks = CONTAINER_HANG_TIMEOUT_TICKS;
static uint32_t g_oom_kills_total = 0u;
static uint32_t g_force_kills_total = 0u;
static uint64_t g_last_force_kill_us = 0u;

static inline uint64_t c_lock(void) {
  uint64_t flags = 0;
#if defined(__x86_64__) && !defined(UNIT_TEST)
  __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags) :: "memory");
#endif
  while (__atomic_test_and_set(&g_container_lock, __ATOMIC_ACQUIRE)) {
#if defined(__x86_64__) && !defined(UNIT_TEST)
    __asm__ volatile("pause" ::: "memory");
#endif
  }
  return flags;
}

static inline void c_unlock(uint64_t flags) {
  __atomic_clear(&g_container_lock, __ATOMIC_RELEASE);
#if defined(__x86_64__) && !defined(UNIT_TEST)
  if (flags & 0x200u) __asm__ volatile("sti" ::: "memory");
#else
  (void)flags;
#endif
}

static void c_memset(void *dst, int val, size_t n) {
  uint8_t *p = (uint8_t *)dst;
  for (size_t i = 0; i < n; ++i) p[i] = (uint8_t)val;
}

static void c_strcpy(char *dst, const char *src, size_t cap) {
  size_t i = 0;
  if (!dst || cap == 0) return;
  if (src) {
    while (i + 1u < cap && src[i]) {
      dst[i] = src[i];
      ++i;
    }
  }
  dst[i] = '\0';
}

static struct capy_container_slot *find_slot_locked(uint32_t id) {
  if (id == 0u) return NULL;
  for (size_t i = 0; i < CONTAINER_MAX; ++i) {
    if (g_containers[i].state != CONTAINER_STATE_UNUSED &&
        g_containers[i].id == id) {
      return &g_containers[i];
    }
  }
  return NULL;
}

static enum task_priority tier_to_task_priority(enum capy_qos_tier tier) {
  switch (tier) {
    case CAPY_TIER_CORE_CRITICAL:     return TASK_PRIORITY_REALTIME;
    case CAPY_TIER_DESKTOP_INTERACTIVE: return TASK_PRIORITY_HIGH;
    case CAPY_TIER_BACKGROUND_WORKER: return TASK_PRIORITY_LOW;
    case CAPY_TIER_APP_CONTAINER:
    default:                          return TASK_PRIORITY_NORMAL;
  }
}

static uint32_t count_open_fds_for_container_locked(uint32_t id) {
  uint32_t count = 0;
  for (size_t i = 0; i < PROCESS_MAX; ++i) {
    struct process *p = process_at_index(i);
    if (!p || p->state == PROC_STATE_UNUSED || p->container_id != id) continue;
    for (int fd = 3; fd < PROCESS_FD_MAX; ++fd) {
      if (p->fds[fd].type != FD_TYPE_FREE) count++;
    }
  }
  return count;
}

static uint64_t sum_rss_for_container_locked(uint32_t id) {
  uint64_t sum = 0;
  const struct capy_container_slot *s = find_slot_locked(id);
  for (size_t i = 0; i < PROCESS_MAX; ++i) {
    struct process *p = process_at_index(i);
    if (!p || p->state == PROC_STATE_UNUSED || p->container_id != id) continue;
    if (p->address_space) sum += p->address_space->rss_pages;
  }
  if (s) {
    uint64_t total = sum + s->shm_pages;
    if (total < sum) total = UINT64_MAX;
    sum = (total >= s->shm_dup_pages) ? (total - s->shm_dup_pages) : s->shm_pages;
  }
  return sum;
}

static void fill_stats_locked(const struct capy_container_slot *s,
                              struct capy_container_stats *out) {
  out->id = s->id;
  out->owner_pid = s->owner_pid;
  out->process_count = s->process_count;
  out->tier = s->tier;
  out->state = s->state;
  c_strcpy(out->name, s->name, sizeof(out->name));
  out->rss_pages = s->rss_pages;
  out->peak_rss_pages = s->peak_rss_pages;
  out->max_ram_pages = s->limits.max_ram_pages;
  out->cpu_ticks_bsp = s->cpu_ticks_bsp;
  out->cpu_ticks_ap = s->cpu_ticks_ap;
  out->cpu_quota_ticks = s->limits.cpu_quota_ticks;
  out->cpu_window_ticks = s->limits.cpu_window_ticks;
  out->cpu_window_used = s->cpu_window_used;
  out->cpu_throttled_count = s->cpu_throttled_count;
  out->open_fds = count_open_fds_for_container_locked(s->id);
  out->max_fds = s->limits.max_fds;
  out->open_windows = s->open_windows;
  out->max_windows = s->limits.max_windows;
  out->capabilities = s->limits.capabilities;
  out->oom_events = s->oom_events;
  out->has_window = s->has_window;
  out->unresponsive = s->unresponsive;
  out->last_heartbeat_tick = s->last_heartbeat_tick;
  out->created_tick = s->created_tick;
  out->last_force_kill_us = s->last_force_kill_us;
}

void container_init(void) {
  uint64_t flags = c_lock();
  c_memset(g_containers, 0, sizeof(g_containers));
  g_next_container_id = 1u;
  g_container_now_tick = 0u;
  g_hang_timeout_ticks = CONTAINER_HANG_TIMEOUT_TICKS;
  g_oom_kills_total = 0u;
  g_force_kills_total = 0u;
  g_last_force_kill_us = 0u;
  c_unlock(flags);
}

void container_default_limits(enum capy_qos_tier tier,
                              struct capy_container_limits *out) {
  if (!out) return;
  struct pmm_tier_reserve_stats rs;
  pmm_tier_reserve_stats_get(&rs);
  uint64_t user_pages = rs.user_available_pages;
  if (user_pages == 0u) {
    struct pmm_stats ps;
    pmm_stats_get(&ps);
    user_pages = ps.free_pages;
  }

  c_memset(out, 0, sizeof(*out));
  switch (tier) {
    case CAPY_TIER_CORE_CRITICAL:
      out->max_ram_pages = 0u;
      out->cpu_quota_ticks = 0u;
      out->cpu_window_ticks = 0u;
      out->cpu_shares = 1024u;
      out->max_fds = PROCESS_FD_MAX;
      out->max_windows = 32u;
      out->capabilities = CONTAINER_CAP_DEFAULT_APP;
      break;
    case CAPY_TIER_DESKTOP_INTERACTIVE:
      out->max_ram_pages = 0u;
      out->cpu_quota_ticks = 0u;
      out->cpu_window_ticks = 0u;
      out->cpu_shares = 512u;
      out->max_fds = PROCESS_FD_MAX;
      out->max_windows = 32u;
      out->capabilities = CONTAINER_CAP_DEFAULT_APP;
      break;
    case CAPY_TIER_BACKGROUND_WORKER: {
      /* P05: adaptive quota after Core/Desktop reserves are protected. */
      uint64_t cap = (user_pages > 0u) ? (user_pages / 5u) : 4096u;
      uint64_t ceil_pages = (user_pages >= 393216u) ? 65536u : 32768u;
      if (cap > ceil_pages) cap = ceil_pages;
      if (cap < 256u && user_pages >= 256u) cap = 256u;
      out->max_ram_pages = cap;
      out->cpu_quota_ticks = 5u;
      out->cpu_window_ticks = 10u;
      out->cpu_shares = 64u;
      out->max_fds = 64u;
      out->max_windows = 2u;
      out->capabilities = CONTAINER_CAP_WORKER_RESTRICTED;
      break;
    }
    case CAPY_TIER_APP_CONTAINER:
    default: {
      /* P05: scale app-family ceiling on 2 GiB (>192 MiB) and 4 GiB systems
       * while never consuming Tiers 0/1 Core/Desktop reserves. */
      uint64_t cap = (user_pages > 0u) ? (user_pages / 3u) : 8192u;
      uint64_t ceil_pages = 49152u; /* 192 MiB on <= 1 GiB */
      if (user_pages >= 786432u) ceil_pages = 262144u;      /* 1 GiB on ~4 GiB */
      else if (user_pages >= 393216u) ceil_pages = 131072u; /* 512 MiB on ~2 GiB */
      if (cap > ceil_pages) cap = ceil_pages;
      if (cap < 512u && user_pages >= 512u) cap = 512u;
      out->max_ram_pages = cap;
      out->cpu_quota_ticks = 7u;
      out->cpu_window_ticks = 10u;
      out->cpu_shares = 256u;
      out->max_fds = PROCESS_FD_MAX;
      out->max_windows = 32u;
      out->capabilities = CONTAINER_CAP_DEFAULT_APP;
      break;
    }
  }
}

uint32_t container_create_for_process(struct process *proc,
                                      enum capy_qos_tier tier,
                                      const struct capy_container_limits *limits) {
  if (!proc) return 0u;
  struct capy_container_limits resolved;
  if (limits) resolved = *limits;
  else container_default_limits(tier, &resolved);

  uint64_t flags = c_lock();
  if (proc->container_id != 0u) {
    struct capy_container_slot *prev = find_slot_locked(proc->container_id);
    if (prev) {
      if (prev->process_count > 0u) prev->process_count--;
      if (prev->process_count == 0u) c_memset(prev, 0, sizeof(*prev));
    }
    proc->container_id = 0u;
  }

  struct capy_container_slot *slot = NULL;
  for (size_t i = 0; i < CONTAINER_MAX; ++i) {
    if (g_containers[i].state == CONTAINER_STATE_UNUSED) {
      slot = &g_containers[i];
      break;
    }
  }
  if (!slot) {
    c_unlock(flags);
    return 0u;
  }

  c_memset(slot, 0, sizeof(*slot));
  slot->id = g_next_container_id++;
  if (g_next_container_id == 0u) g_next_container_id = 1u;
  slot->owner_pid = proc->pid;
  slot->process_count = 1u;
  slot->tier = (uint32_t)tier;
  slot->state = CONTAINER_STATE_ACTIVE;
  c_strcpy(slot->name, proc->name, sizeof(slot->name));
  slot->limits = resolved;
  slot->created_tick = g_container_now_tick;
  slot->last_heartbeat_tick = g_container_now_tick;
  slot->cpu_window_start_tick = g_container_now_tick;
  if (proc->address_space) {
    slot->rss_pages = proc->address_space->rss_pages;
    slot->peak_rss_pages = slot->rss_pages;
  }

  proc->container_id = slot->id;
  if (proc->main_thread) {
    proc->main_thread->qos_tier = (uint32_t)tier;
    proc->main_thread->container_id = slot->id;
    proc->main_thread->priority = tier_to_task_priority(tier);
    if (resolved.cpu_quota_ticks > 0u && resolved.cpu_window_ticks > 0u) {
      task_set_cpu_quota(proc->main_thread, resolved.cpu_quota_ticks,
                         resolved.cpu_window_ticks);
    } else {
      task_set_cpu_quota(proc->main_thread, 0u, 0u);
    }
  }

  uint32_t cid = slot->id;
  c_unlock(flags);
  return cid;
}

int container_attach_child(struct process *child, const struct process *parent) {
  if (!child || !parent || parent->container_id == 0u) return -1;
  uint64_t flags = c_lock();
  struct capy_container_slot *s = find_slot_locked(parent->container_id);
  if (!s || s->state == CONTAINER_STATE_TERMINATING ||
      s->state == CONTAINER_STATE_OOM_KILLED) {
    c_unlock(flags);
    return -1;
  }
  s->process_count++;
  child->container_id = s->id;
  if (child->main_thread) {
    child->main_thread->container_id = s->id;
    child->main_thread->qos_tier = s->tier;
    child->main_thread->priority = tier_to_task_priority((enum capy_qos_tier)s->tier);
    if (s->limits.cpu_quota_ticks > 0u && s->limits.cpu_window_ticks > 0u) {
      task_set_cpu_quota(child->main_thread, s->limits.cpu_quota_ticks,
                         s->limits.cpu_window_ticks);
    }
  }
  s->rss_pages = sum_rss_for_container_locked(s->id);
  if (s->rss_pages > s->peak_rss_pages) s->peak_rss_pages = s->rss_pages;
  c_unlock(flags);
  return 0;
}

void container_detach_process(struct process *proc) {
  if (!proc || proc->container_id == 0u) return;
  uint64_t flags = c_lock();
  uint32_t cid = proc->container_id;
  proc->container_id = 0u;
  if (proc->main_thread) proc->main_thread->container_id = 0u;
  struct capy_container_slot *s = find_slot_locked(cid);
  if (s) {
    if (s->process_count > 0u) s->process_count--;
    if (s->process_count == 0u) {
      c_memset(s, 0, sizeof(*s));
    } else {
      s->rss_pages = sum_rss_for_container_locked(cid);
    }
  }
  c_unlock(flags);
}

int container_set_limits(uint32_t container_id,
                         const struct capy_container_limits *limits) {
  if (!limits || container_id == 0u) return -1;
  uint64_t flags = c_lock();
  struct capy_container_slot *s = find_slot_locked(container_id);
  if (!s) {
    c_unlock(flags);
    return -1;
  }
  s->limits = *limits;
  for (size_t i = 0; i < PROCESS_MAX; ++i) {
    struct process *p = process_at_index(i);
    if (!p || p->state == PROC_STATE_UNUSED || p->container_id != container_id)
      continue;
    if (p->main_thread) {
      task_set_cpu_quota(p->main_thread, limits->cpu_quota_ticks,
                         limits->cpu_window_ticks);
    }
  }
  c_unlock(flags);
  return 0;
}

enum capy_qos_tier container_get_tier(uint32_t container_id) {
  if (container_id == 0u) return CAPY_TIER_CORE_CRITICAL;
  uint64_t flags = c_lock();
  struct capy_container_slot *s = find_slot_locked(container_id);
  enum capy_qos_tier t = s ? (enum capy_qos_tier)s->tier : CAPY_TIER_APP_CONTAINER;
  c_unlock(flags);
  return t;
}

const char *container_tier_label(uint32_t tier) {
  switch (tier) {
    case CAPY_TIER_CORE_CRITICAL:      return "T0-CORE";
    case CAPY_TIER_DESKTOP_INTERACTIVE: return "T1-DESK";
    case CAPY_TIER_APP_CONTAINER:      return "T2-APP";
    case CAPY_TIER_BACKGROUND_WORKER:  return "T3-BG";
    default:                           return "T?-UNK";
  }
}

const char *container_state_label(enum container_state state) {
  switch (state) {
    case CONTAINER_STATE_ACTIVE:       return "ACTIVE";
    case CONTAINER_STATE_THROTTLED:    return "THROTTLED";
    case CONTAINER_STATE_UNRESPONSIVE: return "HUNG";
    case CONTAINER_STATE_OOM_KILLED:   return "OOM";
    case CONTAINER_STATE_TERMINATING:  return "KILLING";
    default:                           return "UNUSED";
  }
}

static uint64_t user_available_pages_snapshot(void) {
  struct pmm_tier_reserve_stats rs;
  pmm_tier_reserve_stats_get(&rs);
  if (rs.user_available_pages > 0u) return rs.user_available_pages;
  {
    struct pmm_stats ps;
    pmm_stats_get(&ps);
    return ps.free_pages;
  }
}

static void family_limits_for_tier(enum capy_qos_tier tier,
                                   uint64_t user_pages,
                                   uint64_t *soft_out,
                                   uint64_t *hard_out) {
  uint64_t hard = 0u;
  uint64_t soft = 0u;
  if (tier == CAPY_TIER_APP_CONTAINER) {
    hard = (user_pages * 3u) / 4u;
    soft = (hard * 3u) / 4u;
  } else if (tier == CAPY_TIER_BACKGROUND_WORKER) {
    hard = user_pages / 3u;
    soft = user_pages / 4u;
  }
  if (soft_out) *soft_out = soft;
  if (hard_out) *hard_out = hard;
}

static uint64_t sum_rss_for_tier_locked(uint32_t tier) {
  uint64_t sum = 0u;
  for (size_t i = 0; i < CONTAINER_MAX; ++i) {
    struct capy_container_slot *s = &g_containers[i];
    if (s->state == CONTAINER_STATE_UNUSED || s->tier != tier) continue;
    uint64_t live = sum_rss_for_container_locked(s->id);
    if (live > s->rss_pages) s->rss_pages = live;
    sum += s->rss_pages;
  }
  return sum;
}

void container_family_budget_get(enum capy_qos_tier tier,
                               uint64_t *used_pages,
                               uint64_t *soft_pages,
                               uint64_t *hard_pages) {
  uint64_t user_pages = user_available_pages_snapshot();
  uint64_t soft = 0u, hard = 0u;
  uint64_t used = 0u;
  family_limits_for_tier(tier, user_pages, &soft, &hard);
  {
    uint64_t flags = c_lock();
    used = sum_rss_for_tier_locked((uint32_t)tier);
    c_unlock(flags);
  }
  if (used_pages) *used_pages = used;
  if (soft_pages) *soft_pages = soft;
  if (hard_pages) *hard_pages = hard;
}

int container_check_ram_alloc(uint32_t container_id, uint64_t add_pages) {
  if (container_id == 0u) return 0;
  uint64_t user_pages = user_available_pages_snapshot();
  uint64_t flags = c_lock();
  struct capy_container_slot *s = find_slot_locked(container_id);
  if (!s) {
    c_unlock(flags);
    return 0;
  }
  if (s->state == CONTAINER_STATE_TERMINATING ||
      s->state == CONTAINER_STATE_OOM_KILLED) {
    c_unlock(flags);
    return -1;
  }
  uint64_t current = sum_rss_for_container_locked(container_id);
  if (current > s->rss_pages) s->rss_pages = current;
  uint64_t cap = s->limits.max_ram_pages;
  uint32_t tier = s->tier;
  if (cap > 0u && s->rss_pages + add_pages > cap) {
    s->oom_events++;
    c_unlock(flags);
    return -1;
  }
  if (tier >= CAPY_TIER_APP_CONTAINER && user_pages > 0u) {
    uint64_t fam_hard = 0u;
    uint64_t fam_used = sum_rss_for_tier_locked(tier);
    family_limits_for_tier((enum capy_qos_tier)tier, user_pages, NULL, &fam_hard);
    if (fam_hard > 0u && fam_used + add_pages > fam_hard) {
      s->oom_events++;
      c_unlock(flags);
      return -1;
    }
  }
  c_unlock(flags);
  return pmm_tier_has_headroom(tier, add_pages) ? 0 : -1;
}

int container_charge_shm_pages(uint32_t container_id, uint64_t pages) {
  if (container_id == 0u || pages == 0u) return 0;
  uint64_t user_pages = user_available_pages_snapshot();
  uint32_t tier;
  uint64_t flags = c_lock();
  struct capy_container_slot *s = find_slot_locked(container_id);
  if (!s) {
    c_unlock(flags);
    return 0;
  }
  if (s->state == CONTAINER_STATE_TERMINATING ||
      s->state == CONTAINER_STATE_OOM_KILLED) {
    c_unlock(flags);
    return -1;
  }
  uint64_t current = sum_rss_for_container_locked(container_id);
  if (pages > UINT64_MAX - current || pages > UINT64_MAX - s->shm_pages) {
    s->oom_events++;
    c_unlock(flags);
    return -1;
  }
  tier = s->tier;
  if (s->limits.max_ram_pages > 0u && current + pages > s->limits.max_ram_pages) {
    s->oom_events++;
    c_unlock(flags);
    return -1;
  }
  if (tier >= CAPY_TIER_APP_CONTAINER && user_pages > 0u) {
    uint64_t fam_hard = 0u;
    uint64_t fam_used = sum_rss_for_tier_locked(tier);
    family_limits_for_tier((enum capy_qos_tier)tier, user_pages, NULL, &fam_hard);
    if (fam_hard > 0u && (pages > UINT64_MAX - fam_used || fam_used + pages > fam_hard)) {
      s->oom_events++;
      c_unlock(flags);
      return -1;
    }
  }
  if (!pmm_tier_has_headroom(tier, pages)) {
    c_unlock(flags);
    return -1;
  }
  s->shm_pages += pages;
  s->rss_pages = sum_rss_for_container_locked(container_id);
  if (s->rss_pages > s->peak_rss_pages) s->peak_rss_pages = s->rss_pages;
  c_unlock(flags);
  return 0;
}

void container_uncharge_shm_pages(uint32_t container_id, uint64_t pages) {
  if (container_id == 0u || pages == 0u) return;
  uint64_t flags = c_lock();
  struct capy_container_slot *s = find_slot_locked(container_id);
  if (s) {
    s->shm_pages = (s->shm_pages >= pages) ? (s->shm_pages - pages) : 0u;
    s->rss_pages = sum_rss_for_container_locked(container_id);
  }
  c_unlock(flags);
}

void container_shm_note_vmm_map(uint32_t container_id, uint64_t pages) {
  if (container_id == 0u || pages == 0u) return;
  uint64_t flags = c_lock();
  struct capy_container_slot *s = find_slot_locked(container_id);
  if (s) {
    if (pages <= UINT64_MAX - s->shm_dup_pages) s->shm_dup_pages += pages;
    s->rss_pages = sum_rss_for_container_locked(container_id);
  }
  c_unlock(flags);
}

void container_shm_note_vmm_unmap(uint32_t container_id, uint64_t pages) {
  if (container_id == 0u || pages == 0u) return;
  uint64_t flags = c_lock();
  struct capy_container_slot *s = find_slot_locked(container_id);
  if (s) {
    s->shm_dup_pages = (s->shm_dup_pages >= pages) ? (s->shm_dup_pages - pages) : 0u;
    s->rss_pages = sum_rss_for_container_locked(container_id);
  }
  c_unlock(flags);
}

void container_sync_rss_for_process(const struct process *proc) {
  if (!proc || proc->container_id == 0u) return;
  uint64_t flags = c_lock();
  struct capy_container_slot *s = find_slot_locked(proc->container_id);
  if (s) {
    s->rss_pages = sum_rss_for_container_locked(proc->container_id);
    if (s->rss_pages > s->peak_rss_pages) s->peak_rss_pages = s->rss_pages;
  }
  c_unlock(flags);
}

int container_account_cpu_tick(uint32_t container_id, int on_ap) {
  if (container_id == 0u) return 0;
  uint64_t flags = c_lock();
  struct capy_container_slot *s = find_slot_locked(container_id);
  if (!s) {
    c_unlock(flags);
    return 0;
  }
  if (on_ap) s->cpu_ticks_ap++;
  else s->cpu_ticks_bsp++;

  int throttled = 0;
  if (s->limits.cpu_quota_ticks > 0u && s->limits.cpu_window_ticks > 0u) {
    if (g_container_now_tick < s->cpu_window_start_tick ||
        g_container_now_tick - s->cpu_window_start_tick >=
            s->limits.cpu_window_ticks) {
      s->cpu_window_start_tick = g_container_now_tick;
      s->cpu_window_used = 0u;
      if (s->state == CONTAINER_STATE_THROTTLED) {
        s->state = s->unresponsive ? CONTAINER_STATE_UNRESPONSIVE
                                   : CONTAINER_STATE_ACTIVE;
      }
    }
    s->cpu_window_used++;
    if (s->cpu_window_used >= s->limits.cpu_quota_ticks) {
      throttled = 1;
      s->cpu_throttled_count++;
      if (s->state == CONTAINER_STATE_ACTIVE) s->state = CONTAINER_STATE_THROTTLED;
    }
  }
  c_unlock(flags);
  return throttled;
}

int container_is_throttled(uint32_t container_id) {
  if (container_id == 0u) return 0;
  uint64_t flags = c_lock();
  struct capy_container_slot *s = find_slot_locked(container_id);
  int throttled = 0;
  if (s && s->limits.cpu_quota_ticks > 0u && s->limits.cpu_window_ticks > 0u) {
    if (g_container_now_tick >= s->cpu_window_start_tick &&
        g_container_now_tick - s->cpu_window_start_tick <
            s->limits.cpu_window_ticks &&
        s->cpu_window_used >= s->limits.cpu_quota_ticks) {
      throttled = 1;
    }
  }
  c_unlock(flags);
  return throttled;
}

int container_check_cap(uint32_t container_id, uint32_t cap_bit) {
  if (container_id == 0u) return 1;
  uint64_t flags = c_lock();
  struct capy_container_slot *s = find_slot_locked(container_id);
  int allowed = s ? ((s->limits.capabilities & cap_bit) != 0u) : 1;
  c_unlock(flags);
  return allowed;
}

int container_check_fd_limit(uint32_t container_id, uint32_t current_open) {
  if (container_id == 0u) return 1;
  uint64_t flags = c_lock();
  struct capy_container_slot *s = find_slot_locked(container_id);
  int allowed = 1;
  if (s && s->limits.max_fds > 0u && current_open >= s->limits.max_fds) {
    allowed = 0;
  }
  c_unlock(flags);
  return allowed;
}

int container_check_window_limit(uint32_t container_id, uint32_t current_open) {
  if (container_id == 0u) return 1;
  uint64_t flags = c_lock();
  struct capy_container_slot *s = find_slot_locked(container_id);
  int allowed = 1;
  if (s && s->limits.max_windows > 0u &&
      (s->open_windows >= s->limits.max_windows ||
       current_open >= s->limits.max_windows)) {
    allowed = 0;
  }
  c_unlock(flags);
  return allowed;
}

void container_set_window_count(uint32_t pid, uint32_t open_windows) {
  struct process *p = process_by_pid(pid);
  if (!p || p->container_id == 0u) return;
  uint64_t flags = c_lock();
  struct capy_container_slot *s = find_slot_locked(p->container_id);
  if (s) {
    s->open_windows = open_windows;
    s->has_window = (open_windows > 0u) ? 1u : 0u;
    if (s->has_window) {
      s->last_heartbeat_tick = g_container_now_tick;
      s->unresponsive = 0u;
    }
  }
  c_unlock(flags);
}

void container_set_hang_timeout_ticks(uint64_t ticks) {
  uint64_t flags = c_lock();
  g_hang_timeout_ticks = ticks > 0u ? ticks : CONTAINER_HANG_TIMEOUT_TICKS;
  c_unlock(flags);
}

void container_record_heartbeat(uint32_t pid, uint64_t now_tick) {
  struct process *p = process_by_pid(pid);
  if (!p || p->container_id == 0u) return;
  uint64_t flags = c_lock();
  if (now_tick > g_container_now_tick) g_container_now_tick = now_tick;
  struct capy_container_slot *s = find_slot_locked(p->container_id);
  if (s) {
    s->last_heartbeat_tick = g_container_now_tick;
    s->unresponsive = 0u;
    if (s->state == CONTAINER_STATE_UNRESPONSIVE) s->state = CONTAINER_STATE_ACTIVE;
  }
  c_unlock(flags);
}

void container_watchdog_tick(uint64_t now_tick) {
  uint64_t flags = c_lock();
  if (now_tick > g_container_now_tick) g_container_now_tick = now_tick;
  for (size_t i = 0; i < CONTAINER_MAX; ++i) {
    struct capy_container_slot *s = &g_containers[i];
    if (s->state == CONTAINER_STATE_UNUSED ||
        s->state == CONTAINER_STATE_TERMINATING ||
        s->state == CONTAINER_STATE_OOM_KILLED) {
      continue;
    }
    if (s->tier >= CAPY_TIER_APP_CONTAINER && s->has_window) {
      uint64_t age = (g_container_now_tick >= s->last_heartbeat_tick)
                         ? (g_container_now_tick - s->last_heartbeat_tick)
                         : 0u;
      if (age >= g_hang_timeout_ticks) {
        s->unresponsive = 1u;
        s->state = CONTAINER_STATE_UNRESPONSIVE;
      }
    }
  }
  c_unlock(flags);
}

void container_note_tick(uint64_t now_tick) {
  __atomic_store_n(&g_container_now_tick, now_tick, __ATOMIC_RELAXED);
  if ((now_tick % 10u) == 0u) container_watchdog_tick(now_tick);
}

uint64_t container_current_tick(void) {
  return __atomic_load_n(&g_container_now_tick, __ATOMIC_RELAXED);
}

int container_iter_first(struct container_iter *it,
                         struct capy_container_stats *out) {
  if (!it) return 0;
  it->index = 0u;
  return container_iter_next(it, out);
}

int container_iter_next(struct container_iter *it,
                        struct capy_container_stats *out) {
  if (!it) return 0;
  uint64_t flags = c_lock();
  while (it->index < CONTAINER_MAX) {
    const struct capy_container_slot *s = &g_containers[it->index++];
    if (s->state != CONTAINER_STATE_UNUSED) {
      if (out) fill_stats_locked(s, out);
      c_unlock(flags);
      return 1;
    }
  }
  c_unlock(flags);
  return 0;
}

int container_get_stats(uint32_t container_id, struct capy_container_stats *out) {
  if (!out || container_id == 0u) return -1;
  uint64_t flags = c_lock();
  struct capy_container_slot *s = find_slot_locked(container_id);
  if (!s) {
    c_unlock(flags);
    return -1;
  }
  s->rss_pages = sum_rss_for_container_locked(container_id);
  fill_stats_locked(s, out);
  c_unlock(flags);
  return 0;
}

int container_get_by_pid(uint32_t pid, struct capy_container_stats *out) {
  struct process *p = process_by_pid(pid);
  if (!p || p->container_id == 0u) return -1;
  return container_get_stats(p->container_id, out);
}

void container_system_summary_get(struct capy_system_qos_summary *out) {
  if (!out) return;
  c_memset(out, 0, sizeof(*out));

  struct pmm_stats ps;
  struct pmm_tier_reserve_stats rs;
  pmm_stats_get(&ps);
  pmm_tier_reserve_stats_get(&rs);
  out->core_reserve_kib = (rs.core_reserve_pages * PMM_PAGE_SIZE) / 1024u;
  out->desktop_reserve_kib = (rs.desktop_reserve_pages * PMM_PAGE_SIZE) / 1024u;
  out->free_ram_kib = ps.free_bytes / 1024u;
  out->total_ram_kib = ps.total_bytes / 1024u;
  out->tier23_ram_denials = rs.tier23_denials;

#if defined(__x86_64__) && !defined(UNIT_TEST)
  out->online_cpus = smp_online_count();
  for (unsigned cpu = 0; cpu < SMP_MAX_CPUS; ++cpu) {
    struct scheduler_work_stats ws;
    scheduler_work_stats(cpu, &ws);
    out->ap_user_slices_total += ws.user_slices;
    out->ap_work_completed_total += ws.completed;
  }
#else
  out->online_cpus = 1u;
#endif

  uint64_t flags = c_lock();
  out->oom_kills_total = g_oom_kills_total;
  out->force_kills_total = g_force_kills_total;
  out->last_force_kill_us = g_last_force_kill_us;
  for (size_t i = 0; i < CONTAINER_MAX; ++i) {
    const struct capy_container_slot *s = &g_containers[i];
    if (s->state == CONTAINER_STATE_UNUSED) continue;
    out->active_containers++;
    if (s->tier == CAPY_TIER_APP_CONTAINER) out->tier2_count++;
    else if (s->tier == CAPY_TIER_BACKGROUND_WORKER) out->tier3_count++;
    if (s->unresponsive) out->unresponsive_count++;
  }
  c_unlock(flags);
}

int container_internal_mark_terminating(uint32_t container_id, int is_oom,
                                        uint32_t *out_owner_pid) {
  uint64_t flags = c_lock();
  struct capy_container_slot *s = find_slot_locked(container_id);
  if (!s || s->tier < CAPY_TIER_APP_CONTAINER) {
    c_unlock(flags);
    return -1;
  }
  s->state = is_oom ? CONTAINER_STATE_OOM_KILLED : CONTAINER_STATE_TERMINATING;
  if (out_owner_pid) *out_owner_pid = s->owner_pid;
  c_unlock(flags);
  return 0;
}

void container_internal_note_kill(uint32_t container_id, int is_oom,
                                  uint64_t elapsed_us) {
  uint64_t flags = c_lock();
  struct capy_container_slot *s = find_slot_locked(container_id);
  if (s) s->last_force_kill_us = elapsed_us;
  if (is_oom) g_oom_kills_total++;
  else g_force_kills_total++;
  g_last_force_kill_us = elapsed_us;
  c_unlock(flags);
}

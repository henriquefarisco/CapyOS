#ifndef KERNEL_CONTAINER_H
#define KERNEL_CONTAINER_H

#include <stddef.h>
#include <stdint.h>

#define CONTAINER_MAX 128u
#define CONTAINER_NAME_MAX 32u
#define CONTAINER_ABI_VERSION 1u
#define CONTAINER_HANG_TIMEOUT_TICKS 300u

enum capy_qos_tier {
  CAPY_TIER_CORE_CRITICAL = 0,
  CAPY_TIER_DESKTOP_INTERACTIVE = 1,
  CAPY_TIER_APP_CONTAINER = 2,
  CAPY_TIER_BACKGROUND_WORKER = 3
};

enum container_state {
  CONTAINER_STATE_UNUSED = 0,
  CONTAINER_STATE_ACTIVE = 1,
  CONTAINER_STATE_THROTTLED = 2,
  CONTAINER_STATE_UNRESPONSIVE = 3,
  CONTAINER_STATE_OOM_KILLED = 4,
  CONTAINER_STATE_TERMINATING = 5
};

#define CONTAINER_CAP_VFS_READ   (1u << 0)
#define CONTAINER_CAP_VFS_WRITE  (1u << 1)
#define CONTAINER_CAP_NET        (1u << 2)
#define CONTAINER_CAP_GFX        (1u << 3)
#define CONTAINER_CAP_IPC        (1u << 4)
#define CONTAINER_CAP_SPAWN           (1u << 5)
#define CONTAINER_CAP_EXEC_TRANSITION (1u << 6)

#define CONTAINER_CAP_DEFAULT_APP                                              \
  (CONTAINER_CAP_VFS_READ | CONTAINER_CAP_VFS_WRITE | CONTAINER_CAP_NET |      \
   CONTAINER_CAP_GFX | CONTAINER_CAP_IPC | CONTAINER_CAP_SPAWN)

#define CONTAINER_CAP_WORKER_RESTRICTED                                        \
  (CONTAINER_CAP_VFS_READ | CONTAINER_CAP_IPC)

struct process;

struct capy_container_limits {
  uint64_t max_ram_pages;
  uint32_t cpu_quota_ticks;
  uint32_t cpu_window_ticks;
  uint32_t cpu_shares;
  uint32_t max_fds;
  uint32_t max_windows;
  uint32_t capabilities;
};

struct capy_container_stats {
  uint32_t id;
  uint32_t owner_pid;
  uint32_t process_count;
  uint32_t tier;
  enum container_state state;
  char name[CONTAINER_NAME_MAX];
  uint64_t rss_pages;
  uint64_t peak_rss_pages;
  uint64_t max_ram_pages;
  uint64_t cpu_ticks_bsp;
  uint64_t cpu_ticks_ap;
  uint32_t cpu_quota_ticks;
  uint32_t cpu_window_ticks;
  uint32_t cpu_window_used;
  uint32_t cpu_throttled_count;
  uint32_t open_fds;
  uint32_t max_fds;
  uint32_t open_windows;
  uint32_t max_windows;
  uint32_t capabilities;
  uint32_t oom_events;
  uint8_t has_window;
  uint8_t unresponsive;
  uint64_t last_heartbeat_tick;
  uint64_t created_tick;
  uint64_t last_force_kill_us;
};

struct capy_system_qos_summary {
  uint32_t active_containers;
  uint32_t tier2_count;
  uint32_t tier3_count;
  uint32_t unresponsive_count;
  uint32_t oom_kills_total;
  uint32_t force_kills_total;
  uint64_t last_force_kill_us;
  uint64_t core_reserve_kib;
  uint64_t desktop_reserve_kib;
  uint64_t free_ram_kib;
  uint64_t total_ram_kib;
  uint64_t tier23_ram_denials;
  uint32_t online_cpus;
  uint64_t ap_user_slices_total;
  uint64_t ap_work_completed_total;
};

struct container_iter {
  size_t index;
};

void container_init(void);
void container_default_limits(enum capy_qos_tier tier,
                              struct capy_container_limits *out);

uint32_t container_create_for_process(struct process *proc,
                                      enum capy_qos_tier tier,
                                      const struct capy_container_limits *limits);
int container_attach_child(struct process *child, const struct process *parent);
void container_detach_process(struct process *proc);
int container_set_limits(uint32_t container_id,
                         const struct capy_container_limits *limits);

enum capy_qos_tier container_get_tier(uint32_t container_id);
const char *container_tier_label(uint32_t tier);
const char *container_state_label(enum container_state state);

int container_check_ram_alloc(uint32_t container_id, uint64_t add_pages);
/* P11/P16: charge/uncharge SHM physical backing pages to a container's RSS
 * without double-charging when mapped into the owning container's AS. */
int container_charge_shm_pages(uint32_t container_id, uint64_t pages);
void container_uncharge_shm_pages(uint32_t container_id, uint64_t pages);
void container_shm_note_vmm_map(uint32_t container_id, uint64_t pages);
void container_shm_note_vmm_unmap(uint32_t container_id, uint64_t pages);
void container_family_budget_get(enum capy_qos_tier tier,
                               uint64_t *used_pages,
                               uint64_t *soft_pages,
                               uint64_t *hard_pages);
void container_sync_rss_for_process(const struct process *proc);
int container_account_cpu_tick(uint32_t container_id, int on_ap);
int container_is_throttled(uint32_t container_id);

int container_check_cap(uint32_t container_id, uint32_t cap_bit);
int container_check_fd_limit(uint32_t container_id, uint32_t current_open);
int container_check_window_limit(uint32_t container_id, uint32_t current_open);
void container_set_window_count(uint32_t pid, uint32_t open_windows);

void container_set_hang_timeout_ticks(uint64_t ticks);
void container_record_heartbeat(uint32_t pid, uint64_t now_tick);
void container_note_tick(uint64_t now_tick);
void container_watchdog_tick(uint64_t now_tick);
uint64_t container_current_tick(void);

int container_iter_first(struct container_iter *it,
                         struct capy_container_stats *out);
int container_iter_next(struct container_iter *it,
                        struct capy_container_stats *out);
int container_get_stats(uint32_t container_id, struct capy_container_stats *out);
int container_get_by_pid(uint32_t pid, struct capy_container_stats *out);
void container_system_summary_get(struct capy_system_qos_summary *out);

/* Selective OOM & deterministic Force-Quit (implemented in container_oom.c). */
uint32_t container_select_oom_victim(uint32_t requesting_container_id);
int container_handle_oom_fault(uint32_t container_id);
int container_force_kill(uint32_t container_id, int is_oom);
int container_force_kill_by_pid(uint32_t pid, int is_oom);
int container_force_kill_unresponsive_or_focused(uint32_t focused_pid);

/* Diagnostic counters mutated internally across container.c and container_oom.c. */
void container_internal_note_kill(uint32_t container_id, int is_oom,
                                  uint64_t elapsed_us);
int container_internal_mark_terminating(uint32_t container_id, int is_oom,
                                        uint32_t *out_owner_pid);

#endif /* KERNEL_CONTAINER_H */

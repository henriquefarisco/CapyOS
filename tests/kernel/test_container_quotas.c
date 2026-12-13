#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kernel/container.h"
#include "kernel/process.h"
#include "kernel/scheduler.h"
#include "kernel/task.h"
#include "memory/pmm.h"
#include "memory/vmm.h"

extern void stub_vmm_set_active_address_space(const struct vmm_address_space *as);
extern void process_set_current(struct process *p);

/* Minimal local stubs for symbols referenced by process.c / scheduler.c in a
 * focused host binary without dragging full VFS/logging trees. */
void arch_sched_apply_kernel_stack(struct task *next) { (void)next; }
void x64_task_save_fpu(struct task *t) { (void)t; }
void x64_task_restore_fpu(struct task *t) { (void)t; }
int scheduler_fairness_smoke_try_latch_global(int src, int dst) {
  (void)src;
  (void)dst;
  return 0;
}
void scheduler_fairness_smoke_emit_marker(void) {}
void context_switch(struct task_context *old_ctx, struct task_context *new_ctx) {
  (void)old_ctx;
  (void)new_ctx;
}
int elf_validate(const uint8_t *data, size_t size) {
  (void)data;
  (void)size;
  return -1;
}
int elf_load_into_process(struct process *proc, const uint8_t *data, size_t size) {
  (void)proc;
  (void)data;
  (void)size;
  return -1;
}

static int g_failures = 0;
static uint32_t g_released_pids[16];
static uint32_t g_release_calls = 0;

#define CHECK(cond, msg)                                                      \
  do {                                                                        \
    if (!(cond)) {                                                            \
      fprintf(stderr, "FAIL: %s (%s:%d)\n", (msg), __FILE__, __LINE__);       \
      ++g_failures;                                                           \
    }                                                                         \
  } while (0)

static void fake_teardown_observer(uint32_t pid) {
  if (g_release_calls < 16u) g_released_pids[g_release_calls] = pid;
  g_release_calls++;
}

static int saw_released_pid(uint32_t pid) {
  for (uint32_t i = 0; i < g_release_calls && i < 16u; ++i) {
    if (g_released_pids[i] == pid) return 1;
  }
  return 0;
}

static void setup_world(uint64_t total_ram_bytes) {
  struct pmm_region reg = {
      .base = 0x00400000ULL,
      .length = total_ram_bytes,
      .type = 1u,
  };
  stub_vmm_set_active_address_space(NULL);
  process_set_current(NULL);
  pmm_init(&reg, 1u);
  pmm_frame_refcount_init();
  task_system_init();
  scheduler_init(SCHED_POLICY_PRIORITY);
  process_system_init();
  container_init();
  memset(g_released_pids, 0, sizeof(g_released_pids));
  g_release_calls = 0u;
  process_register_teardown_observer(fake_teardown_observer);
}

static void test_pmm_core_desktop_reserves(void) {
  setup_world(4ULL * 1024ULL * 1024ULL); /* ~768 free pages above low-1MiB reserve */
  struct pmm_stats before;
  pmm_stats_get(&before);
  CHECK(before.free_pages > 100u, "initial PMM has >100 free pages");

  pmm_set_tier_reserves(40u, 20u);
  struct pmm_tier_reserve_stats rs;
  pmm_tier_reserve_stats_get(&rs);
  CHECK(rs.core_reserve_pages == 40u, "core reserve configured");
  CHECK(rs.desktop_reserve_pages == 20u, "desktop reserve configured");
  CHECK(rs.user_available_pages == before.free_pages - 60u,
        "user available pool subtracts Core+Desktop reserves");

  uint64_t t2_allocs = 0u;
  uint64_t p = 0u;
  uint64_t *held = calloc((size_t)before.free_pages, sizeof(uint64_t));
  CHECK(held != NULL, "calloc held list");
  while ((p = pmm_alloc_page_for_tier(PMM_TIER_APP_CONTAINER)) != 0u) {
    held[t2_allocs++] = p;
  }
  CHECK(t2_allocs == before.free_pages - 60u,
        "Tier 2 stopped cleanly once hitting Desktop+Core reserve floor");

  struct pmm_stats mid;
  pmm_stats_get(&mid);
  CHECK(mid.free_pages == 60u, "exact 60 reserved pages remain untouched");
  pmm_tier_reserve_stats_get(&rs);
  CHECK(rs.tier23_denials >= 1u, "Tier 2/3 denial counter incremented");

  /* Tier 1 Desktop can still allocate from Desktop reserve, stopping at Core reserve. */
  uint64_t t1_allocs = 0u;
  uint64_t dheld[25];
  while (t1_allocs < 25u &&
         (p = pmm_alloc_page_for_tier(PMM_TIER_DESKTOP_INTERACTIVE)) != 0u) {
    dheld[t1_allocs++] = p;
  }
  CHECK(t1_allocs == 20u, "Tier 1 allocated its 20 desktop reserve pages");
  pmm_stats_get(&mid);
  CHECK(mid.free_pages == 40u, "Core 40-page reserve still untouched after Tier 1 exhaustion");

  /* Tier 0 Core Critical can still allocate down to 0. */
  uint64_t kpage = pmm_alloc_page_for_tier(PMM_TIER_CORE_CRITICAL);
  CHECK(kpage != 0u, "Tier 0 allocation succeeds inside Core reserve");
  pmm_free_page(kpage);
  for (uint64_t i = 0; i < t1_allocs; ++i) pmm_free_page(dheld[i]);
  for (uint64_t i = 0; i < t2_allocs; ++i) pmm_free_page(held[i]);
  free(held);
}

static void test_container_ram_quotas_and_selective_oom(void) {
  setup_world(32ULL * 1024ULL * 1024ULL);
  pmm_set_tier_reserves(256u, 128u);

  struct process *core = process_create_root("compositor", 0, 0);
  struct process *good = process_create_root("good-app", 1000, 1000);
  struct process *bomb = process_create_root("ram-bomb", 1000, 1000);
  struct process *bg   = process_create_root("bg-worker", 1000, 1000);
  CHECK(core && good && bomb && bg, "all 4 processes created");

  struct capy_container_limits lim_t1, lim_good, lim_bomb, lim_bg;
  container_default_limits(CAPY_TIER_DESKTOP_INTERACTIVE, &lim_t1);
  CHECK(container_create_for_process(core, CAPY_TIER_DESKTOP_INTERACTIVE, &lim_t1) > 0u,
        "core/desktop assigned Tier 1 container");

  container_default_limits(CAPY_TIER_APP_CONTAINER, &lim_good);
  lim_good.max_ram_pages = 32u;
  uint32_t cid_good = good->container_id;
  CHECK(container_set_limits(cid_good, &lim_good) == 0, "good-app limit set");

  container_default_limits(CAPY_TIER_APP_CONTAINER, &lim_bomb);
  lim_bomb.max_ram_pages = 16u;
  uint32_t cid_bomb = bomb->container_id;
  CHECK(container_set_limits(cid_bomb, &lim_bomb) == 0, "ram-bomb limit set");

  container_default_limits(CAPY_TIER_BACKGROUND_WORKER, &lim_bg);
  lim_bg.max_ram_pages = 64u;
  uint32_t cid_bg = container_create_for_process(bg, CAPY_TIER_BACKGROUND_WORKER, &lim_bg);
  CHECK(cid_bg > 0u, "bg worker switched to Tier 3 container");

  bomb->address_space->rss_pages = 16u;
  good->address_space->rss_pages = 8u;
  bg->address_space->rss_pages = 24u;
  core->address_space->rss_pages = 500u; /* Huge RSS, MUST NEVER be OOM-picked */
  container_sync_rss_for_process(bomb);
  container_sync_rss_for_process(good);
  container_sync_rss_for_process(bg);
  container_sync_rss_for_process(core);

  CHECK(container_check_ram_alloc(cid_bomb, 1u) != 0,
        "ram-bomb denied at 16/16 page quota");
  CHECK(container_check_ram_alloc(cid_good, 1u) == 0,
        "good-app still allowed inside its own 32 page quota");

  /* Victim selection when good-app hits pressure MUST prefer Tier 3 highest-RSS (bg),
   * never Tier 1 (core), even though core has 500 pages! */
  uint32_t victim_from_good = container_select_oom_victim(cid_good);
  CHECK(victim_from_good == cid_bg,
        "selective OOM picks Tier 3 worker ahead of Tier 2 and NEVER picks Tier 1");

  /* When ram-bomb itself is over quota, it selects itself! */
  uint32_t victim_from_bomb = container_select_oom_victim(cid_bomb);
  CHECK(victim_from_bomb == cid_bomb,
        "over-quota requesting container selects itself cleanly");

  /* Invoke selective OOM on bg container: kills ONLY bg, leaves core & good intact. */
  CHECK(container_force_kill(cid_bg, 1) == 0, "selective OOM force kill succeeded");
  CHECK(process_by_pid(bg->pid) == NULL, "bg-worker reaped completely");
  CHECK(process_by_pid(core->pid) != NULL, "Tier 1 compositor untouched");
  CHECK(process_by_pid(good->pid) != NULL, "good-app container untouched");
  process_destroy(core);
  process_destroy(good);
  process_destroy(bomb);
}

static void test_capabilities_limits_watchdog_and_force_quit(void) {
  setup_world(32ULL * 1024ULL * 1024ULL);

  struct process *t1 = process_create_root("desktop", 0, 0);
  (void)container_create_for_process(t1, CAPY_TIER_DESKTOP_INTERACTIVE, NULL);
  CHECK(container_force_kill(t1->container_id, 0) != 0,
        "Force-Quit refuses Tier 1 Desktop container");

  struct process *app = process_create_root("hung-app", 1000, 1000);
  CHECK(app != NULL, "hung-app created");
  uint32_t cid = app->container_id;
  uint32_t app_pid = app->pid;
  struct capy_container_limits lim;
  container_default_limits(CAPY_TIER_BACKGROUND_WORKER, &lim);
  lim.max_fds = 2u;
  lim.max_windows = 1u;
  CHECK(container_set_limits(cid, &lim) == 0, "tight FD/window/cap limits set");

  CHECK(container_check_cap(cid, CONTAINER_CAP_NET) == 0,
        "Tier 3 worker denied NET capability");
  CHECK(container_check_cap(cid, CONTAINER_CAP_GFX) == 0,
        "Tier 3 worker denied GFX capability");
  CHECK(container_check_cap(cid, CONTAINER_CAP_VFS_READ) == 1,
        "Tier 3 worker retains VFS_READ capability");

  int fd1 = process_fd_alloc(app);
  CHECK(fd1 >= 3, "first FD allocated");
  app->fds[fd1].type = FD_TYPE_PIPE;
  int fd2 = process_fd_alloc(app);
  CHECK(fd2 >= 3, "second FD allocated");
  app->fds[fd2].type = FD_TYPE_PIPE;
  CHECK(process_fd_alloc(app) == -1, "third FD rejected by container max_fds=2");
  app->fds[fd1].type = FD_TYPE_FREE;
  app->fds[fd2].type = FD_TYPE_FREE;

  CHECK(container_check_window_limit(cid, 0u) == 1, "window 0 allowed under max_windows=1");
  container_set_window_count(app_pid, 1u);
  CHECK(container_check_window_limit(cid, 1u) == 0, "window=1 blocked at max_windows=1");

  /* Heartbeat watchdog test */
  container_set_hang_timeout_ticks(50u);
  container_record_heartbeat(app_pid, 100u);
  container_watchdog_tick(140u);
  struct capy_container_stats st;
  CHECK(container_get_stats(cid, &st) == 0 && st.unresponsive == 0u,
        "app stays responsive within 50-tick timeout");
  container_watchdog_tick(160u);
  CHECK(container_get_stats(cid, &st) == 0 && st.unresponsive == 1u &&
            st.state == CONTAINER_STATE_UNRESPONSIVE,
        "watchdog detects hung windowed app past timeout");

  /* Fork child inside same container and verify Force-Quit tears down BOTH + fires teardown */
  struct process *child = process_fork(app);
  CHECK(child != NULL && child->container_id == cid,
        "forked child inherits parent container_id");
  size_t procs_before_kill = process_count();
  (void)procs_before_kill;

  CHECK(container_force_kill_unresponsive_or_focused(t1->pid) == 0,
        "Force-Quit targets hung container cleanly");
  CHECK(process_by_pid(app_pid) == NULL, "hung parent process destroyed");
  CHECK(g_release_calls == 2u && saw_released_pid(app_pid) &&
            saw_released_pid(child->pid),
        "window teardown observer invoked for killed container processes");
  CHECK(container_get_stats(cid, &st) != 0,
        "container slot reclaimed after Force-Quit (zero leak)");
  process_destroy(t1);
}

int main(void) {
  test_pmm_core_desktop_reserves();
  test_container_ram_quotas_and_selective_oom();
  test_capabilities_limits_watchdog_and_force_quit();
  if (g_failures == 0) printf("[PASS] test_container_quotas\n");
  return g_failures;
}

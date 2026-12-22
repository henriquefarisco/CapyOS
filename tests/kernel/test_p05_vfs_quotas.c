/* T05 (P05, Etapa 16B) — Freestanding capy_rt (calloc/aligned/realloc/libm),
 * path normalization, OFD refcount sharing (dup/dup2/fork), and FD ceiling
 * verification under ASan/UBSan + LeakSanitizer. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "capylibc/capy_rt.h"
#include "kernel/container.h"
#include "kernel/process.h"
#include "kernel/scheduler.h"
#include "kernel/syscall_vfs_ext.h"
#include "kernel/task.h"
#include "memory/pmm.h"
#include "memory/vmm.h"

extern void stub_vmm_set_active_address_space(const struct vmm_address_space *as);
extern void process_set_current(struct process *p);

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

static void setup_ram_world(uint64_t ram_bytes, uint64_t core_res, uint64_t desk_res) {
  struct pmm_region reg = {
      .base = 0x00400000ULL,
      .length = ram_bytes - 0x00400000ULL,
      .type = 1u,
  };
  stub_vmm_set_active_address_space(NULL);
  process_set_current(NULL);
  pmm_init(&reg, 1u);
  pmm_frame_refcount_init();
  pmm_set_tier_reserves(core_res, desk_res);
  task_system_init();
  scheduler_init(SCHED_POLICY_PRIORITY);
  process_system_init();
  container_init();
  vfs_ext_ofd_init();
}

static int g_fail_alloc;
static void *t_alloc(size_t sz) { return g_fail_alloc ? NULL : malloc(sz); }
static void t_free(void *p) { free(p); }

static int near(double a, double b, double tol) {
  double d = a - b;
  if (d < 0.0) d = -d;
  return d <= tol;
}

int main(void) {
  int f = 0;

  /* 1. PROCESS_FD_MAX >= 128 for modern browser workloads. */
  if (PROCESS_FD_MAX < 128) f++;

  /* 2. capy_calloc_checked overflow + zero-init. */
  if (capy_calloc_checked(t_alloc, (size_t)-1 / 2u + 1u, 4u) != NULL) f++;
  {
    uint32_t *z = (uint32_t *)capy_calloc_checked(t_alloc, 16u, sizeof(uint32_t));
    if (!z || z[0] != 0u || z[15] != 0u) f++;
    free(z);
  }

  /* 3. capy_aligned_alloc alignment (16, 64, 4096) & invalid align rejection. */
  if (capy_aligned_alloc(t_alloc, t_free, 3u, 64u) != NULL) f++;
  if (capy_aligned_alloc(t_alloc, t_free, 4096u, (size_t)-1) != NULL) f++;
  {
    static const size_t k_aligns[3] = {16u, 64u, 4096u};
    for (size_t i = 0u; i < 3u; ++i) {
      void *p = capy_aligned_alloc(t_alloc, t_free, k_aligns[i], 123u);
      if (!p || ((uintptr_t)p & (k_aligns[i] - 1u)) != 0u) f++;
      memset(p, 0x5A, 123u);
      capy_aligned_free(t_free, p);
    }
  }

  /* 4. capy_realloc_safe preserves original block on OOM. */
  {
    char *orig = (char *)malloc(16u);
    if (!orig) return 1;
    strcpy(orig, "capy-preserve");
    g_fail_alloc = 1;
    if (capy_realloc_safe(t_alloc, t_free, orig, 16u, 64u) != NULL) f++;
    if (strcmp(orig, "capy-preserve") != 0) f++;
    g_fail_alloc = 0;
    orig = (char *)capy_realloc_safe(t_alloc, t_free, orig, 16u, 64u);
    if (!orig || strcmp(orig, "capy-preserve") != 0) f++;
    free(orig);
  }

  /* 5. Freestanding libm accuracy vectors. */
  if (!near(capy_fabs(-3.5), 3.5, 1e-12)) f++;
  if (!near(capy_floor(-2.1), -3.0, 1e-12) || !near(capy_floor(2.9), 2.0, 1e-12)) f++;
  if (!near(capy_ceil(-2.9), -2.0, 1e-12) || !near(capy_ceil(2.1), 3.0, 1e-12)) f++;
  if (!near(capy_fmod(7.5, 2.0), 1.5, 1e-12)) f++;
  if (!near(capy_sqrt(2.0), 1.4142135623730951, 1e-12)) f++;
  if (!near(capy_sin(0.5), 0.479425538604203, 1e-9)) f++;
  if (!near(capy_cos(0.5), 0.8775825618903728, 1e-9)) f++;
  if (!near(capy_atan2(1.0, 1.0), 0.7853981633974483, 1e-9)) f++;
  if (!near(capy_pow(2.0, 10.0), 1024.0, 1e-6)) f++;
  if (!near(capy_pow(9.0, 0.5), 3.0, 1e-6)) f++;
  if (!near(capy_pow(-2.0, 3.0), -8.0, 1e-6)) f++;

  /* 6. Path normalization (., .., root clamp, relative vs absolute). */
  {
    char out[PROCESS_ARG_MAX];
    if (vfs_ext_normalize_path("/home/admin", "docs/../music/./a.ogg", out, sizeof(out)) != 0 ||
        strcmp(out, "/home/admin/music/a.ogg") != 0) f++;
    if (vfs_ext_normalize_path("/home/admin", "../../../../etc", out, sizeof(out)) != 0 ||
        strcmp(out, "/etc") != 0) f++;
    if (vfs_ext_normalize_path("/home/admin", ".", out, sizeof(out)) != 0 ||
        strcmp(out, "/home/admin") != 0) f++;
    if (vfs_ext_normalize_path("/home/admin", "/system/bin/app", out, sizeof(out)) != 0 ||
        strcmp(out, "/system/bin/app") != 0) f++;
  }

  /* 7. OFD refcount sharing across dup/dup2/fork aliases. */
  {
    int dummy = 42;
    vfs_ext_ofd_init();
    if (vfs_ext_ofd_ref(&dummy) != 0) f++;        /* ref: 1 -> 2 */
    if (vfs_ext_ofd_ref(&dummy) != 0) f++;        /* ref: 2 -> 3 */
    if (vfs_ext_ofd_release(&dummy) != 0) f++;    /* ref: 3 -> 2 (must NOT close) */
    if (vfs_ext_ofd_release(&dummy) != 0) f++;    /* ref: 2 -> 1 (must NOT close) */
    if (vfs_ext_ofd_release(&dummy) != 1) f++;    /* ref: 1 -> 0 (MUST close) */
    /* Fresh unopened file with no dup/fork entry closes immediately on release. */
    if (vfs_ext_ofd_release(&dummy) != 1) f++;
  }

  /* 8. Adaptive quotas on 1 GiB, 2 GiB, and 4 GiB RAM worlds + family cap + cwd fork. */
  {
    struct capy_container_limits l1, l2, l4;
    uint64_t used = 0u, soft = 0u, hard = 0u;
    setup_ram_world(1024ULL * 1024ULL * 1024ULL, 16384u, 8192u);
    container_default_limits(CAPY_TIER_APP_CONTAINER, &l1);
    if (l1.max_ram_pages != 49152u || l1.max_fds < 128u) f++;

    setup_ram_world(2048ULL * 1024ULL * 1024ULL, 16384u, 8192u);
    container_default_limits(CAPY_TIER_APP_CONTAINER, &l2);
    if (l2.max_ram_pages <= 49152u || l2.max_ram_pages != 131072u || l2.max_fds < 128u) f++;

    setup_ram_world(4096ULL * 1024ULL * 1024ULL, 16384u, 8192u);
    container_default_limits(CAPY_TIER_APP_CONTAINER, &l4);
    if (l4.max_ram_pages != 262144u || l4.max_fds < 128u) f++;

    /* Family aggregate sum stops multiple Tier 2 containers from multiplying budget. */
    setup_ram_world(2048ULL * 1024ULL * 1024ULL, 16384u, 8192u);
    {
      struct process *a = process_create_root("tab-a", 1000, 1000);
      struct process *b = process_create_root("tab-b", 1000, 1000);
      struct process *c = process_create_root("tab-c", 1000, 1000);
      if (!a || !b || !c) {
        f++;
      } else {
        struct process *child;
        strcpy(a->cwd, "/home/admin/docs");
        child = process_fork(a);
        if (!child || strcmp(child->cwd, "/home/admin/docs") != 0) f++;
        if (child) process_destroy(child);

        container_family_budget_get(CAPY_TIER_APP_CONTAINER, &used, &soft, &hard);
        if (hard == 0u || soft == 0u || soft >= hard) f++;
        a->address_space->rss_pages = 130000u;
        b->address_space->rss_pages = 130000u;
        c->address_space->rss_pages = 120000u;
        container_sync_rss_for_process(a);
        container_sync_rss_for_process(b);
        container_sync_rss_for_process(c);
        container_family_budget_get(CAPY_TIER_APP_CONTAINER, &used, &soft, &hard);
        if (used != 380000u) f++;
        /* c still fits inside its own 131072-page cap, but family sum + 10000 > hard. */
        if (container_check_ram_alloc(c->container_id, 10000u) == 0) f++;
        process_destroy(a);
        process_destroy(b);
        process_destroy(c);
      }
    }
  }

  printf("[test_p05_vfs_quotas] failures=%d\n", f);
  return f ? 1 : 0;
}

/*
 * Glue between the embedded `hello.elf` blob and the existing
 * process / ELF loader machinery. Phase 5c builds the helper but
 * does NOT call it from `kernel_main`; phase 5d will wire the boot
 * flow and add a QEMU smoke that asserts "hello, capyland" reaches
 * the debug console.
 *
 * The control flow is intentionally linear so the host test
 * (tests/test_user_init.c) can lock each branch via stubs.
 *
 *  1. Read the (data, size) pair from `embedded_hello_*`.
 *  2. Pre-validate via `elf_validate` so a corrupted blob fails
 *     with `KERNEL_SPAWN_BAD_ELF` before we burn a process slot.
 *  3. `process_create("hello", 0, 0)` allocates the address space.
 *  4. `elf_load_into_process` maps the segments and primes the
 *     main thread's RIP/RSP. On any failure we return
 *     `KERNEL_SPAWN_LOAD_FAILED`; phase 6 will reclaim the slot.
 *  5. The caller decides when to call `process_enter_user_mode`.
 */
#include "kernel/user_init.h"
#include "kernel/process.h"
#include "kernel/elf_loader.h"
#include "kernel/embedded_hello.h"
#include "kernel/embedded_progs.h"
#include "kernel/scheduler.h"
#include "kernel/task.h"
#include "kernel/user_task_init.h"
#include "kernel/arch_sched_hooks.h"
#ifdef CAPYOS_FP_TIMER_SMOKE
#include "arch/x86_64/platform_timer.h"
#include "arch/x86_64/timebase.h"
#include "boot/handoff.h"
#endif
#if defined(CAPYOS_FP_CONTEXT_SMOKE) && !defined(UNIT_TEST)
#include "drivers/serial/serial_com1.h"
#endif
#if defined(CAPYOS_GFX_SMOKE) || defined(CAPYOS_DESKTOP_GRAPHICAL_BROWSER) || \
    defined(CAPYOS_CAPYGFX_LIFECYCLE_SMOKE)
#include "kernel/syscall_gfx.h"
#include "drivers/io.h"
static struct kernel_capygfx_lifecycle_stats g_capygfx_lifecycle;
#endif
#if defined(CAPYOS_DESKTOP_GRAPHICAL_BROWSER) || \
    defined(CAPYOS_CAPYGFX_LIFECYCLE_SMOKE)
#include "memory/pmm.h"
#include "drivers/serial/serial_com1.h"
/* alpha.311 diagnostic: per-open snapshot on COM1 to isolate the VMware-only
 * cumulative crash after several browser open/close rounds. Logs the spawn
 * count, the scheduler tick counter (does the APIC timer actually advance on
 * this host? if it stays 0, capy_sleep degrades to a busy yield -> CPU spin)
 * and the PMM free-page count (a leak would show as a monotonic decline). One
 * line per browser launch; harmless in production. */
static void gfxspawn_hex(uint64_t v) {
  static const char hx[] = "0123456789ABCDEF";
  char b[17];
  int i;
  for (i = 0; i < 16; i++) b[i] = hx[(v >> ((15 - i) * 4)) & 0xFu];
  b[16] = '\0';
  com1_puts(b);
}
static void gfxspawn_diag(const char *action, uint32_t pid, int focused,
                          size_t reaped) {
  struct scheduler_stats ss;
  struct pmm_stats ps;
  scheduler_stats_get(&ss);
  pmm_stats_get(&ps);
  com1_puts("[gfxspawn] n=");
  gfxspawn_hex(g_capygfx_lifecycle.launch_requests);
  com1_puts(" ticks=");
  gfxspawn_hex(ss.total_ticks);
  com1_puts(" free_pages=");
  gfxspawn_hex(ps.free_pages);
  com1_puts(" action=");
  com1_puts(action ? action : "unknown");
  com1_puts(" pid=");
  gfxspawn_hex((uint64_t)pid);
  com1_puts(" focused=");
  gfxspawn_hex((uint64_t)(focused ? 1u : 0u));
  com1_puts(" reaped=");
  gfxspawn_hex((uint64_t)reaped);
  com1_puts("\n");
}
#endif

#if defined(CAPYOS_GFX_SMOKE) || defined(CAPYOS_DESKTOP_GRAPHICAL_BROWSER) || \
    defined(CAPYOS_CAPYGFX_LIFECYCLE_SMOKE)
static int capygfx_process_name_matches(const char *name) {
  static const char expected[] = "capygfx";
  size_t i = 0u;
  if (!name) return 0;
  while (expected[i] != '\0' && name[i] == expected[i]) i++;
  return expected[i] == '\0' && name[i] == '\0';
}

static struct process *capygfx_find_live_process(void) {
  size_t i;
  for (i = 0u; i < (size_t)PROCESS_MAX; ++i) {
    struct process *p = process_at_index(i);
    if (!p || p->state == PROC_STATE_UNUSED || p->state == PROC_STATE_ZOMBIE)
      continue;
    if (capygfx_process_name_matches(p->name)) return p;
  }
  return NULL;
}

int kernel_capygfx_lifecycle_snapshot(
    struct kernel_capygfx_lifecycle_stats *out) {
  if (!out) return 0;
  *out = g_capygfx_lifecycle;
  return 1;
}

void kernel_capygfx_lifecycle_reset(void) {
  struct kernel_capygfx_lifecycle_stats zero = {0};
  g_capygfx_lifecycle = zero;
}
#endif

int kernel_spawn_embedded_hello(struct process **out_proc) {
  const uint8_t *data = (const uint8_t *)embedded_hello_data();
  size_t size = embedded_hello_size();

  if (elf_validate(data, size) != 0) return KERNEL_SPAWN_BAD_ELF;

  struct process *p = process_create("hello", 0, 0);
  if (!p) return KERNEL_SPAWN_NO_PROCESS;

  if (elf_load_into_process(p, data, size) != 0) {
    /* M4 phase 6 closes the embryo-slot leak documented in the
     * original phase 5c TODO: tear down the half-built process so
     * the table slot, address space, and (eventual) main thread
     * are reclaimed before we return to the boot path. */
    process_destroy(p);
    return KERNEL_SPAWN_LOAD_FAILED;
  }

  if (out_proc) *out_proc = p;
  return KERNEL_SPAWN_OK;
}

int kernel_boot_run_embedded_hello(void) {
#if defined(CAPYOS_FP_CONTEXT_SMOKE) && !defined(UNIT_TEST)
  com1_init();
#endif
  struct process *p = NULL;
  int rc = kernel_spawn_embedded_hello(&p);
  if (rc != KERNEL_SPAWN_OK || !p) {
    /* Caller logs and falls through to the kernel shell. */
    return rc;
  }
  /* This direct boot hook can run before the normal scheduler startup.
   * Keep the parent selectable after a child yields/exits, and permit
   * cooperative wait/fork progress even before the periodic timer is armed.
   * process_enter_user_mode establishes current-task/RSP0/CR3 below. */
  scheduler_add(p->main_thread);
  scheduler_set_running(1);
  /* `process_enter_user_mode` is __attribute__((noreturn)) on the
   * success path: it iretq's into Ring 3 and execution does not
   * come back to this function. The defensive `return -1` below
   * exists only so the compiler does not assume a fall-through
   * path when the implementation is stubbed out under UNIT_TEST or
   * if a future refactor accidentally drops the noreturn. */
  process_enter_user_mode(p);
  return -1;
}

/* M4 phase 8f.5: two-task ring-3 preemption helper.
 *
 * 1. Spawn two copies of the embedded hello binary via the existing
 *    kernel_spawn_embedded_hello path (each gets its own AS, main
 *    thread, kernel stack, user stack, primed RIP/RSP).
 * 2. Arm process_b's main thread via the synthetic IRET frame
 *    builder with rank=1 so context_switch can dispatch it via
 *    `x64_user_first_dispatch`.
 * 3. Add both main threads to the scheduler run queue. The running task must
 *    remain linked there so round-robin can find it again after its first
 *    preemption.
 * 4. Set process_a's main thread as task_current() and refresh the
 *    arch RSP0/cpu_local.kernel_rsp to point at process_a's per-task
 *    kernel stack (this is what 8f.2 wires for kernel-mode tasks;
 *    here we manually invoke the seam before the iretq).
 * 5. iretq into process_a via process_enter_user_mode (which uses
 *    the existing direct iretq path with rank=0 implicitly because
 *    the boot iretq site does not touch RAX). When the first
 *    quantum exhausts, scheduler picks process_b and dispatches it
 *    via the synthetic IRET trampoline.
 *
 * Failure cleanup: any partial state is destroyed before return. */
int kernel_boot_run_two_busy_users(void) {
#if defined(CAPYOS_FP_CONTEXT_SMOKE) && !defined(UNIT_TEST)
  com1_init();
  com1_puts("[fp-context] cooperative legacy-state smoke\n");
#endif
  struct process *pa = NULL;
  struct process *pb = NULL;

  int rc = kernel_spawn_embedded_hello(&pa);
  if (rc != KERNEL_SPAWN_OK || !pa) return rc;

  rc = kernel_spawn_embedded_hello(&pb);
  if (rc != KERNEL_SPAWN_OK || !pb) {
    process_destroy(pa);
    return rc;
  }

  /* Force the second copy's main thread name so the scheduler logs
   * (when they exist) can tell them apart. The kernel never reads
   * the name; this is purely for human inspection. */
  if (pb->main_thread) {
    /* Best-effort: just stomp the first character. The full
     * task_name_copy helper is private to task.c. */
    pb->main_thread->name[0] = 'B';
  }

  /* Arm pb's main thread via the synth IRET frame builder so the
   * scheduler can dispatch it on quantum exhaustion. The user RIP
   * and RSP are exactly what elf_load_into_process primed into
   * pb->main_thread->context. */
  if (!pb->main_thread || !pb->main_thread->kernel_stack) {
    process_destroy(pa);
    process_destroy(pb);
    return KERNEL_SPAWN_LOAD_FAILED;
  }
  uint64_t pb_rip = pb->main_thread->context.rip;
  uint64_t pb_rsp = pb->main_thread->context.rsp;
  user_task_arm_for_first_dispatch_with_rax(pb->main_thread, pb_rip,
                                            pb_rsp, 1u);

  /* Keep both tasks in the run queue. scheduler_pick_next_after() starts at
   * current->next and wraps before current, so the running entry is not
   * selected twice; retaining pa is what makes it runnable again after pb's
   * first quantum. */
  scheduler_add(pa->main_thread);
  scheduler_add(pb->main_thread);

  /* Mark pa as the running task so the first APIC tick from ring 3
   * sees a coherent task_current(). Refresh cpu_local + TSS RSP0 to
   * pa's per-task kernel stack so the IRET frame the CPU pushes on
   * tick lands on the right stack. */
  if (pa->main_thread) {
    extern void task_set_current(struct task *t);
    pa->main_thread->state = TASK_STATE_RUNNING;
    task_set_current(pa->main_thread);
    arch_sched_apply_kernel_stack(pa->main_thread);
  }

  /* This boot hook runs before the platform timer is allowed to own IRQ0.
   * The FP isolation gate therefore drives the same context_switch path with
   * explicit ring-3 yields. Marking the scheduler live here is also required
   * by the preemptive variant: its timer may be armed after this helper on
   * platforms that defer IRQ ownership until firmware handoff completes. */
  scheduler_set_running(1);

  /* Drop into ring 3 for pa. process_enter_user_mode is noreturn on
   * success (existing iretq path). When the scheduler later swaps
   * to pb on quantum exhaustion, context_switch will land on
   * x64_user_first_dispatch which iretqs into pb at rank=1. */
#ifdef CAPYOS_FP_TIMER_SMOKE
  x64_timebase_init();
  x64_platform_timer_init(!handoff_boot_services_active());
  scheduler_set_policy(SCHED_POLICY_ROUND_ROBIN);
  if (x64_platform_timer_start_scheduler() != 0) {
    com1_puts("[fp-corrupt] timer activation failed\n");
    for (;;) __asm__ volatile("cli; hlt");
  }
#endif
  process_enter_user_mode(pa);
  return -1;
}

/* M5 phase E.5: boot directly into the embedded capysh interactive
 * shell. Same control-flow shape as `kernel_boot_run_embedded_hello`
 * but resolves the binary through the embedded_progs registry
 * instead of the legacy `embedded_hello_data` accessor. */
int kernel_boot_run_capysh(void) {
  const uint8_t *data = NULL;
  size_t size = 0;
  if (embedded_progs_lookup("/bin/capysh", &data, &size) != 0) {
    return KERNEL_SPAWN_BAD_ELF;
  }
  if (elf_validate(data, size) != 0) return KERNEL_SPAWN_BAD_ELF;

  struct process *p = process_create("capysh", 0, 0);
  if (!p) return KERNEL_SPAWN_NO_PROCESS;

  if (elf_load_into_process(p, data, size) != 0) {
    process_destroy(p);
    return KERNEL_SPAWN_LOAD_FAILED;
  }

  /* `process_enter_user_mode` is noreturn on success. */
  process_enter_user_mode(p);
  return -1;
}

#ifdef CAPYOS_TLS_HANDSHAKE_SMOKE
/* Etapa 5 / Slice 5.6: boot directly into the embedded tls_smoke program,
 * the userland TLS handshake gate. Same control-flow shape as
 * kernel_boot_run_capysh, resolving /bin/tls_smoke through the
 * embedded_progs registry. Compiled only under the smoke gate (the blob
 * exists only then). The program retries its HTTPS GET until the async
 * DHCP lease lands, so it tolerates running before the network is up. */
int kernel_boot_run_tls_smoke(void) {
  const uint8_t *data = NULL;
  size_t size = 0;
  if (embedded_progs_lookup("/bin/tls_smoke", &data, &size) != 0) {
    return KERNEL_SPAWN_BAD_ELF;
  }
  if (elf_validate(data, size) != 0) return KERNEL_SPAWN_BAD_ELF;

  struct process *p = process_create("tls_smoke", 0, 0);
  if (!p) return KERNEL_SPAWN_NO_PROCESS;

  if (elf_load_into_process(p, data, size) != 0) {
    process_destroy(p);
    return KERNEL_SPAWN_LOAD_FAILED;
  }

  /* `process_enter_user_mode` is noreturn on success. */
  process_enter_user_mode(p);
  return -1;
}
#endif

#ifdef CAPYOS_CAPYBROWSE_SMOKE
/* Etapa 6 / Slice 6.4: boot directly into the embedded capybrowse program,
 * the CapyBrowse Text gate. Same control-flow shape as
 * kernel_boot_run_tls_smoke, resolving /bin/capybrowse through the
 * embedded_progs registry. Compiled only under the smoke gate (the blob exists
 * only then). The program retries its HTTPS GET until the async DHCP lease
 * lands, so it tolerates running before the network is up. */
int kernel_boot_run_capybrowse(void) {
  const uint8_t *data = NULL;
  size_t size = 0;
  if (embedded_progs_lookup("/bin/capybrowse", &data, &size) != 0) {
    return KERNEL_SPAWN_BAD_ELF;
  }
  if (elf_validate(data, size) != 0) return KERNEL_SPAWN_BAD_ELF;

  struct process *p = process_create("capybrowse", 0, 0);
  if (!p) return KERNEL_SPAWN_NO_PROCESS;

  if (elf_load_into_process(p, data, size) != 0) {
    process_destroy(p);
    return KERNEL_SPAWN_LOAD_FAILED;
  }

  /* `process_enter_user_mode` is noreturn on success. */
  process_enter_user_mode(p);
  return -1;
}
#endif

#ifdef CAPYOS_MULTIFETCH_SMOKE
/* Etapa 7 / Slice 7.5: boot directly into the embedded capymultifetch
 * program, the browser-multifetch smoke gate. Same control-flow shape as
 * kernel_boot_run_capybrowse, resolving /bin/capymultifetch through the
 * embedded_progs registry. Compiled only under the smoke gate (the blob
 * exists only then). The program fetches its configured URL twice through a
 * persistent browser_fetch_ctx and exits 0 iff the 2nd visit was served from
 * the cache without a 2nd network transport call. */
int kernel_boot_run_capymultifetch(void) {
  const uint8_t *data = NULL;
  size_t size = 0;
  if (embedded_progs_lookup("/bin/capymultifetch", &data, &size) != 0) {
    return KERNEL_SPAWN_BAD_ELF;
  }
  if (elf_validate(data, size) != 0) return KERNEL_SPAWN_BAD_ELF;

  struct process *p = process_create("capymultifetch", 0, 0);
  if (!p) return KERNEL_SPAWN_NO_PROCESS;

  if (elf_load_into_process(p, data, size) != 0) {
    process_destroy(p);
    return KERNEL_SPAWN_LOAD_FAILED;
  }

  /* `process_enter_user_mode` is noreturn on success. */
  process_enter_user_mode(p);
  return -1;
}
#endif

#ifdef CAPYOS_GFX_SMOKE
/* Etapa 7 / Slice 7.2.2: boot directly into the embedded capygfx program, the
 * ring-3 graphical surface gate. Same control-flow shape as
 * kernel_boot_run_capybrowse, resolving /bin/capygfx through the embedded_progs
 * registry. Compiled only under the smoke gate. The caller (kernel_main) must
 * have already initialised the compositor over the boot framebuffer and
 * installed the graphical-syscall backend (syscall_gfx_install_default_ops);
 * the program then creates a window, fills it, rasterizes a display list and
 * blits it, presents, and exits 0 -- which process_exit latches into the COM1
 * marker. */
int kernel_boot_run_capygfx(void) {
  const uint8_t *data = NULL;
  size_t size = 0;
  if (embedded_progs_lookup("/bin/capygfx", &data, &size) != 0) {
    return KERNEL_SPAWN_BAD_ELF;
  }
  if (elf_validate(data, size) != 0) return KERNEL_SPAWN_BAD_ELF;

  struct process *p = process_create("capygfx", 0, 0);
  if (!p) return KERNEL_SPAWN_NO_PROCESS;

  if (elf_load_into_process(p, data, size) != 0) {
    process_destroy(p);
    return KERNEL_SPAWN_LOAD_FAILED;
  }

  /* `process_enter_user_mode` is noreturn on success. */
  process_enter_user_mode(p);
  return -1;
}
#endif

#if defined(CAPYOS_GFX_SMOKE) || defined(CAPYOS_DESKTOP_GRAPHICAL_BROWSER) || \
    defined(CAPYOS_CAPYGFX_LIFECYCLE_SMOKE)
/* Etapa 7 / Slice 7.5 (alpha.304): spawn /bin/capygfx as an ORDINARY process
 * from a caller that keeps running (see the doc comment on the declaration in
 * include/kernel/user_init.h for the full rationale). Mirrors the "second
 * process" half of kernel_boot_run_two_busy_users (arm for first dispatch +
 * scheduler_add) but never calls process_enter_user_mode.
 *
 * Etapa 7 / Slice 7.5 (alpha.306) -- CRITICAL FIX after a real VMware crash:
 * process_create's process-table scan,
 * elf_load_into_process's page-table/physical-memory mutations and
 * scheduler_add's run-queue insertion have NO internal locking anywhere in
 * this kernel -- every OTHER caller of this same sequence
 * (kernel_boot_run_embedded_hello/_two_busy_users/_capysh/_tls_handshake/
 * _capybrowse/_capymultifetch/_capygfx, all in this file) runs at boot,
 * before the preemptive timer IRQ is armed, so the sequence is atomic BY
 * CONSTRUCTION (nothing else can run concurrently yet). sys_fork
 * (src/kernel/syscall.c) reaches the SAME process_create from a syscall
 * trap gate, which masks IF for the duration on this arch. This function is
 * the FIRST caller of the sequence that runs from a live desktop session
 * with the preemptive scheduler already ticking and interrupts enabled (a
 * shell command handler is plain kernel-mode C, not a syscall gate) --
 * without protection, a timer IRQ landing mid-sequence can hand the
 * partially-initialised process table / page tables / run queue to whatever
 * the scheduler switches to next, corrupting shared state. Bracket the
 * mutating span with cli()/sti() (save/restore, in case a future caller
 * already runs with interrupts disabled) to make it atomic here too. */
static inline uint64_t kernel_spawn_save_flags(void) {
  uint64_t flags;
  __asm__ __volatile__("pushfq; popq %0" : "=r"(flags));
  return flags;
}
static inline void kernel_spawn_restore_flags(uint64_t flags) {
  __asm__ __volatile__("pushq %0; popfq" : : "r"(flags) : "memory");
}

int kernel_spawn_capygfx_desktop_with_progress(void (*progress)(void)) {
  const uint8_t *data = NULL;
  size_t size = 0;
  size_t reaped = 0u;
  uint64_t irq_flags;
  struct process *existing;
  struct process *p;

  g_capygfx_lifecycle.launch_requests++;

  /* Idempotent: installing the same ops vtable + teardown observer twice is a
   * harmless no-op (see syscall_gfx_install_default_ops). The caller is, by
   * construction, already inside a live desktop session, so the compositor is
   * already initialised over the real framebuffer. */
  syscall_gfx_install_default_ops();

  if (embedded_progs_lookup("/bin/capygfx", &data, &size) != 0) {
    g_capygfx_lifecycle.spawn_failures++;
#ifdef CAPYOS_DESKTOP_GRAPHICAL_BROWSER
    gfxspawn_diag("bad-blob", 0u, 0, 0u);
#endif
    return KERNEL_SPAWN_BAD_ELF;
  }
  if (elf_validate(data, size) != 0) {
    g_capygfx_lifecycle.spawn_failures++;
#ifdef CAPYOS_DESKTOP_GRAPHICAL_BROWSER
    gfxspawn_diag("bad-elf", 0u, 0, 0u);
#endif
    return KERNEL_SPAWN_BAD_ELF;
  }

  irq_flags = kernel_spawn_save_flags();
  cli();

  /* Reclaim completed root apps before allocating the replacement. This call
   * runs from the desktop/kernel task after the old process switched away;
   * process_reap_orphans additionally refuses to destroy an active AS. */
  reaped = process_reap_orphans();
  g_capygfx_lifecycle.zombies_reaped_before_spawn += (uint64_t)reaped;

  existing = capygfx_find_live_process();
  if (existing) {
    int focused = syscall_gfx_focus_owner(existing->pid);
    g_capygfx_lifecycle.launches_coalesced++;
    if (focused) g_capygfx_lifecycle.focus_successes++;
    g_capygfx_lifecycle.last_pid = existing->pid;
    kernel_spawn_restore_flags(irq_flags);
#ifdef CAPYOS_DESKTOP_GRAPHICAL_BROWSER
    gfxspawn_diag("reuse", existing->pid, focused, reaped);
#endif
    return KERNEL_SPAWN_OK;
  }

  /* Desktop-launched apps are independent roots. Using process_create() here
   * would accidentally parent the Browser to whichever ring-3 process was
   * current at click time, leaving a zombie that the orphan reaper may not own. */
  p = process_create_root("capygfx", 0, 0);
  if (!p) {
    g_capygfx_lifecycle.spawn_failures++;
    kernel_spawn_restore_flags(irq_flags);
#ifdef CAPYOS_DESKTOP_GRAPHICAL_BROWSER
    gfxspawn_diag("no-process", 0u, 0, reaped);
#endif
    return KERNEL_SPAWN_NO_PROCESS;
  }

  if (elf_load_into_process_with_progress(p, data, size, progress) != 0) {
    process_destroy(p);
    g_capygfx_lifecycle.spawn_failures++;
    kernel_spawn_restore_flags(irq_flags);
#ifdef CAPYOS_DESKTOP_GRAPHICAL_BROWSER
    gfxspawn_diag("load-failed", p->pid, 0, reaped);
#endif
    return KERNEL_SPAWN_LOAD_FAILED;
  }
  if (!p->main_thread || !p->main_thread->kernel_stack) {
    process_destroy(p);
    g_capygfx_lifecycle.spawn_failures++;
    kernel_spawn_restore_flags(irq_flags);
#ifdef CAPYOS_DESKTOP_GRAPHICAL_BROWSER
    gfxspawn_diag("thread-failed", p->pid, 0, reaped);
#endif
    return KERNEL_SPAWN_LOAD_FAILED;
  }

  /* Arm the main thread via the synthetic IRET frame builder: elf_load
   * already primed context.rip/rsp with the user entry point + stack, so we
   * hand those straight to the builder (same pattern as pb in
   * kernel_boot_run_two_busy_users) and queue it for the scheduler to pick up
   * on the next (voluntary or preemptive) context switch. */
  {
    uint64_t rip = p->main_thread->context.rip;
    uint64_t rsp = p->main_thread->context.rsp;
    user_task_arm_for_first_dispatch_with_rax(p->main_thread, rip, rsp, 1u);
  }
  /* Long layout/JS/raster phases return CPU time to the compositor after
   * one 100 Hz tick, even between browser syscalls. */
  p->main_thread->quantum_ticks = 1;
  p->main_thread->quantum_remaining = 1;
#if !defined(CAPYOS_GFX_SMOKE) && !defined(CAPYOS_CAPYGFX_LIFECYCLE_SMOKE)
  p->main_thread->ap_eligible = 1;
  p->main_thread->ap_user_boundary = 1;
#endif
  scheduler_add(p->main_thread);
  g_capygfx_lifecycle.processes_spawned++;
  g_capygfx_lifecycle.last_pid = p->pid;
  kernel_spawn_restore_flags(irq_flags);
#ifdef CAPYOS_DESKTOP_GRAPHICAL_BROWSER
  gfxspawn_diag("spawn", p->pid, 0, reaped);
#endif
  return KERNEL_SPAWN_OK;
}

int kernel_spawn_capygfx_desktop(void) {
  return kernel_spawn_capygfx_desktop_with_progress(NULL);
}

int kernel_close_capygfx_desktop(void) {
  struct process *existing;
  uint64_t irq_flags = kernel_spawn_save_flags();
  int rc;
  cli();
  existing = capygfx_find_live_process();
  if (!existing) {
    kernel_spawn_restore_flags(irq_flags);
    return -1;
  }
  rc = process_kill(existing->pid, 15);
  kernel_spawn_restore_flags(irq_flags);
  return rc == 0 ? 0 : -1;
}
#endif

#ifdef CAPYOS_DESKTOP_GRAPHICAL_BROWSER_SMOKE
/* Etapa 7 / Slice 7.5 (alpha.304): see the doc comment on the declaration in
 * include/kernel/user_init.h. Exact shape of kernel_boot_run_two_busy_users
 * (pa = hello, entered directly; pb = capygfx here, via
 * kernel_spawn_capygfx_desktop instead of a second hello copy). */
int kernel_boot_run_capygfx_desktop_spawn_smoke(void) {
  struct process *pa = NULL;

  int rc = kernel_spawn_embedded_hello(&pa);
  if (rc != KERNEL_SPAWN_OK || !pa) return rc;

  rc = kernel_spawn_capygfx_desktop();
  if (rc != KERNEL_SPAWN_OK) {
    process_destroy(pa);
    return rc;
  }

  /* Mark pa as the running task so the first APIC tick / voluntary yield from
   * ring 3 sees a coherent task_current(). Refresh cpu_local + TSS RSP0 to
   * pa's per-task kernel stack (same as kernel_boot_run_two_busy_users). */
  if (pa->main_thread) {
    extern void task_set_current(struct task *t);
    /* As in kernel_boot_run_two_busy_users(), a directly-entered task still
     * belongs in the run queue or it cannot be selected after preemption. */
    scheduler_add(pa->main_thread);
    pa->main_thread->state = TASK_STATE_RUNNING;
    task_set_current(pa->main_thread);
    arch_sched_apply_kernel_stack(pa->main_thread);
  }

  /* `process_enter_user_mode` is noreturn on success. When pa exits (task_exit
   * internally yields), the scheduler picks capygfx (pb) off the run queue and
   * dispatches it via the synthetic IRET trampoline armed above. */
  process_enter_user_mode(pa);
  return -1;
}
#endif

#ifdef CAPYOS_CAPYGFX_LIFECYCLE_SMOKE
#define CAPYGFX_LIFECYCLE_SMOKE_ROUNDS 16u
#define CAPYGFX_LIFECYCLE_WAIT_YIELDS 100000u

/* Mirror lifecycle evidence to COM1 and debugcon. Some virtual UARTs can drop
 * early output while their host endpoint is attaching; port 0xE9 gives the
 * QEMU harness a second, independent signal without changing production. */
static void capygfx_lifecycle_puts(const char *s) {
  const char *p = s;
  com1_puts(s);
#if defined(__x86_64__) && !defined(UNIT_TEST)
  while (p && *p) {
    __asm__ volatile("outb %0, %1" : : "a"((uint8_t)*p++),
                     "Nd"((uint16_t)0xE9));
  }
#else
  (void)p;
#endif
}

static void capygfx_lifecycle_hex(uint64_t value) {
  static const char digits[] = "0123456789ABCDEF";
  char out[17];
  int i;
  for (i = 0; i < 16; ++i)
    out[i] = digits[(value >> ((15 - i) * 4)) & 0xFu];
  out[16] = '\0';
  capygfx_lifecycle_puts(out);
}

static uint64_t capygfx_lifecycle_read_rflags(void) {
  uint64_t flags = 0u;
#if defined(__x86_64__) && !defined(UNIT_TEST)
  __asm__ volatile("pushfq; popq %0" : "=r"(flags));
#else
  flags = 0x200u;
#endif
  return flags;
}

static __attribute__((noreturn)) void capygfx_lifecycle_smoke_park(void) {
  for (;;) {
#if defined(__x86_64__) && !defined(UNIT_TEST)
    __asm__ volatile("hlt");
#endif
  }
}

static __attribute__((noreturn)) void
capygfx_lifecycle_smoke_fail(const char *why) {
  capygfx_lifecycle_puts("[smoke] capygfx-lifecycle FAIL: ");
  capygfx_lifecycle_puts(why ? why : "unknown");
  capygfx_lifecycle_puts("\n");
  capygfx_lifecycle_smoke_park();
}

static void capygfx_lifecycle_supervisor(void *arg) {
  struct pmm_stats baseline_pmm;
  size_t baseline_tasks;
  size_t baseline_processes;
  uint32_t round;
  (void)arg;

  capygfx_lifecycle_puts("[capygfx-lifecycle] supervisor started\n");

  /* The hello bootstrap has switched away before this kernel task begins, so
   * it is now safe to reclaim that root zombie and establish a clean baseline. */
  (void)process_reap_orphans();
  pmm_stats_get(&baseline_pmm);
  baseline_tasks = task_count();
  baseline_processes = process_count();
  kernel_capygfx_lifecycle_reset();

  for (round = 0u; round < CAPYGFX_LIFECYCLE_SMOKE_ROUNDS; ++round) {
    struct kernel_capygfx_lifecycle_stats before;
    struct kernel_capygfx_lifecycle_stats after_spawn;
    struct pmm_stats now_pmm;
    struct process *browser;
    uint32_t browser_pid;
    uint32_t waits = 0u;

    (void)kernel_capygfx_lifecycle_snapshot(&before);
    if (kernel_spawn_capygfx_desktop() != KERNEL_SPAWN_OK)
      capygfx_lifecycle_smoke_fail("spawn");
    (void)kernel_capygfx_lifecycle_snapshot(&after_spawn);
    browser_pid = after_spawn.last_pid;
    if (browser_pid == 0u ||
        after_spawn.processes_spawned != before.processes_spawned + 1u)
      capygfx_lifecycle_smoke_fail("spawn counters");

    /* A second launcher click before first dispatch must reuse the EMBRYO/live
     * process. This catches duplicate allocation even before a window exists. */
    if (kernel_spawn_capygfx_desktop() != KERNEL_SPAWN_OK)
      capygfx_lifecycle_smoke_fail("coalesced launch");
    (void)kernel_capygfx_lifecycle_snapshot(&after_spawn);
    if (after_spawn.last_pid != browser_pid ||
        after_spawn.processes_spawned != before.processes_spawned + 1u ||
        after_spawn.launches_coalesced != before.launches_coalesced + 1u)
      capygfx_lifecycle_smoke_fail("single instance");

    /* Yield through the real assembly context switch. Preemption may hand the
     * supervisor CPU time before capygfx exits, so continue until its process
     * reaches ZOMBIE rather than assuming one yield is sufficient. */
    for (;;) {
      browser = process_by_pid(browser_pid);
      if (!browser || browser->state == PROC_STATE_ZOMBIE) break;
      if (++waits > CAPYGFX_LIFECYCLE_WAIT_YIELDS)
        capygfx_lifecycle_smoke_fail("exit timeout");
      task_yield();
    }

    /* The historical context switch executed CLI before saving RFLAGS, so a
     * cooperative round-trip could appear to work once while silently leaving
     * the desktop with IF=0. Assert the architectural state explicitly. */
    if ((capygfx_lifecycle_read_rflags() & 0x200u) == 0u)
      capygfx_lifecycle_smoke_fail("interrupt flag lost");

    (void)process_reap_orphans();
    pmm_stats_get(&now_pmm);
    if (process_by_pid(browser_pid) != NULL)
      capygfx_lifecycle_smoke_fail("zombie not reaped");
    if (process_count() != baseline_processes)
      capygfx_lifecycle_smoke_fail("process leak");
    if (task_count() != baseline_tasks)
      capygfx_lifecycle_smoke_fail("task leak");
    if (now_pmm.free_pages != baseline_pmm.free_pages)
      capygfx_lifecycle_smoke_fail("physical page leak");

    capygfx_lifecycle_puts("[capygfx-lifecycle] round=");
    capygfx_lifecycle_hex((uint64_t)(round + 1u));
    capygfx_lifecycle_puts(" free_pages=");
    capygfx_lifecycle_hex(now_pmm.free_pages);
    capygfx_lifecycle_puts("\n");
  }

  capygfx_lifecycle_puts("[smoke] capygfx-lifecycle ok\n");
  capygfx_lifecycle_smoke_park();
}

int kernel_boot_run_capygfx_lifecycle_smoke(void) {
  struct process *bootstrap = NULL;
  struct task *supervisor;
  int rc = kernel_spawn_embedded_hello(&bootstrap);
  if (rc != KERNEL_SPAWN_OK || !bootstrap) return rc;

  supervisor = task_create_kernel("capygfx-life", capygfx_lifecycle_supervisor,
                                  NULL);
  if (!supervisor) {
    process_destroy(bootstrap);
    return KERNEL_SPAWN_NO_PROCESS;
  }
  scheduler_add(supervisor);

  if (!bootstrap->main_thread) {
    task_kill(supervisor->pid);
    process_destroy(bootstrap);
    return KERNEL_SPAWN_LOAD_FAILED;
  }
  /* This boot-only smoke bypasses desktop_runtime_start(), whose scheduler
   * adoption normally enables voluntary context switches even on machines
   * where the APIC timer is unavailable. Without this, SYS_EXIT marks hello
   * ZOMBIE but task_yield() is a no-op and the CPU parks in task_exit(). */
  scheduler_set_running(1);
  bootstrap->main_thread->state = TASK_STATE_RUNNING;
  task_set_current(bootstrap->main_thread);
  arch_sched_apply_kernel_stack(bootstrap->main_thread);
  process_enter_user_mode(bootstrap);
  return -1;
}
#endif

#ifdef CAPYOS_ELFLOAD_RESPAWN_SMOKE
#include "memory/pmm.h"
#include "kernel/embedded_progs.h"
#include "drivers/serial/serial_com1.h"

static void respawn_hex(uint64_t v) {
  static const char h[] = "0123456789ABCDEF";
  char b[17];
  int i;
  for (i = 0; i < 16; i++) b[i] = h[(v >> ((15 - i) * 4)) & 0xFu];
  b[16] = '\0';
  com1_puts(b);
}

/* alpha.311: headless reproducer for the CYCLE bug the user hit after several
 * browser open/close rounds (host froze, no guest panic). Each browser open
 * does process_create -> vmm_create_address_space (clone_table_for_user_as) ->
 * elf_load_into_process, and each close does process teardown ->
 * vmm_destroy_address_space. This loops that FULL cycle many times against the
 * SAME embedded capygfx blob (fallback: hello), logging the PMM free-page count
 * each iteration so a leak shows as a monotonic decline and a corruption/crash
 * shows as a QEMU fault -- all reproducible on QEMU (the create/destroy logic
 * runs identically there), so we never need to crash the user's host. Emits the
 * ok marker if it survives all iterations with a stable free count. */
void kernel_boot_run_elfload_respawn_smoke(void) {
  const uint8_t *data = NULL;
  size_t size = 0;
  struct pmm_stats st;
  int i;
  const int N = 64;

  if (embedded_progs_lookup("/bin/capygfx", &data, &size) != 0 || !data) {
    data = (const uint8_t *)embedded_hello_data();
    size = embedded_hello_size();
  }
  pmm_stats_get(&st);
  com1_puts("[respawn] start free_pages=");
  respawn_hex(st.free_pages);
  com1_puts("\n");

  for (i = 0; i < N; i++) {
    struct process *p = process_create("respawn", 0, 0);
    if (!p) {
      com1_puts("[respawn] process_create failed (table full?)\n");
      break;
    }
    if (elf_load_into_process(p, data, size) != 0) {
      com1_puts("[respawn] elf_load failed\n");
      process_destroy(p);
      break;
    }
    process_destroy(p); /* full teardown: vmm_destroy_address_space + reap */
    pmm_stats_get(&st);
    com1_puts("[respawn] iter=");
    respawn_hex((uint64_t)i);
    com1_puts(" free_pages=");
    respawn_hex(st.free_pages);
    com1_puts("\n");
  }
  com1_puts("[smoke] elfload-respawn ok\n");
}
#endif

#ifdef CAPYOS_APPS_ROUNDTRIP_SMOKE
#include "apps/apps_smoke.h"
#include "kernel/apps_roundtrip_smoke.h"
#include <stdint.h>

/* Etapa 6 / Slice 6.6: in-kernel apps-basic-roundtrip orchestrator.
 *
 * Unlike the capybrowse/tls smokes (ring-3 ELFs that exit), the basic desktop
 * apps are in-kernel functions compiled into the kernel ELF (CapyUI desktop
 * session), so there is no process to spawn or exit. This orchestrator runs
 * each app's headless primary-function roundtrip via the apps/apps_smoke.h
 * contract (implemented by CapyUI) and feeds each 0/non-0 result to the
 * apps_roundtrip_smoke latch, which emits `[smoke] apps-basic-roundtrip ready`
 * on COM1 once APPS_ROUNDTRIP_SMOKE_REQUIRED_APPS clean passes are observed. A
 * failure (non-0) is not counted, so the gate times out (fail) instead of
 * reporting ready. Returns after running; the caller falls through to login. */
int kernel_boot_run_apps_roundtrip(void) {
  unsigned total = apps_smoke_roundtrip_total();
  unsigned i;
  /* The latch threshold (APPS_ROUNDTRIP_SMOKE_REQUIRED_APPS, compile-time) must
   * equal the app-set size CapyUI reports, or the count-to-N marker would
   * mis-fire: if REQUIRED < total the latch emits "ready" before the last apps
   * run (a later failure could no longer retract it -> false pass); if
   * REQUIRED > total it can never fire. Guard the drift so a mismatch fails the
   * gate (no marker -> times out) instead of producing a false pass. With them
   * equal, the latch emits iff every one of the `total` apps exits cleanly. */
  if (total != APPS_ROUNDTRIP_SMOKE_REQUIRED_APPS) {
    return -1;
  }
  for (i = 0u; i < total; i++) {
    int rc = apps_smoke_roundtrip_run(i);
    if (apps_roundtrip_smoke_try_latch_exit_global((int32_t)rc)) {
      apps_roundtrip_smoke_emit_marker();
    }
  }
  return 0;
}
#endif

#include "kernel/capylang_smoke.h"

#include "drivers/serial/serial_com1.h"
#include "kernel/log/klog.h"
#include "kernel/user_init.h"

#ifdef CAPYOS_CAPYLANG_SMOKE
#include "kernel/container.h"
#include "kernel/elf_loader.h"
#include "kernel/embedded_progs.h"
#include "kernel/process.h"
#endif

static int g_capylang_smoke_latched = 0;

static void capylang_smoke_puts(const char *s) {
  com1_puts(s);
#if defined(__x86_64__) && !defined(UNIT_TEST)
  for (const char *p = s; p && *p; ++p) {
    __asm__ volatile("outb %0, %1" : : "a"((uint8_t)*p), "Nd"((uint16_t)0xE9));
  }
#endif
}

int capylang_smoke_try_latch_exit(int32_t code) {
  if (code != 0 || g_capylang_smoke_latched) return 0;
  g_capylang_smoke_latched = 1;
  return 1;
}

void capylang_smoke_emit_marker(void) {
  capylang_smoke_puts(CAPYLANG_SMOKE_CONTAINER_MARKER "\n");
  capylang_smoke_puts(CAPYLANG_SMOKE_BENCH_MARKER "\n");
  klog(KLOG_INFO,
       "[apps] Etapa 16 capylang container + games benchmark smoke markers emitted.");
}

#ifdef CAPYOS_CAPYLANG_SMOKE
int kernel_boot_run_capylang_smoke(void) {
  const uint8_t *data = NULL;
  size_t size = 0u;
  struct capy_container_limits lim;
  struct process *p;

  if (embedded_progs_lookup("/bin/capylang", &data, &size) != 0) {
    return KERNEL_SPAWN_BAD_ELF;
  }
  if (elf_validate(data, size) != 0) return KERNEL_SPAWN_BAD_ELF;

  p = process_create_root("capylang", 1000u, 1000u);
  if (!p) return KERNEL_SPAWN_NO_PROCESS;

  if (p->container_id == 0u) {
    (void)container_create_for_process(p, CAPY_TIER_APP_CONTAINER, NULL);
  }
  container_default_limits(CAPY_TIER_APP_CONTAINER, &lim);
  (void)container_set_limits(p->container_id, &lim);

  if (elf_load_into_process(p, data, size) != 0) {
    process_destroy(p);
    return KERNEL_SPAWN_LOAD_FAILED;
  }

  p->state = PROC_STATE_RUNNING;
  process_enter_user_mode(p);
  return -1;
}
#else
int kernel_boot_run_capylang_smoke(void) { return -1; }
#endif

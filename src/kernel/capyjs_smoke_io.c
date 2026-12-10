#include "kernel/capyjs_smoke.h"
#include "drivers/serial/serial_com1.h"
#include "kernel/log/klog.h"
#include "kernel/user_init.h"
#ifdef CAPYOS_BROWSER_JS_DOM_SMOKE
#include "kernel/elf_loader.h"
#include "kernel/embedded_progs.h"
#include "kernel/process.h"
#endif

void capyjs_smoke_emit_marker(void) {
  com1_puts("[smoke] browser-media ready\n");
  com1_puts(CAPYJSSMOKE_MARKER "\n");
  klog(KLOG_INFO,
       "[apps] Etapa 12 browser-js-dom + rich-media smoke markers emitted on COM1.");
}

#ifdef CAPYOS_BROWSER_JS_DOM_SMOKE
int kernel_boot_run_capyjs_smoke(void) {
  const uint8_t *data = NULL;
  size_t size = 0;
  if (embedded_progs_lookup("/bin/capyjs_smoke", &data, &size) != 0) {
    return KERNEL_SPAWN_BAD_ELF;
  }
  if (elf_validate(data, size) != 0) return KERNEL_SPAWN_BAD_ELF;

  struct process *p = process_create("capyjs_smoke", 0, 0);
  if (!p) return KERNEL_SPAWN_NO_PROCESS;

  if (elf_load_into_process(p, data, size) != 0) {
    process_destroy(p);
    return KERNEL_SPAWN_LOAD_FAILED;
  }

  process_enter_user_mode(p);
  return -1;
}
#endif

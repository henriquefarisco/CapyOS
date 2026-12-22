#ifndef KERNEL_SYSTEM_BROWSER_STORE_H
#define KERNEL_SYSTEM_BROWSER_STORE_H

#include <stddef.h>
#include <stdint.h>

#define SYSTEM_BROWSER_ELF_PATH      "/system/bin/capybrowser.elf"
#define SYSTEM_BROWSER_FONT_PATH     "/system/share/fonts/noto_sans.bin"
#define SYSTEM_BROWSER_MANIFEST_PATH "/system/share/capybrowser/manifest.cfg"

void system_browser_store_set_esp(uint64_t lba_start, uint64_t lba_count);

/* Ensures /system/bin/capybrowser.elf and /system/share/fonts/noto_sans.bin
 * exist and pass streaming SHA-256 verification on encrypted CapyFS v3.
 * Installs atomically from the ESP only when absent; refuses to silently
 * overwrite or fall back if an on-disk copy fails integrity verification. */
int system_browser_store_ensure_provisioned(void);

/* Verifies the on-disk browser binary against its manifest and fills out_path.
 * Fail-closed: returns -1 on missing or corrupt image (no embedded fallback). */
int system_browser_store_resolve_for_launch(char *out_path, size_t out_cap);

#endif /* KERNEL_SYSTEM_BROWSER_STORE_H */

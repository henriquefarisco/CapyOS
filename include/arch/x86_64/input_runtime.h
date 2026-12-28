#ifndef ARCH_X86_64_INPUT_RUNTIME_H
#define ARCH_X86_64_INPUT_RUNTIME_H

#include <stdint.h>

enum x64_input_backend {
  X64_INPUT_BACKEND_NONE = 0,
  X64_INPUT_BACKEND_EFI,
  X64_INPUT_BACKEND_PS2,
  X64_INPUT_BACKEND_HYPERV,
  X64_INPUT_BACKEND_COM1,
  /* Etapa 3 — Slice 3D §14.1: USB HID keyboard as a first-class
   * input backend. Drained from `usb_hid_keyboard_poll` which is
   * fed by `SYSTEM_WORK_USB_POLL` running through xHCI interrupt
   * transfers. Selected in the native group together with PS/2
   * and Hyper-V so the desktop session works post-ExitBootServices
   * without relying on `EFI ConIn`. */
  X64_INPUT_BACKEND_USB,
};

struct x64_input_config {
  int prefer_native;
  int has_efi;
  int has_ps2;
  int has_hyperv;
  int hyperv_deferred;
  int has_com1;
  int has_usb;
  uint64_t efi_system_table;
};

struct x64_input_runtime {
  /* Capacity sized for all 5 backends (EFI, PS/2, Hyper-V, USB, COM1)
   * so the registration order never silently drops one. */
  enum x64_input_backend order[5];
  uint32_t order_count;
  enum x64_input_backend primary_backend;
  enum x64_input_backend last_backend;
  int prefer_native;
  int has_efi;
  int has_ps2;
  int has_hyperv;
  int hyperv_confirmed;
  int hyperv_preferred;
  int hyperv_transport_prepared;
  int ps2_fallback_parked;
  int hyperv_deferred;
  int hyperv_promotion_attempted;
  uint32_t hyperv_promotion_attempts;
  uint32_t hyperv_prepare_attempts;
  uint32_t hyperv_event_count;
  uint32_t hyperv_degrade_count;
  int32_t hyperv_prepare_last_result;
  uint64_t hyperv_retry_tick;
  int has_com1;
  int has_usb;
  uint64_t efi_system_table;
  int native_confirmed;
  int firmware_retired;
  int shift_active;
  int ctrl_active;
  int alt_active;
  int altgr_active;
  int capslock_active;
  int super_active;
  int super_used;
  int keypad_navigation;
  uint8_t pause_remaining;
  int ps2_extended_prefix;
  int hyperv_extended_prefix;
  char dead_accent;
  char pending_char;
  /* VT100/CSI escape sequence buffer: stores the tail after ESC (e.g. "[A"
   * or "[96~") and drains one ASCII byte at a time by poll_char so no
   * special key ever shares the 0x80..0xFF byte range with accented chars. */
  char escape_seq[6];
  uint8_t escape_seq_len;
  uint8_t escape_seq_pos;
};

struct x64_input_probe_result {
  int has_efi;
  int has_ps2;
  int has_hyperv;
  int has_hyperv_ready;
  int has_hyperv_deferred;
  int has_com1;
  int has_usb;
  uint64_t efi_system_table;
};

void x64_input_probe_backends(struct x64_input_probe_result *result,
                              int firmware_input_allowed,
                              int boot_services_active,
                              uint64_t efi_system_table,
                              int is_hyperv,
                              void (*print)(const char *));
void x64_input_runtime_init(struct x64_input_runtime *runtime,
                            const struct x64_input_config *config);
int x64_input_poll_char(struct x64_input_runtime *runtime, char *out_char);
int x64_input_has_any(const struct x64_input_runtime *runtime);
uint32_t x64_input_backend_count(const struct x64_input_runtime *runtime);
enum x64_input_backend
x64_input_backend_at(const struct x64_input_runtime *runtime, uint32_t index);
void x64_input_note_backend(struct x64_input_runtime *runtime,
                            enum x64_input_backend backend);
const char *x64_input_backend_name(enum x64_input_backend backend);
const char *x64_input_primary_backend_name(const struct x64_input_runtime *runtime);
const char *x64_input_last_backend_name(const struct x64_input_runtime *runtime);
const char *x64_input_priority_mode(const struct x64_input_runtime *runtime);
const char *x64_input_firmware_state(const struct x64_input_runtime *runtime);
const char *x64_input_hyperv_state(const struct x64_input_runtime *runtime);
int x64_input_has_firmware_backend(const struct x64_input_runtime *runtime);
int x64_input_has_native_backend(const struct x64_input_runtime *runtime);
void x64_input_retire_firmware_backend(struct x64_input_runtime *runtime);
int x64_input_try_enable_hyperv_native(struct x64_input_runtime *runtime,
                                       int boot_services_active,
                                       void (*print)(const char *));
int x64_input_force_enable_hyperv_native(struct x64_input_runtime *runtime,
                                         int boot_services_active,
                                         void (*print)(const char *));
int x64_input_try_prepare_hyperv_runtime(struct x64_input_runtime *runtime,
                                         int boot_services_active,
                                         void (*print)(const char *));
void x64_input_enable_auto_promotion(void);

#endif /* ARCH_X86_64_INPUT_RUNTIME_H */

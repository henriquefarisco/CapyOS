#ifndef KERNEL_CAPYJS_SMOKE_H
#define KERNEL_CAPYJS_SMOKE_H

#include <stdint.h>

/*
 * Etapa 12 — sandboxed JavaScript + DOM bridge VMware/QEMU acceptance gate.
 *
 * The ring-3 `/bin/capyjs_smoke` binary executes the CapyJS engine over the
 * versioned `capy-js-dom-bridge` ABI v1 with zero OS syscalls from scripts,
 * verifies mutable DOM/title updates, loop/budget termination, hostile script
 * containment, capability enforcement, and ABI fail-closed behavior, then calls
 * `capy_exit(0)` iff all checks succeed.
 */

#define CAPYJSSMOKE_GATE_VERSION 1
#define CAPYJSSMOKE_MARKER "[smoke] browser-js-dom ready"
#define CAPYJSSMOKE_SUCCESS_EXIT_CODE 0

struct capyjs_smoke_state {
  uint32_t successes_observed;
  uint8_t emitted;
};

void capyjs_smoke_state_reset(struct capyjs_smoke_state *state);
int capyjs_smoke_gate_observed(uint32_t successes_observed);
int capyjs_smoke_observe_exit(struct capyjs_smoke_state *state,
                              int32_t exit_code);
int capyjs_smoke_try_latch_exit_global(int32_t exit_code);
void capyjs_smoke_global_reset(void);
void capyjs_smoke_emit_marker(void);

#endif /* KERNEL_CAPYJS_SMOKE_H */

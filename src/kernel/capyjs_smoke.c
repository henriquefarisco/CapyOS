#include "kernel/capyjs_smoke.h"

#include <stddef.h>

void capyjs_smoke_state_reset(struct capyjs_smoke_state *state) {
  if (!state) return;
  state->successes_observed = 0u;
  state->emitted = 0u;
}

int capyjs_smoke_gate_observed(uint32_t successes_observed) {
  return successes_observed >= 1u;
}

int capyjs_smoke_observe_exit(struct capyjs_smoke_state *state,
                              int32_t exit_code) {
  if (!state) return 0;
  if (exit_code != CAPYJSSMOKE_SUCCESS_EXIT_CODE) return 0;
  if (state->successes_observed < 0xFFFFFFFFu) {
    state->successes_observed++;
  }
  if (state->emitted) return 0;
  if (!capyjs_smoke_gate_observed(state->successes_observed)) return 0;
  state->emitted = 1u;
  return 1;
}

static struct capyjs_smoke_state g_global_state;

void capyjs_smoke_global_reset(void) {
  capyjs_smoke_state_reset(&g_global_state);
}

int capyjs_smoke_try_latch_exit_global(int32_t exit_code) {
  return capyjs_smoke_observe_exit(&g_global_state, exit_code);
}

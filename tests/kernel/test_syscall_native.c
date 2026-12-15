#include "kernel/container.h"
#include "kernel/process.h"
#include "kernel/syscall.h"
#include "kernel/syscall_native.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern void process_set_current(struct process *p);

static int g_tone_calls = 0;
static uint32_t g_last_freq = 0u;
static uint32_t g_last_dur = 0u;
static uint32_t g_last_gain = 0u;

static uint64_t fake_clock_us(void) { return 9876543210ULL; }

static int fake_audio_tone(uint32_t freq_hz, uint32_t duration_ms,
                           uint32_t gain_q15, uint32_t app_id) {
  (void)app_id;
  g_tone_calls++;
  g_last_freq = freq_hz;
  g_last_dur = duration_ms;
  g_last_gain = gain_q15;
  return 0;
}

static int fake_audio_status(struct capy_audio_status_abi *out) {
  memset(out, 0, sizeof(*out));
  out->initialized = 1u;
  out->playing = 1u;
  out->low_latency = 1u;
  out->available = 1u;
  out->master_volume = 80u;
  out->sample_rate = 48000u;
  out->channels = 2u;
  return 0;
}

static int fake_container_self(uint32_t pid, uint32_t container_id,
                               struct capy_container_info_abi *out) {
  memset(out, 0, sizeof(*out));
  out->abi_version = CAPY_CONTAINER_INFO_ABI_VERSION;
  out->id = container_id;
  out->owner_pid = pid;
  out->tier = CAPY_TIER_APP_CONTAINER;
  out->state = CONTAINER_STATE_ACTIVE;
  out->max_ram_pages = 4096u;
  return 0;
}

int test_syscall_native_run(void) {
  int failures = 0;
  struct process proc;
  struct syscall_frame f;
  struct capy_audio_status_abi ast;
  struct capy_container_info_abi cinfo;
  struct syscall_native_ops ops = {
      fake_clock_us, fake_audio_tone, fake_audio_status, fake_container_self};
  const struct syscall_native_ops *prev_ops = syscall_native_get_ops();

  printf("[test_syscall_native]\n");
  memset(&proc, 0, sizeof(proc));
  proc.pid = 42u;
  proc.container_id = 7u;
  process_set_current(&proc);
  syscall_native_install_ops(&ops);

  memset(&f, 0, sizeof(f));
  if (sys_clock_monotonic_us(&f) != (int64_t)9876543210ULL) {
    printf("  FAIL: clock monotonic mismatch\n");
    failures++;
  }

  f.rdi = 440u;
  f.rsi = 250u;
  f.rdx = 12000u;
  f.r10 = 9u;
  g_tone_calls = 0;
  if (sys_audio_tone(&f) != 0 || g_tone_calls != 1 || g_last_freq != 440u ||
      g_last_dur != 250u || g_last_gain != 12000u) {
    printf("  FAIL: audio_tone valid call failed\n");
    failures++;
  }

  f.rdi = 5u; /* < 20 Hz must be rejected */
  if (sys_audio_tone(&f) != -1) {
    printf("  FAIL: audio_tone below-min freq accepted\n");
    failures++;
  }

  f.rdi = (uint64_t)(uintptr_t)&ast;
  if (sys_audio_status(&f) != 0 || ast.sample_rate != 48000u ||
      ast.low_latency != 1u) {
    printf("  FAIL: audio_status mismatch\n");
    failures++;
  }

  f.rdi = (uint64_t)(uintptr_t)&cinfo;
  if (sys_container_self(&f) != 0 || cinfo.id != 7u || cinfo.owner_pid != 42u ||
      cinfo.tier != CAPY_TIER_APP_CONTAINER) {
    printf("  FAIL: container_self mismatch\n");
    failures++;
  }

  syscall_native_install_ops(NULL);
  if (sys_clock_monotonic_us(&f) != -1 || sys_audio_status(&f) != -1) {
    printf("  FAIL: null ops should fail closed\n");
    failures++;
  }

  syscall_native_install_ops(prev_ops);
  process_set_current(NULL);
  return failures;
}

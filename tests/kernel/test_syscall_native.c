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

static int g_pcm_calls = 0;
static size_t g_pcm_last_len = 0u;
static uint32_t g_pcm_last_app = 0u;

static int fake_audio_pcm_play(uint32_t app_id, const uint8_t *wav_data,
                               size_t wav_len) {
  g_pcm_calls++;
  g_pcm_last_app = app_id;
  g_pcm_last_len = wav_data ? wav_len : 0u;
  return 0;
}

static int fake_query_caps(struct capy_caps_info_abi *out) {
  out->caps_lo = CAPY_CAP_VFS_STAT_LSEEK | CAPY_CAP_CONTAINER_V1 |
                 CAPY_CAP_CLOCK_MONO_US | CAPY_CAP_AUDIO_STREAM_PCM;
  out->caps_hi = 0ULL;
  out->max_user_low = 0x04000000ULL;
  return 0;
}

int test_syscall_native_run(void) {
  int failures = 0;
  struct process proc;
  struct syscall_frame f;
  struct capy_audio_status_abi ast;
  struct capy_container_info_abi cinfo;
  struct syscall_native_ops ops = {
      fake_clock_us, fake_audio_tone, fake_audio_status, fake_container_self,
      fake_audio_pcm_play, fake_query_caps};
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

  {
    static uint8_t fake_wav[64];
    memset(fake_wav, 0x5Au, sizeof(fake_wav));
    memcpy(fake_wav, "RIFF", 4u);
    g_pcm_calls = 0;
    f.rdi = (uint64_t)(uintptr_t)fake_wav;
    f.rsi = sizeof(fake_wav);
    f.rdx = 0x42524F57u;
    if (sys_audio_pcm_play(&f) != 0 || g_pcm_calls != 1 ||
        g_pcm_last_len != sizeof(fake_wav) ||
        g_pcm_last_app != 0x42524F57u) {
      printf("  FAIL: audio_pcm_play valid call failed\n");
      failures++;
    }
    f.rdi = 0u;
    f.rsi = 0u;
    if (sys_audio_pcm_play(&f) != 0 || g_pcm_calls != 2 || g_pcm_last_len != 0u) {
      printf("  FAIL: audio_pcm_play stop call failed\n");
      failures++;
    }
    f.rdi = 0u;
    f.rsi = 64u;
    if (sys_audio_pcm_play(&f) != -1) {
      printf("  FAIL: audio_pcm_play NULL ptr accepted\n");
      failures++;
    }
    f.rdi = (uint64_t)(uintptr_t)fake_wav;
    f.rsi = (2u * 1024u * 1024u) + 1u;
    if (sys_audio_pcm_play(&f) != -1) {
      printf("  FAIL: audio_pcm_play >2 MiB accepted\n");
      failures++;
    }
  }

  {
    /* T01: capability query ABI, validation, intact buffer on error, fallback */
    struct capy_caps_info_abi caps, sentinel;
    memset(&caps, 0xA5, sizeof(caps));
    caps.abi_version = CAPY_CAPS_ABI_VERSION;
    caps.struct_size = (uint32_t)sizeof(caps);
    caps.flags = 0u;
    f.rdi = (uint64_t)(uintptr_t)&caps;
    if (sys_query_caps(&f) != 0 || caps.syscall_count != SYSCALL_COUNT ||
        !capy_has_cap(&caps, CAPY_CAP_CONTAINER_V1) ||
        !capy_has_cap(&caps, CAPY_CAP_AUDIO_STREAM_PCM) ||
        capy_has_cap(&caps, CAPY_CAP_MPROTECT_WX) ||
        capy_has_cap(&caps, CAPY_CAP_THREADS_FUTEX) ||
        capy_has_cap(&caps, CAPY_CAP_SHM_IPC) ||
        capy_has_cap(&caps, CAPY_CAP_NET_POLL_IPV6) ||
        capy_has_cap(&caps, CAPY_CAP_GFX_CLIPBOARD_IME) ||
        capy_has_cap(&caps, CAPY_CAP_GFX_SHARED_SURFACE) ||
        caps.max_user_low != 0x04000000ULL) {
      printf("  FAIL: query_caps valid call failed\n");
      failures++;
    }

    /* Smaller struct size rejected with buffer untouched. */
    memset(&caps, 0x5A, sizeof(caps));
    caps.abi_version = CAPY_CAPS_ABI_VERSION;
    caps.struct_size = (uint32_t)(sizeof(caps) - 1u);
    caps.flags = 0u;
    sentinel = caps;
    if (sys_query_caps(&f) != CAPY_ERR_BADSIZE ||
        memcmp(&caps, &sentinel, sizeof(caps)) != 0) {
      printf("  FAIL: query_caps short size check failed\n");
      failures++;
    }

    /* Unknown ABI version rejected with buffer untouched. */
    memset(&caps, 0x5A, sizeof(caps));
    caps.abi_version = CAPY_CAPS_ABI_VERSION + 1u;
    caps.struct_size = (uint32_t)sizeof(caps);
    caps.flags = 0u;
    sentinel = caps;
    if (sys_query_caps(&f) != CAPY_ERR_NOSYS ||
        memcmp(&caps, &sentinel, sizeof(caps)) != 0) {
      printf("  FAIL: query_caps bad version check failed\n");
      failures++;
    }

    /* Unknown flags rejected with buffer untouched. */
    memset(&caps, 0x5A, sizeof(caps));
    caps.abi_version = CAPY_CAPS_ABI_VERSION;
    caps.struct_size = (uint32_t)sizeof(caps);
    caps.flags = 1u;
    sentinel = caps;
    if (sys_query_caps(&f) != CAPY_ERR_FLAGS ||
        memcmp(&caps, &sentinel, sizeof(caps)) != 0) {
      printf("  FAIL: query_caps unknown flags check failed\n");
      failures++;
    }

    /* NULL and kernel-half pointers rejected cleanly. */
    f.rdi = 0u;
    if (sys_query_caps(&f) != CAPY_ERR_FAULT) {
      printf("  FAIL: query_caps NULL ptr accepted\n");
      failures++;
    }
    f.rdi = 0xFFFF800000001000ULL;
    if (sys_query_caps(&f) != CAPY_ERR_FAULT) {
      printf("  FAIL: query_caps kernel ptr accepted\n");
      failures++;
    }

    /* Absent backend (simulates old kernel / missing capability) fails closed. */
    syscall_native_install_ops(NULL);
    memset(&caps, 0, sizeof(caps));
    caps.abi_version = CAPY_CAPS_ABI_VERSION;
    caps.struct_size = (uint32_t)sizeof(caps);
    f.rdi = (uint64_t)(uintptr_t)&caps;
    if (sys_query_caps(&f) != CAPY_ERR_NOSYS ||
        capy_has_cap(&caps, CAPY_CAP_VFS_STAT_LSEEK) ||
        capy_has_cap(NULL, CAPY_CAP_VFS_STAT_LSEEK)) {
      printf("  FAIL: query_caps absent-ops fallback failed\n");
      failures++;
    }
    syscall_native_install_ops(&ops);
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

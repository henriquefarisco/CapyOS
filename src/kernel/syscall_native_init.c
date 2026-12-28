#include "kernel/syscall_native.h"

#include "arch/x86_64/timebase.h"
#include "audio/audio_service.h"
#include "kernel/container.h"
#include "kernel/syscall_gfx.h"
#include "kernel/syscall_net.h"
#include "memory/vmm.h"

#include <stddef.h>
#include <stdint.h>

#define NATIVE_AUDIO_DEFAULT_APP 0x4d504c59u

static uint64_t native_backend_clock_monotonic_us(void) {
  return x64_timebase_now_us();
}

static int native_backend_audio_tone(uint32_t freq_hz, uint32_t duration_ms,
                                     uint32_t gain_q15, uint32_t app_id) {
  uint32_t target_app = app_id ? app_id : NATIVE_AUDIO_DEFAULT_APP;
  (void)freq_hz;
  (void)duration_ms;
  if (gain_q15 == 0u) {
    return audio_service_stop_app(target_app);
  }
  return audio_service_play_test_tone(target_app);
}

static int native_backend_audio_status(struct capy_audio_status_abi *out) {
  struct audio_service_status st;
  struct audio_ring_telemetry tel;
  size_t i;
  uint8_t *dst = (uint8_t *)out;
  if (!out) return -1;
  for (i = 0u; i < sizeof(*out); ++i) dst[i] = 0u;
  if (audio_service_get_status(&st) != 0) return -1;
  out->initialized = st.initialized ? 1u : 0u;
  out->playing = st.playing ? 1u : 0u;
  out->available = st.available ? 1u : 0u;
  out->master_volume = st.global_volume;
  out->active_app_id = st.active_app_id;
  out->sample_rate = st.sample_rate;
  out->channels = (uint32_t)st.channels;
  out->played_frames = st.played_frames;
  out->source_frames = st.source_frames;
  out->playback_id = st.playback_id;
  if (audio_service_get_telemetry(&tel) == 0) {
    out->low_latency = tel.target_lead_fragments <= 2u ? 1u : 0u;
    out->underruns = (uint32_t)tel.underrun_events;
  }
  return 0;
}

static int native_backend_container_self(uint32_t pid, uint32_t container_id,
                                         struct capy_container_info_abi *out) {
  struct capy_container_stats st;
  size_t i;
  uint8_t *dst = (uint8_t *)out;
  if (!out) return -1;
  for (i = 0u; i < sizeof(*out); ++i) dst[i] = 0u;
  out->abi_version = CAPY_CONTAINER_INFO_ABI_VERSION;
  if (container_id != 0u && container_get_stats(container_id, &st) == 0) {
    /* Resolved explicitly by container id. */
  } else if (container_get_by_pid(pid, &st) != 0) {
    out->id = container_id;
    out->owner_pid = pid;
    return 0;
  }
  out->id = st.id;
  out->owner_pid = st.owner_pid;
  out->tier = st.tier;
  out->state = (uint32_t)st.state;
  out->capabilities = st.capabilities;
  out->rss_pages = st.rss_pages;
  out->max_ram_pages = st.max_ram_pages;
  out->cpu_ticks_bsp = st.cpu_ticks_bsp;
  out->cpu_ticks_ap = st.cpu_ticks_ap;
  out->cpu_quota_ticks = st.cpu_quota_ticks;
  out->cpu_window_ticks = st.cpu_window_ticks;
  out->open_fds = st.open_fds;
  out->max_fds = st.max_fds;
  out->open_windows = st.open_windows;
  out->max_windows = st.max_windows;
  for (i = 0u; i + 1u < CAPY_CONTAINER_NAME_ABI_MAX && st.name[i]; ++i) {
    out->name[i] = st.name[i];
  }
  out->name[CAPY_CONTAINER_NAME_ABI_MAX - 1u] = '\0';
  return 0;
}

static int native_backend_audio_pcm_play(uint32_t app_id,
                                         const uint8_t *wav_data,
                                         size_t wav_len) {
  uint32_t target_app = app_id ? app_id : NATIVE_AUDIO_DEFAULT_APP;
  if (!wav_data || wav_len == 0u) {
    return audio_service_stop_app(target_app);
  }
  return audio_service_play_wav_memory(target_app, wav_data, wav_len);
}

static int native_backend_query_caps(struct capy_caps_info_abi *out) {
  struct audio_service_status ast;
  uint64_t caps = CAPY_CAP_VFS_STAT_LSEEK | CAPY_CAP_AUDIO_PCM_V1 |
                  CAPY_CAP_CONTAINER_V1 | CAPY_CAP_CLOCK_MONO_US |
                  CAPY_CAP_MPROTECT_WX | CAPY_CAP_ELF_STREAM_EXEC;
  if (!out) return -1;
  if (syscall_gfx_get_ops()) caps |= CAPY_CAP_GFX_SURFACE_V1;
  if (syscall_net_get_ops()) caps |= CAPY_CAP_NET_IPV4_V1;
  if (audio_service_get_status(&ast) == 0 && ast.initialized && ast.available) {
    caps |= CAPY_CAP_AUDIO_STREAM_PCM;
  }
  out->caps_lo = caps;
  out->caps_hi = 0ULL;
  out->max_user_low = VMM_LOW_KERNEL_CLONE_BASE;
  return 0;
}

static const struct syscall_native_ops g_default_native_ops = {
    native_backend_clock_monotonic_us,
    native_backend_audio_tone,
    native_backend_audio_status,
    native_backend_container_self,
    native_backend_audio_pcm_play,
    native_backend_query_caps,
};

void syscall_native_install_default_ops(void) {
  syscall_native_install_ops(&g_default_native_ops);
}

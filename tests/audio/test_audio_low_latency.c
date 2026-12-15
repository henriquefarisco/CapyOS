#include "audio/audio_engine.h"
#include "audio/audio_output.h"
#include "audio/audio_ring.h"
#include "audio/audio_service.h"
#include "drivers/audio/ac97.h"
#include "drivers/audio/hda.h"
#include "fs/vfs.h"
#include "kernel/scheduler.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned plays, stops, steps;
static int16_t dma_samples[32768];
static uint32_t hardware_position, hardware_clock;
static enum hda_runtime_state hardware_state = HDA_STATE_READY;
extern void (*audio_mock_timer_service)(void);

void *kalloc(size_t size) { return calloc(1u, size); }
void kfree(void *p) { free(p); }
void klog(int level, const char *msg) { (void)level; (void)msg; }
void kmemzero(void *ptr, size_t size) { memset(ptr, 0, size); }
int hda_init(void) { return 0; }
void hda_stop(void) { ++stops; hardware_state = HDA_STATE_READY; }
void hda_request_stop(void) {}
int hda_get_status(struct hda_runtime_status *status) {
  *status = (struct hda_runtime_status){
      .state = hardware_state,
      .buffer_bytes = 65536u,
      .position_bytes = hardware_position,
      .wallclock_ticks = hardware_clock,
  };
  return 0;
}
int hda_play_stereo_s16(const int16_t *samples, size_t frames) {
  assert(frames > 0 && frames <= 16384u);
  ++plays;
  memcpy(dma_samples, samples, frames * 4u);
  hardware_state = HDA_STATE_PLAYING;
  hardware_position = 0u;
  return 0;
}
int hda_refill_fragment(uint32_t fragment, const int16_t *samples) {
  assert(fragment < 16u);
  memcpy(dma_samples + fragment * 2048u, samples, 4096u);
  return 0;
}
int ac97_init(void) { return -1; }
void ac97_stop(void) {}
void ac97_request_stop(void) {}
int ac97_get_status(struct ac97_runtime_status *s) { (void)s; return -1; }
int ac97_play_stereo_s16(const int16_t *s, size_t f) { (void)s; (void)f; return -1; }
int ac97_refill_fragment(uint32_t f, const int16_t *s) { (void)f; (void)s; return -1; }
int usb_audio_init(void) { return -1; }
const struct audio_output usb_audio_output = {0};

int vfs_stat_path(const char *path, struct vfs_stat *st) { (void)path; (void)st; return -1; }
struct file *vfs_open(const char *path, uint32_t flags) { (void)path; (void)flags; return NULL; }
int vfs_close(struct file *f) { (void)f; return -1; }
long vfs_read(struct file *f, void *buf, size_t sz) { (void)f; (void)buf; (void)sz; return -1; }

static void write32(uint8_t *p, uint32_t n) {
  p[0] = (uint8_t)n;
  p[1] = (uint8_t)(n >> 8);
  p[2] = (uint8_t)(n >> 16);
  p[3] = (uint8_t)(n >> 24);
}

static uint8_t *make_wav(uint32_t frames, int16_t sample, size_t *out_size) {
  size_t pcm_bytes = frames * 4u;
  uint8_t *wav = (uint8_t *)calloc(1u, pcm_bytes + 44u);
  assert(wav);
  memcpy(wav, "RIFF    WAVEfmt ", 16u);
  write32(wav + 4u, (uint32_t)(pcm_bytes + 36u));
  write32(wav + 16u, 16u);
  wav[20] = 1u;
  wav[22] = 2u;
  write32(wav + 24u, 48000u);
  write32(wav + 28u, 192000u);
  wav[32] = 4u;
  wav[34] = 16u;
  memcpy(wav + 36u, "data", 4u);
  write32(wav + 40u, (uint32_t)pcm_bytes);
  int16_t *samples = (int16_t *)(void *)(wav + 44u);
  for (uint32_t i = 0u; i < frames * 2u; ++i) samples[i] = sample;
  *out_size = pcm_bytes + 44u;
  return wav;
}

static void dma_step(void) {
  ++steps;
  hardware_position = ((steps - 1u) % 16u + 1u) * 4096u;
  hardware_clock += 512000u;
  if (audio_mock_timer_service) audio_mock_timer_service();
  audio_service_poll();
}

int main(void) {
  extern int audio_mock_worker_fail;
  audio_mock_worker_fail = 0;

  /* 1. Low-latency lead math. */
  assert(audio_ring_compute_lead_fragments(16u, 0u, 0u, 0) == 16u);
  assert(audio_ring_compute_lead_fragments(16u, 0u, 0u, 1) == 3u);
  assert(audio_ring_compute_lead_fragments(16u, 1u, 1u, 1) == 4u);

  audio_ring_telemetry_reset();
  assert(audio_service_start_worker() == 0);
  assert(audio_service_set_low_latency(1) == 0);
  assert(audio_service_set_global_volume(1000u) == 0);

  size_t a_size, b_size;
  uint8_t *a = make_wav(32768u, 4000, &a_size);
  uint8_t *b = make_wav(8192u, 2000, &b_size);

  assert(audio_service_play_wav_memory(1u, a, a_size) == 0);
  /* In low-latency mode without padding, lead is 3 fragments (~64 ms). */
  struct audio_ring_telemetry tel;
  assert(audio_service_get_telemetry(&tel) == 0);
  assert(tel.target_lead_fragments == 3u);

  /* Join B after 1 step -> B starts in fragment 4 (total 3+1=4 fragments). */
  dma_step();
  assert(audio_service_play_wav_memory(2u, b, b_size) == 0);
  /* Refill occurs when fragment 1 retires at step 2 -> frag 4 = 4000+2000 = 6000! */
  dma_step();
  assert(dma_samples[4u * 2048u] == 6000);

  /* Seqlock snapshot reads reflect immediate app/global volume updates. */
  struct audio_service_status st, app1;
  uint16_t left = 0u, right = 0u;
  assert(audio_service_get_status(&st) == 0 && st.playing);
  assert(audio_service_get_app_status(1u, &app1) == 0 && app1.playing);
  assert(audio_service_set_app_volume(2u, 500u) == 0);
  dma_step();
  dma_step();
  dma_step();
  assert(audio_service_get_app_levels(2u, &left, &right) == 0);
  assert(left == 1000u && right == 1000u);

  /* Telemetry tracks refills and underrun on injected poll gap. */
  assert(audio_service_get_telemetry(&tel) == 0);
  assert(tel.total_fragments_refilled > 0u);
  hardware_clock += 7000000u; /* > 250 ms gap */
  dma_step();
  assert(audio_service_get_telemetry(&tel) == 0);
  assert(tel.underrun_events >= 1u);

  audio_ring_note_irq_skip();
  assert(audio_service_get_telemetry(&tel) == 0);
  assert(tel.irq_gate_skips >= 1u);

  audio_service_stop();
  free(a);
  free(b);
  puts("[ok] test_audio_low_latency");
  return 0;
}

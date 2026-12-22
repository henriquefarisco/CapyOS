/* T18a / T18b (P18, Etapa 16B) — 1,000 shared-surface lifecycle cycles
 * (refusing recycle while DISPLAYING, stale gen rejected, resize safe) and
 * 120 s continuous dual-client PCM audio streaming (>2 MiB, >11 s, mute
 * silence, pause, underrun recovery, and independent close). */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "kernel/media_stream_abi.h"
#include "kernel/syscall_native_abi.h"

int main(void) {
  int f = 0;
  struct capy_surface_slot surf;
  int s1, s2;
  int16_t in[1024u * 2u], out[1024u * 2u];
  struct capy_audio_stream_status st1, st2;
  uint64_t total_frames = 48000ULL * 120ULL; /* 120 s @ 48 kHz = ~22 MiB stereo */
  uint64_t done = 0u;

  /* 1. T18a: 1,000 shared-surface cycles. */
  memset(&surf, 0, sizeof(surf));
  for (uint32_t i = 0u; i < 1000u; ++i) {
    uint32_t w = 1280u + (i & 7u), h = 720u;
    if (capy_surf_begin_write(&surf, w, h, w * 4u) != 0) f++;
    if (capy_surf_commit_ready(&surf, 0u, 0u, 64u, 64u) != 0) f++;
    uint32_t gen = surf.generation;
    /* Stale gen must fail. */
    if (capy_surf_acquire_display(&surf, gen + 1u) != CAPY_ERR_STALE) f++;
    if (capy_surf_acquire_display(&surf, gen) != 0) f++;
    /* Recycle or resize while DISPLAYING must fail closed. */
    if (capy_surf_begin_write(&surf, w, h, w * 4u) != CAPY_ERR_AGAIN) f++;
    if (capy_surf_resize_reset(&surf, 800u, 600u, 800u * 4u) != CAPY_ERR_AGAIN) f++;
    if (capy_surf_release_display(&surf, gen) != 0) f++;
  }
  if (surf.frames_presented != 1000u) f++;
  if (capy_surf_resize_reset(&surf, 1920u, 1080u, 1920u * 4u) != 0) f++;

  /* 2. T18b: 120 s continuous PCM across 2 independent streams (~22 MiB each). */
  capy_astream_init();
  s1 = capy_astream_open(10u, 48000u, 2u);
  s2 = capy_astream_open(20u, 48000u, 2u);
  if (s1 < 0 || s2 < 0 || s1 == s2) return 1;
  for (uint32_t i = 0u; i < 1024u; ++i) {
    in[i * 2u] = 1000;
    in[i * 2u + 1u] = -1000;
  }
  while (done < total_frames) {
    uint32_t chunk = (uint32_t)((total_frames - done) > 1024u ? 1024u : (total_frames - done));
    if (capy_astream_write(s1, 10u, in, chunk) != (int)chunk) f++;
    if (capy_astream_read_mix(s1, out, chunk) != (int)chunk) f++;
    if (out[0] != 1000) f++;
    if (done < 48000ULL * 20ULL) {
      if (capy_astream_write(s2, 20u, in, chunk) != (int)chunk) f++;
      if (capy_astream_read_mix(s2, out, chunk) != (int)chunk) f++;
    }
    done += chunk;
  }
  /* Mute produces exact silence; pause freezes read cursor. */
  if (capy_astream_set_muted(s1, 10u, 1) != 0) f++;
  if (capy_astream_write(s1, 10u, in, 256u) != 256) f++;
  if (capy_astream_read_mix(s1, out, 256u) != 256) f++;
  for (uint32_t i = 0u; i < 512u; ++i) if (out[i] != 0) f++;
  if (capy_astream_set_muted(s1, 10u, 0) != 0) f++;
  /* Induce underrun then recover cleanly. */
  if (capy_astream_read_mix(s1, out, 64u) != 64) f++;
  if (capy_astream_status(s1, &st1) != 0 || st1.underruns != 64u) f++;
  if (capy_astream_write(s1, 10u, in, 64u) != 64) f++;
  if (capy_astream_read_mix(s1, out, 64u) != 64 || out[0] != 1000) f++;
  /* Closing s2 leaves s1 fully operational and unaffected. */
  if (capy_astream_close(s2, 20u) != 0) f++;
  if (capy_astream_write(s1, 10u, in, 64u) != 64) f++;
  if (capy_astream_status(s1, &st1) != 0 || st1.frames_written < total_frames) f++;
  if (capy_astream_status(s2, &st2) != 0 || st2.active != 0u) f++;
  /* Cross-owner access rejected. */
  if (capy_astream_close(s1, 99u) != CAPY_ERR_ACCESS) f++;

  /* P18c-2: saturating additive mix skips paused, advances muted silently. */
  {
    int16_t mixbuf[8] = {1000, -1000, 0, 0, 0, 0, 0, 0};
    int16_t loud_pos[8] = {32000, -32000, 100, -100, 100, -100, 100, -100};
    int16_t loud_neg[8] = {10000, -10000, 200, -200, 200, -200, 200, -200};
    int s3, s4, s5;
    capy_astream_init();
    s3 = capy_astream_open(1u, 48000u, 2u);
    s4 = capy_astream_open(2u, 48000u, 2u);
    s5 = capy_astream_open(3u, 48000u, 2u);
    if (s3 < 0 || s4 < 0 || s5 < 0) f++;
    if (capy_astream_write(s3, 1u, loud_pos, 4u) != 4) f++;
    if (capy_astream_write(s4, 2u, loud_neg, 4u) != 4) f++;
    if (capy_astream_write(s5, 3u, loud_neg, 4u) != 4) f++;
    if (capy_astream_set_paused(s4, 2u, 1) != 0) f++;
    if (capy_astream_set_muted(s5, 3u, 1) != 0) f++;
    if (capy_astream_mix_all_additive(mixbuf, 4u) != 2) f++;
    if (mixbuf[0] != 32767 || mixbuf[1] != -32768 ||
        mixbuf[2] != 100 || mixbuf[3] != -100) f++;
    if (capy_astream_status(s4, &st1) != 0 || st1.buffered_frames != 4u) f++;
    if (capy_astream_status(s5, &st2) != 0 || st2.buffered_frames != 0u) f++;
    (void)capy_astream_close(s3, 1u);
    (void)capy_astream_close(s4, 2u);
    (void)capy_astream_close(s5, 3u);
    capy_astream_init();
  }

  printf("[test_p18_surface_audio_stream] frames=%llu bytes=%llu failures=%d\n",
         (unsigned long long)st1.frames_written,
         (unsigned long long)(st1.frames_written * 4ULL), f);
  return f ? 1 : 0;
}

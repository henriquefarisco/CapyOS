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
  /* Cross-PID status query must fail closed without populating out. */
  {
    struct capy_audio_stream_status guard;
    memset(&guard, 0xA5, sizeof(guard));
    if (capy_astream_status_owned(s1, 99u, &guard) != CAPY_ERR_ACCESS) f++;
    for (size_t i = 0u; i < sizeof(guard); ++i) {
      if (((const uint8_t *)&guard)[i] != 0xA5u) { f++; break; }
    }
    /* Inactive stream (s2 was closed) must also fail closed. */
    if (capy_astream_status_owned(s2, 20u, &guard) != CAPY_ERR_ACCESS) f++;
    /* Invalid args rejected first. */
    if (capy_astream_status_owned(-1, 10u, &guard) != CAPY_ERR_INVAL) f++;
    if (capy_astream_status_owned(s1, 10u, NULL) != CAPY_ERR_INVAL) f++;
    if (capy_astream_status_owned(s1, 0u, &guard) != CAPY_ERR_INVAL) f++;
    /* Owner succeeds. */
    if (capy_astream_status_owned(s1, 10u, &guard) != 0 ||
        guard.active != 1u || guard.frames_written < total_frames) f++;
  }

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

  /* P18b-c: Tier 0/1 slot reservation, Tier 2/3 caps, resampling & owner cleanup. */
  {
    int t2[4], t3[2], extra, t0[2];
    int16_t mono_in[240];
    int16_t res_out[480 * 2];
    capy_astream_init();
    for (int i = 0; i < 4; ++i) {
      t2[i] = capy_astream_open_for_tier(200u, 20u, 2u, 48000u, 2u);
      if (t2[i] < 0) f++;
    }
    /* Tier 2 container capped at 4. */
    if (capy_astream_open_for_tier(200u, 20u, 2u, 48000u, 2u) != CAPY_ERR_NOMEM) f++;
    /* Tier 3 capped at 2. */
    t3[0] = capy_astream_open_for_tier(300u, 30u, 3u, 48000u, 2u);
    t3[1] = capy_astream_open_for_tier(300u, 30u, 3u, 48000u, 2u);
    if (t3[0] < 0 || t3[1] < 0) f++;
    if (capy_astream_open_for_tier(300u, 30u, 3u, 48000u, 2u) != CAPY_ERR_NOMEM) f++;
    /* 6 of 8 used by T2/T3: another T2 MUST be refused, leaving 2 for T0/1. */
    extra = capy_astream_open_for_tier(201u, 21u, 2u, 48000u, 2u);
    if (extra != CAPY_ERR_NOMEM) f++;
    t0[0] = capy_astream_open_for_tier(1u, 1u, 0u, 48000u, 2u);
    t0[1] = capy_astream_open_for_tier(2u, 2u, 1u, 24000u, 1u);
    if (t0[0] < 0 || t0[1] < 0) f++;
    if (capy_astream_active_count() != 8u) f++;
    /* 24 kHz mono resamples 2:1 into 48 kHz stereo (240 in -> ~480 out frames). */
    for (int i = 0; i < 240; ++i) mono_in[i] = 777;
    if (capy_astream_write(t0[1], 2u, mono_in, 240u) != 240) f++;
    if (!capy_astream_has_buffered()) f++;
    if (capy_astream_status(t0[1], &st1) != 0 || st1.buffered_frames != 480u) f++;
    if (capy_astream_read_mix(t0[1], res_out, 480u) != 480 ||
        res_out[0] != 777 || res_out[959] != 777) f++;
    /* Owner exit cleanup closes all owned streams cleanly. */
    audio_stream_on_process_exit(200u);
    audio_stream_on_process_exit(300u);
    if (capy_astream_active_count() != 2u) f++;
    (void)capy_astream_close_owner(1u);
    (void)capy_astream_close_owner(2u);
    if (capy_astream_active_count() != 0u) f++;
    capy_astream_init();
  }

  printf("[test_p18_surface_audio_stream] frames=%llu bytes=%llu failures=%d\n",
         (unsigned long long)st1.frames_written,
         (unsigned long long)(st1.frames_written * 4ULL), f);
  return f ? 1 : 0;
}

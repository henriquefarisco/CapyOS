/* P18a/P18b (Etapa 16B): shared surface state machine + per-client continuous
 * PCM audio stream ring (C11 freestanding, no host libc, no 2 MiB clip cap). */
#include "kernel/media_stream_abi.h"

#include "kernel/syscall_native_abi.h"

#include <stddef.h>
#include <stdint.h>

int capy_surf_begin_write(struct capy_surface_slot *s, uint32_t w, uint32_t h,
                          uint32_t stride) {
  if (!s || w == 0u || h == 0u || stride < w * 4u) return CAPY_ERR_INVAL;
  if (s->state != CAPY_SURF_FREE) return CAPY_ERR_AGAIN;
  s->width = w;
  s->height = h;
  s->stride = stride;
  s->state = CAPY_SURF_WRITING;
  return 0;
}

int capy_surf_commit_ready(struct capy_surface_slot *s,
                           uint32_t dx, uint32_t dy, uint32_t dw, uint32_t dh) {
  if (!s) return CAPY_ERR_INVAL;
  if (s->state != CAPY_SURF_WRITING) return CAPY_ERR_AGAIN;
  if (dx > s->width || dy > s->height || dw > (s->width - dx) ||
      dh > (s->height - dy)) {
    return CAPY_ERR_BADSIZE;
  }
  s->damage_x = dx;
  s->damage_y = dy;
  s->damage_w = dw;
  s->damage_h = dh;
  s->generation++;
  if (s->generation == 0u) s->generation = 1u;
  s->state = CAPY_SURF_READY;
  return 0;
}

int capy_surf_acquire_display(struct capy_surface_slot *s, uint32_t expected_gen) {
  if (!s) return CAPY_ERR_INVAL;
  if (s->state != CAPY_SURF_READY) return CAPY_ERR_AGAIN;
  if (s->generation != expected_gen) return CAPY_ERR_STALE;
  s->state = CAPY_SURF_DISPLAYING;
  return 0;
}

int capy_surf_release_display(struct capy_surface_slot *s, uint32_t expected_gen) {
  if (!s) return CAPY_ERR_INVAL;
  if (s->state != CAPY_SURF_DISPLAYING) return CAPY_ERR_AGAIN;
  if (s->generation != expected_gen) return CAPY_ERR_STALE;
  s->frames_presented++;
  s->state = CAPY_SURF_FREE;
  return 0;
}

int capy_surf_resize_reset(struct capy_surface_slot *s, uint32_t w, uint32_t h,
                           uint32_t stride) {
  if (!s || w == 0u || h == 0u || stride < w * 4u) return CAPY_ERR_INVAL;
  if (s->state == CAPY_SURF_DISPLAYING) return CAPY_ERR_AGAIN;
  s->width = w;
  s->height = h;
  s->stride = stride;
  s->damage_x = 0u;
  s->damage_y = 0u;
  s->damage_w = w;
  s->damage_h = h;
  s->generation++;
  if (s->generation == 0u) s->generation = 1u;
  s->state = CAPY_SURF_FREE;
  return 0;
}

_Static_assert((CAPY_AUDIO_STREAM_RING_FRAMES &
                (CAPY_AUDIO_STREAM_RING_FRAMES - 1u)) == 0u,
               "audio stream ring size must be power of two");

#define AS_RING_MASK (CAPY_AUDIO_STREAM_RING_FRAMES - 1u)
#define AS_OUTPUT_RATE 48000u

struct astream_slot {
  uint8_t active;
  uint8_t paused;
  uint8_t muted;
  uint8_t channels;
  uint32_t owner_pid;
  uint32_t container_id;
  uint32_t qos_tier;
  uint32_t sample_rate;
  uint32_t phase_q16;
  uint32_t step_q16;
  uint32_t read_pos;  /* monotonic frame counter (consumer-owned) */
  uint32_t write_pos; /* monotonic frame counter (producer-owned) */
  uint64_t frames_written;
  uint64_t frames_read;
  uint64_t underruns;
  uint64_t overruns;
  int16_t ring[CAPY_AUDIO_STREAM_RING_FRAMES * 2u];
};

static struct astream_slot g_astreams[CAPY_AUDIO_STREAM_MAX_CLIENTS];
static uint32_t g_active_astreams;

static inline uint32_t as_buffered_acquire(const struct astream_slot *a) {
  uint32_t w = __atomic_load_n(&a->write_pos, __ATOMIC_ACQUIRE);
  uint32_t r = __atomic_load_n(&a->read_pos, __ATOMIC_ACQUIRE);
  return (uint32_t)(w - r);
}

void capy_astream_init(void) {
  for (size_t i = 0u; i < CAPY_AUDIO_STREAM_MAX_CLIENTS; ++i) {
    struct astream_slot *a = &g_astreams[i];
    a->active = 0u;
    a->paused = 0u;
    a->muted = 0u;
    a->channels = 0u;
    a->owner_pid = 0u;
    a->container_id = 0u;
    a->qos_tier = 0u;
    a->sample_rate = 0u;
    a->phase_q16 = 0u;
    a->step_q16 = 65536u;
    __atomic_store_n(&a->read_pos, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&a->write_pos, 0u, __ATOMIC_RELAXED);
    a->frames_written = 0u;
    a->frames_read = 0u;
    a->underruns = 0u;
    a->overruns = 0u;
  }
  __atomic_store_n(&g_active_astreams, 0u, __ATOMIC_RELEASE);
}

int capy_astream_open_for_tier(uint32_t owner_pid, uint32_t container_id,
                               uint32_t qos_tier, uint32_t sample_rate,
                               uint32_t channels) {
  uint32_t tier23_used = 0u;
  uint32_t same_owner_used = 0u;
  if (owner_pid == 0u || sample_rate < 8000u || sample_rate > 96000u ||
      (channels != 1u && channels != 2u)) {
    return CAPY_ERR_INVAL;
  }
  for (size_t i = 0u; i < CAPY_AUDIO_STREAM_MAX_CLIENTS; ++i) {
    if (!__atomic_load_n(&g_astreams[i].active, __ATOMIC_ACQUIRE)) continue;
    if (g_astreams[i].qos_tier >= 2u) tier23_used++;
    if ((container_id != 0u && g_astreams[i].container_id == container_id) ||
        (container_id == 0u && g_astreams[i].owner_pid == owner_pid)) {
      same_owner_used++;
    }
  }
  /* Reserve slots strictly for Tier 0/1 core/desktop audio. */
  if (qos_tier >= 2u) {
    uint32_t max_t23 = CAPY_AUDIO_STREAM_MAX_CLIENTS -
                       CAPY_AUDIO_STREAM_TIER01_RESERVE;
    uint32_t per_cap = (qos_tier >= 3u) ? CAPY_AUDIO_STREAM_MAX_TIER3_PROC
                                        : CAPY_AUDIO_STREAM_MAX_TIER2_PROC;
    if (tier23_used >= max_t23 || same_owner_used >= per_cap) {
      return CAPY_ERR_NOMEM;
    }
  }
  for (size_t i = 0u; i < CAPY_AUDIO_STREAM_MAX_CLIENTS; ++i) {
    if (!__atomic_load_n(&g_astreams[i].active, __ATOMIC_ACQUIRE)) {
      struct astream_slot *a = &g_astreams[i];
      a->paused = 0u;
      a->muted = 0u;
      a->channels = (uint8_t)channels;
      a->owner_pid = owner_pid;
      a->container_id = container_id;
      a->qos_tier = qos_tier;
      a->sample_rate = sample_rate;
      a->phase_q16 = 0u;
      a->step_q16 = (sample_rate == AS_OUTPUT_RATE)
                        ? 65536u
                        : (uint32_t)(((uint64_t)sample_rate << 16) / AS_OUTPUT_RATE);
      if (a->step_q16 == 0u) a->step_q16 = 1u;
      __atomic_store_n(&a->read_pos, 0u, __ATOMIC_RELAXED);
      __atomic_store_n(&a->write_pos, 0u, __ATOMIC_RELAXED);
      a->frames_written = 0u;
      a->frames_read = 0u;
      a->underruns = 0u;
      a->overruns = 0u;
      __atomic_store_n(&a->active, 1u, __ATOMIC_RELEASE);
      __atomic_fetch_add(&g_active_astreams, 1u, __ATOMIC_RELEASE);
      return (int)i;
    }
  }
  return CAPY_ERR_NOMEM;
}

int capy_astream_open(uint32_t owner_pid, uint32_t sample_rate,
                      uint32_t channels) {
  return capy_astream_open_for_tier(owner_pid, 0u, 0u, sample_rate, channels);
}

static struct astream_slot *as_get_owned(int id, uint32_t owner_pid) {
  if (id < 0 || (size_t)id >= CAPY_AUDIO_STREAM_MAX_CLIENTS) return NULL;
  if (!__atomic_load_n(&g_astreams[id].active, __ATOMIC_ACQUIRE) ||
      g_astreams[id].owner_pid != owner_pid) {
    return NULL;
  }
  return &g_astreams[id];
}

int capy_astream_write(int stream_id, uint32_t owner_pid,
                       const int16_t *pcm, uint32_t frames) {
  struct astream_slot *a = as_get_owned(stream_id, owner_pid);
  uint32_t written_in = 0u;
  uint32_t wpos;
  if (!a || (frames > 0u && !pcm)) return CAPY_ERR_INVAL;
  wpos = __atomic_load_n(&a->write_pos, __ATOMIC_RELAXED);
  if (a->sample_rate == AS_OUTPUT_RATE) {
    while (written_in < frames) {
      uint32_t rpos = __atomic_load_n(&a->read_pos, __ATOMIC_ACQUIRE);
      if ((uint32_t)(wpos - rpos) >= CAPY_AUDIO_STREAM_RING_FRAMES) {
        a->overruns++;
        break;
      }
      uint32_t idx = (wpos & AS_RING_MASK) * 2u;
      if (a->channels == 1u) {
        int16_t s = pcm[written_in];
        a->ring[idx] = s;
        a->ring[idx + 1u] = s;
      } else {
        a->ring[idx] = pcm[written_in * 2u];
        a->ring[idx + 1u] = pcm[written_in * 2u + 1u];
      }
      wpos++;
      __atomic_store_n(&a->write_pos, wpos, __ATOMIC_RELEASE);
      a->frames_written++;
      written_in++;
    }
    return (int)written_in;
  }
  /* Integer 16.16 fixed-point resampling into 48 kHz ring (zero float/SSE). */
  while (written_in < frames) {
    uint32_t rpos = __atomic_load_n(&a->read_pos, __ATOMIC_ACQUIRE);
    if ((uint32_t)(wpos - rpos) >= CAPY_AUDIO_STREAM_RING_FRAMES) {
      a->overruns++;
      break;
    }
    uint32_t idx = (wpos & AS_RING_MASK) * 2u;
    if (a->channels == 1u) {
      int16_t s = pcm[written_in];
      a->ring[idx] = s;
      a->ring[idx + 1u] = s;
    } else {
      a->ring[idx] = pcm[written_in * 2u];
      a->ring[idx + 1u] = pcm[written_in * 2u + 1u];
    }
    wpos++;
    __atomic_store_n(&a->write_pos, wpos, __ATOMIC_RELEASE);
    a->frames_written++;
    a->phase_q16 += a->step_q16;
    while (a->phase_q16 >= 65536u && written_in < frames) {
      a->phase_q16 -= 65536u;
      written_in++;
    }
  }
  return (int)written_in;
}

int capy_astream_read_mix(int stream_id, int16_t *out_pcm, uint32_t frames) {
  struct astream_slot *a;
  uint32_t i, rpos;
  if (stream_id < 0 || (size_t)stream_id >= CAPY_AUDIO_STREAM_MAX_CLIENTS ||
      !out_pcm || !__atomic_load_n(&g_astreams[stream_id].active, __ATOMIC_ACQUIRE)) {
    return CAPY_ERR_INVAL;
  }
  a = &g_astreams[stream_id];
  rpos = __atomic_load_n(&a->read_pos, __ATOMIC_RELAXED);
  for (i = 0u; i < frames; ++i) {
    if (__atomic_load_n(&a->paused, __ATOMIC_ACQUIRE)) {
      out_pcm[i * 2u] = 0;
      out_pcm[i * 2u + 1u] = 0;
      continue;
    }
    uint32_t wpos = __atomic_load_n(&a->write_pos, __ATOMIC_ACQUIRE);
    if (wpos == rpos) {
      a->underruns++;
      out_pcm[i * 2u] = 0;
      out_pcm[i * 2u + 1u] = 0;
      continue;
    }
    uint32_t idx = (rpos & AS_RING_MASK) * 2u;
    if (__atomic_load_n(&a->muted, __ATOMIC_ACQUIRE)) {
      out_pcm[i * 2u] = 0;
      out_pcm[i * 2u + 1u] = 0;
    } else {
      out_pcm[i * 2u] = a->ring[idx];
      out_pcm[i * 2u + 1u] = a->ring[idx + 1u];
    }
    rpos++;
    __atomic_store_n(&a->read_pos, rpos, __ATOMIC_RELEASE);
    a->frames_read++;
  }
  return (int)frames;
}

int capy_astream_set_paused(int stream_id, uint32_t owner_pid, int paused) {
  struct astream_slot *a = as_get_owned(stream_id, owner_pid);
  if (!a) return CAPY_ERR_ACCESS;
  __atomic_store_n(&a->paused, paused ? 1u : 0u, __ATOMIC_RELEASE);
  return 0;
}

int capy_astream_set_muted(int stream_id, uint32_t owner_pid, int muted) {
  struct astream_slot *a = as_get_owned(stream_id, owner_pid);
  if (!a) return CAPY_ERR_ACCESS;
  __atomic_store_n(&a->muted, muted ? 1u : 0u, __ATOMIC_RELEASE);
  return 0;
}

int capy_astream_flush(int stream_id, uint32_t owner_pid) {
  struct astream_slot *a = as_get_owned(stream_id, owner_pid);
  uint32_t wpos;
  if (!a) return CAPY_ERR_ACCESS;
  wpos = __atomic_load_n(&a->write_pos, __ATOMIC_ACQUIRE);
  __atomic_store_n(&a->read_pos, wpos, __ATOMIC_RELEASE);
  a->phase_q16 = 0u;
  return 0;
}

int capy_astream_close(int stream_id, uint32_t owner_pid) {
  struct astream_slot *a = as_get_owned(stream_id, owner_pid);
  if (!a) return CAPY_ERR_ACCESS;
  __atomic_store_n(&a->active, 0u, __ATOMIC_RELEASE);
  a->owner_pid = 0u;
  a->container_id = 0u;
  a->qos_tier = 0u;
  __atomic_store_n(&a->read_pos, 0u, __ATOMIC_RELAXED);
  __atomic_store_n(&a->write_pos, 0u, __ATOMIC_RELAXED);
  if (__atomic_load_n(&g_active_astreams, __ATOMIC_ACQUIRE) > 0u) {
    __atomic_fetch_sub(&g_active_astreams, 1u, __ATOMIC_RELEASE);
  }
  return 0;
}

uint32_t capy_astream_close_owner(uint32_t owner_pid) {
  uint32_t closed = 0u;
  if (owner_pid == 0u) return 0u;
  for (size_t i = 0u; i < CAPY_AUDIO_STREAM_MAX_CLIENTS; ++i) {
    if (__atomic_load_n(&g_astreams[i].active, __ATOMIC_ACQUIRE) &&
        g_astreams[i].owner_pid == owner_pid) {
      if (capy_astream_close((int)i, owner_pid) == 0) closed++;
    }
  }
  return closed;
}

void audio_stream_on_process_exit(uint32_t pid) {
  (void)capy_astream_close_owner(pid);
}

uint32_t capy_astream_active_count(void) {
  return __atomic_load_n(&g_active_astreams, __ATOMIC_ACQUIRE);
}

int capy_astream_has_buffered(void) {
  if (__atomic_load_n(&g_active_astreams, __ATOMIC_ACQUIRE) == 0u) return 0;
  for (size_t i = 0u; i < CAPY_AUDIO_STREAM_MAX_CLIENTS; ++i) {
    const struct astream_slot *a = &g_astreams[i];
    if (__atomic_load_n(&a->active, __ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&a->paused, __ATOMIC_ACQUIRE) &&
        as_buffered_acquire(a) > 0u) {
      return 1;
    }
  }
  return 0;
}

int capy_astream_status(int stream_id, struct capy_audio_stream_status *out) {
  struct astream_slot *a;
  if (stream_id < 0 || (size_t)stream_id >= CAPY_AUDIO_STREAM_MAX_CLIENTS || !out) {
    return CAPY_ERR_INVAL;
  }
  a = &g_astreams[stream_id];
  out->frames_written = a->frames_written;
  out->frames_read = a->frames_read;
  out->underruns = a->underruns;
  out->overruns = a->overruns;
  out->buffered_frames = as_buffered_acquire(a);
  out->sample_rate = a->sample_rate;
  out->paused = __atomic_load_n(&a->paused, __ATOMIC_ACQUIRE);
  out->muted = __atomic_load_n(&a->muted, __ATOMIC_ACQUIRE);
  out->active = __atomic_load_n(&a->active, __ATOMIC_ACQUIRE);
  out->pad = 0u;
  return 0;
}

int capy_astream_status_owned(int stream_id, uint32_t owner_pid,
                              struct capy_audio_stream_status *out) {
  struct astream_slot *a;
  if (stream_id < 0 || (size_t)stream_id >= CAPY_AUDIO_STREAM_MAX_CLIENTS ||
      !out || owner_pid == 0u) {
    return CAPY_ERR_INVAL;
  }
  a = &g_astreams[stream_id];
  if (!__atomic_load_n(&a->active, __ATOMIC_ACQUIRE) ||
      a->owner_pid != owner_pid) {
    return CAPY_ERR_ACCESS;
  }
  out->frames_written = a->frames_written;
  out->frames_read = a->frames_read;
  out->underruns = a->underruns;
  out->overruns = a->overruns;
  out->buffered_frames = as_buffered_acquire(a);
  out->sample_rate = a->sample_rate;
  out->paused = __atomic_load_n(&a->paused, __ATOMIC_ACQUIRE);
  out->muted = __atomic_load_n(&a->muted, __ATOMIC_ACQUIRE);
  out->active = 1u;
  out->pad = 0u;
  return 0;
}

int capy_astream_mix_all_additive(int16_t *output, uint32_t frames) {
  int mixed = 0;
  uint32_t id, i;
  if (!output || frames == 0u ||
      __atomic_load_n(&g_active_astreams, __ATOMIC_ACQUIRE) == 0u) return 0;
  for (id = 0u; id < CAPY_AUDIO_STREAM_MAX_CLIENTS; ++id) {
    struct astream_slot *a = &g_astreams[id];
    uint32_t rpos;
    if (!__atomic_load_n(&a->active, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&a->paused, __ATOMIC_ACQUIRE) ||
        as_buffered_acquire(a) == 0u) {
      continue;
    }
    rpos = __atomic_load_n(&a->read_pos, __ATOMIC_RELAXED);
    mixed++;
    for (i = 0u; i < frames; ++i) {
      uint32_t wpos = __atomic_load_n(&a->write_pos, __ATOMIC_ACQUIRE);
      if (wpos == rpos) {
        a->underruns++;
        break;
      }
      if (!__atomic_load_n(&a->muted, __ATOMIC_ACQUIRE)) {
        uint32_t ridx = (rpos & AS_RING_MASK) * 2u;
        uint32_t oidx = i * 2u;
        int32_t l = (int32_t)output[oidx] + (int32_t)a->ring[ridx];
        int32_t r = (int32_t)output[oidx + 1u] + (int32_t)a->ring[ridx + 1u];
        if (l > 32767) l = 32767;
        else if (l < -32768) l = -32768;
        if (r > 32767) r = 32767;
        else if (r < -32768) r = -32768;
        output[oidx] = (int16_t)l;
        output[oidx + 1u] = (int16_t)r;
      }
      rpos++;
      __atomic_store_n(&a->read_pos, rpos, __ATOMIC_RELEASE);
      a->frames_read++;
    }
  }
  return mixed;
}

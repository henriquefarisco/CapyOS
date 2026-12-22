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

struct astream_slot {
  uint8_t active;
  uint8_t paused;
  uint8_t muted;
  uint8_t channels;
  uint32_t owner_pid;
  uint32_t sample_rate;
  uint32_t read_pos;
  uint32_t write_pos;
  uint32_t count;
  uint64_t frames_written;
  uint64_t frames_read;
  uint64_t underruns;
  uint64_t overruns;
  int16_t ring[CAPY_AUDIO_STREAM_RING_FRAMES * 2u];
};

static struct astream_slot g_astreams[CAPY_AUDIO_STREAM_MAX_CLIENTS];
static uint32_t g_active_astreams;

void capy_astream_init(void) {
  for (size_t i = 0u; i < CAPY_AUDIO_STREAM_MAX_CLIENTS; ++i) {
    struct astream_slot *a = &g_astreams[i];
    a->active = 0u;
    a->paused = 0u;
    a->muted = 0u;
    a->channels = 0u;
    a->owner_pid = 0u;
    a->sample_rate = 0u;
    a->read_pos = 0u;
    a->write_pos = 0u;
    a->count = 0u;
    a->frames_written = 0u;
    a->frames_read = 0u;
    a->underruns = 0u;
    a->overruns = 0u;
  }
  __atomic_store_n(&g_active_astreams, 0u, __ATOMIC_RELEASE);
}

int capy_astream_open(uint32_t owner_pid, uint32_t sample_rate,
                      uint32_t channels) {
  if (owner_pid == 0u || sample_rate < 8000u || sample_rate > 96000u ||
      (channels != 1u && channels != 2u)) {
    return CAPY_ERR_INVAL;
  }
  for (size_t i = 0u; i < CAPY_AUDIO_STREAM_MAX_CLIENTS; ++i) {
    if (!g_astreams[i].active) {
      struct astream_slot *a = &g_astreams[i];
      a->active = 1u;
      a->paused = 0u;
      a->muted = 0u;
      a->channels = (uint8_t)channels;
      a->owner_pid = owner_pid;
      a->sample_rate = sample_rate;
      a->read_pos = 0u;
      a->write_pos = 0u;
      a->count = 0u;
      a->frames_written = 0u;
      a->frames_read = 0u;
      a->underruns = 0u;
      a->overruns = 0u;
      __atomic_fetch_add(&g_active_astreams, 1u, __ATOMIC_RELEASE);
      return (int)i;
    }
  }
  return CAPY_ERR_NOMEM;
}

static struct astream_slot *as_get_owned(int id, uint32_t owner_pid) {
  if (id < 0 || (size_t)id >= CAPY_AUDIO_STREAM_MAX_CLIENTS) return NULL;
  if (!g_astreams[id].active || g_astreams[id].owner_pid != owner_pid) return NULL;
  return &g_astreams[id];
}

int capy_astream_write(int stream_id, uint32_t owner_pid,
                       const int16_t *pcm, uint32_t frames) {
  struct astream_slot *a = as_get_owned(stream_id, owner_pid);
  uint32_t written = 0u;
  if (!a || (frames > 0u && !pcm)) return CAPY_ERR_INVAL;
  while (written < frames) {
    if (a->count >= CAPY_AUDIO_STREAM_RING_FRAMES) {
      a->overruns++;
      break;
    }
    uint32_t idx = a->write_pos * 2u;
    if (a->channels == 1u) {
      int16_t s = pcm[written];
      a->ring[idx] = s;
      a->ring[idx + 1u] = s;
    } else {
      a->ring[idx] = pcm[written * 2u];
      a->ring[idx + 1u] = pcm[written * 2u + 1u];
    }
    a->write_pos = (a->write_pos + 1u) % CAPY_AUDIO_STREAM_RING_FRAMES;
    a->count++;
    a->frames_written++;
    written++;
  }
  return (int)written;
}

int capy_astream_read_mix(int stream_id, int16_t *out_pcm, uint32_t frames) {
  struct astream_slot *a;
  uint32_t i;
  if (stream_id < 0 || (size_t)stream_id >= CAPY_AUDIO_STREAM_MAX_CLIENTS ||
      !out_pcm || !g_astreams[stream_id].active) {
    return CAPY_ERR_INVAL;
  }
  a = &g_astreams[stream_id];
  for (i = 0u; i < frames; ++i) {
    if (a->paused) {
      out_pcm[i * 2u] = 0;
      out_pcm[i * 2u + 1u] = 0;
      continue;
    }
    if (a->count == 0u) {
      a->underruns++;
      out_pcm[i * 2u] = 0;
      out_pcm[i * 2u + 1u] = 0;
      continue;
    }
    uint32_t idx = a->read_pos * 2u;
    if (a->muted) {
      out_pcm[i * 2u] = 0;
      out_pcm[i * 2u + 1u] = 0;
    } else {
      out_pcm[i * 2u] = a->ring[idx];
      out_pcm[i * 2u + 1u] = a->ring[idx + 1u];
    }
    a->read_pos = (a->read_pos + 1u) % CAPY_AUDIO_STREAM_RING_FRAMES;
    a->count--;
    a->frames_read++;
  }
  return (int)frames;
}

int capy_astream_set_paused(int stream_id, uint32_t owner_pid, int paused) {
  struct astream_slot *a = as_get_owned(stream_id, owner_pid);
  if (!a) return CAPY_ERR_ACCESS;
  a->paused = paused ? 1u : 0u;
  return 0;
}

int capy_astream_set_muted(int stream_id, uint32_t owner_pid, int muted) {
  struct astream_slot *a = as_get_owned(stream_id, owner_pid);
  if (!a) return CAPY_ERR_ACCESS;
  a->muted = muted ? 1u : 0u;
  return 0;
}

int capy_astream_flush(int stream_id, uint32_t owner_pid) {
  struct astream_slot *a = as_get_owned(stream_id, owner_pid);
  if (!a) return CAPY_ERR_ACCESS;
  a->read_pos = 0u;
  a->write_pos = 0u;
  a->count = 0u;
  return 0;
}

int capy_astream_close(int stream_id, uint32_t owner_pid) {
  struct astream_slot *a = as_get_owned(stream_id, owner_pid);
  if (!a) return CAPY_ERR_ACCESS;
  a->active = 0u;
  a->owner_pid = 0u;
  a->count = 0u;
  if (__atomic_load_n(&g_active_astreams, __ATOMIC_ACQUIRE) > 0u) {
    __atomic_fetch_sub(&g_active_astreams, 1u, __ATOMIC_RELEASE);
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
  out->buffered_frames = a->count;
  out->sample_rate = a->sample_rate;
  out->paused = a->paused;
  out->muted = a->muted;
  out->active = a->active;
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
    if (!a->active || a->paused || a->count == 0u) continue;
    mixed++;
    for (i = 0u; i < frames; ++i) {
      if (a->count == 0u) {
        a->underruns++;
        break;
      }
      if (!a->muted) {
        uint32_t ridx = a->read_pos * 2u;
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
      a->read_pos = (a->read_pos + 1u) % CAPY_AUDIO_STREAM_RING_FRAMES;
      a->count--;
      a->frames_read++;
    }
  }
  return mixed;
}

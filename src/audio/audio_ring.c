#include "audio/audio_ring.h"

static struct audio_ring_snapshot g_snapshot;
static struct audio_ring_telemetry g_telemetry;

uint32_t audio_ring_compute_lead_fragments(uint32_t ring_fragments,
                                           uint32_t startup_pad_frags,
                                           uint32_t drain_pad_frags,
                                           int low_latency_mode) {
    if (ring_fragments == 0u) return 1u;
    if (!low_latency_mode) return ring_fragments;

    uint32_t target = (startup_pad_frags > 0u || drain_pad_frags > 0u) ? 4u : 3u;
    uint32_t floor_frags = startup_pad_frags + 1u;
    if (floor_frags < 3u) floor_frags = 3u;
    if (target < floor_frags) target = floor_frags;
    if (target > ring_fragments) target = ring_fragments;
    return target;
}

void audio_ring_snapshot_reset(void) {
    __atomic_store_n(&g_snapshot.ready, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_snapshot.seq, 0u, __ATOMIC_RELEASE);
    g_snapshot.slot_count = 0u;
}

void audio_ring_snapshot_publish(const struct audio_service_status *global_status,
                                 const struct audio_ring_app_slot *slots,
                                 uint32_t slot_count) {
    if (!global_status) return;
    if (slot_count > AUDIO_SERVICE_MAX_SOURCES) {
        slot_count = AUDIO_SERVICE_MAX_SOURCES;
    }
    uint32_t seq = __atomic_load_n(&g_snapshot.seq, __ATOMIC_RELAXED);
    __atomic_store_n(&g_snapshot.seq, seq + 1u, __ATOMIC_RELEASE);
    g_snapshot.global_status = *global_status;
    g_snapshot.slot_count = slot_count;
    for (uint32_t i = 0u; i < slot_count; ++i) {
        g_snapshot.slots[i] = slots[i];
    }
    g_snapshot.ready = 1;
    __atomic_store_n(&g_snapshot.seq, seq + 2u, __ATOMIC_RELEASE);
}

int audio_ring_snapshot_ready(void) {
    return __atomic_load_n(&g_snapshot.ready, __ATOMIC_ACQUIRE);
}

static int snapshot_copy(struct audio_ring_snapshot *out) {
    for (uint32_t tries = 0u; tries < 64u; ++tries) {
        uint32_t s1 = __atomic_load_n(&g_snapshot.seq, __ATOMIC_ACQUIRE);
        if ((s1 & 1u) != 0u) continue;
        struct audio_ring_snapshot copy = g_snapshot;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint32_t s2 = __atomic_load_n(&g_snapshot.seq, __ATOMIC_RELAXED);
        if (s1 == s2 && copy.ready) {
            *out = copy;
            return 1;
        }
    }
    return 0;
}

int audio_ring_snapshot_read_status(struct audio_service_status *out) {
    struct audio_ring_snapshot snap;
    if (!out || !snapshot_copy(&snap)) return -1;
    *out = snap.global_status;
    return 0;
}

int audio_ring_snapshot_read_app_status(uint32_t app_id,
                                        struct audio_service_status *out) {
    struct audio_ring_snapshot snap;
    if (!out || !app_id || !snapshot_copy(&snap)) return -1;
    for (uint32_t i = 0u; i < snap.slot_count; ++i) {
        if (snap.slots[i].app_id == app_id) {
            *out = snap.slots[i].status;
            return 0;
        }
    }
    *out = snap.global_status;
    out->active_app_id = app_id;
    out->playing = 0;
    out->completed = 0;
    out->source_frames = 0;
    out->played_frames = 0;
    out->playback_id = 0;
    return 0;
}

int audio_ring_snapshot_read_app_levels(uint32_t app_id,
                                        uint16_t *left,
                                        uint16_t *right) {
    struct audio_ring_snapshot snap;
    if (!app_id || !left || !right || !snapshot_copy(&snap)) return -1;
    *left = 0u;
    *right = 0u;
    for (uint32_t i = 0u; i < snap.slot_count; ++i) {
        if (snap.slots[i].app_id == app_id) {
            *left = snap.slots[i].left;
            *right = snap.slots[i].right;
            return 0;
        }
    }
    return 0;
}

void audio_ring_telemetry_reset(void) {
    __builtin_memset(&g_telemetry, 0, sizeof(g_telemetry));
}

void audio_ring_note_refill(uint32_t fragments,
                            uint64_t mixer_underruns,
                            uint32_t lead_fragments) {
    __atomic_fetch_add(&g_telemetry.total_fragments_refilled, fragments,
                       __ATOMIC_RELAXED);
    if (mixer_underruns > 0u) {
        __atomic_fetch_add(&g_telemetry.mixer_underrun_frames, mixer_underruns,
                           __ATOMIC_RELAXED);
    }
    __atomic_store_n(&g_telemetry.target_lead_fragments, lead_fragments,
                     __ATOMIC_RELAXED);
}

void audio_ring_note_underrun(void) {
    __atomic_fetch_add(&g_telemetry.underrun_events, 1u, __ATOMIC_RELAXED);
}

void audio_ring_note_poll_gap(uint32_t gap_ticks) {
    uint32_t prev = __atomic_load_n(&g_telemetry.max_poll_gap_ticks,
                                    __ATOMIC_RELAXED);
    if (gap_ticks > prev) {
        __atomic_store_n(&g_telemetry.max_poll_gap_ticks, gap_ticks,
                         __ATOMIC_RELAXED);
    }
}

void audio_ring_note_irq_skip(void) {
    __atomic_fetch_add(&g_telemetry.irq_gate_skips, 1u, __ATOMIC_RELAXED);
}

void audio_ring_get_telemetry(struct audio_ring_telemetry *out) {
    if (!out) return;
    out->total_fragments_refilled =
        __atomic_load_n(&g_telemetry.total_fragments_refilled, __ATOMIC_RELAXED);
    out->underrun_events =
        __atomic_load_n(&g_telemetry.underrun_events, __ATOMIC_RELAXED);
    out->mixer_underrun_frames =
        __atomic_load_n(&g_telemetry.mixer_underrun_frames, __ATOMIC_RELAXED);
    out->irq_gate_skips =
        __atomic_load_n(&g_telemetry.irq_gate_skips, __ATOMIC_RELAXED);
    out->max_poll_gap_ticks =
        __atomic_load_n(&g_telemetry.max_poll_gap_ticks, __ATOMIC_RELAXED);
    out->target_lead_fragments =
        __atomic_load_n(&g_telemetry.target_lead_fragments, __ATOMIC_RELAXED);
}

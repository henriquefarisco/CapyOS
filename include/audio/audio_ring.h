#ifndef CAPYOS_AUDIO_RING_H
#define CAPYOS_AUDIO_RING_H

#include "audio/audio_service.h"

#include <stdint.h>

struct audio_ring_app_slot {
    uint32_t app_id;
    struct audio_service_status status;
    uint16_t left;
    uint16_t right;
};

struct audio_ring_snapshot {
    uint32_t seq;
    int ready;
    struct audio_service_status global_status;
    uint32_t slot_count;
    struct audio_ring_app_slot slots[AUDIO_SERVICE_MAX_SOURCES];
};

uint32_t audio_ring_compute_lead_fragments(uint32_t ring_fragments,
                                           uint32_t startup_pad_frags,
                                           uint32_t drain_pad_frags,
                                           int low_latency_mode);

void audio_ring_snapshot_reset(void);
void audio_ring_snapshot_publish(const struct audio_service_status *global_status,
                                 const struct audio_ring_app_slot *slots,
                                 uint32_t slot_count);
int audio_ring_snapshot_ready(void);
int audio_ring_snapshot_read_status(struct audio_service_status *out);
int audio_ring_snapshot_read_app_status(uint32_t app_id,
                                        struct audio_service_status *out);
int audio_ring_snapshot_read_app_levels(uint32_t app_id,
                                        uint16_t *left,
                                        uint16_t *right);

void audio_ring_telemetry_reset(void);
void audio_ring_note_refill(uint32_t fragments,
                            uint64_t mixer_underruns,
                            uint32_t lead_fragments);
void audio_ring_note_underrun(void);
void audio_ring_note_poll_gap(uint32_t gap_ticks);
void audio_ring_note_irq_skip(void);
void audio_ring_get_telemetry(struct audio_ring_telemetry *out);

#endif /* CAPYOS_AUDIO_RING_H */

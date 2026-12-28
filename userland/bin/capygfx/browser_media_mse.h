/*
 * userland/bin/capygfx/browser_media_mse.h
 *
 * P19b-2 (Etapa 16B): Media Source Extensions (MSE) MediaSource/SourceBuffer
 * lifecycle (`sourceopen`, `appendBuffer`, `updating`, `updateend`, `remove`,
 * `abort`, `endOfStream`, `revokeObjectURL`) and adaptive 2-quality switcher.
 * Pure freestanding C11; enforces honest codec gating via
 * `browser_media_is_type_supported()`.
 */
#ifndef CAPYOS_CAPYGFX_BROWSER_MEDIA_MSE_H
#define CAPYOS_CAPYGFX_BROWSER_MEDIA_MSE_H

#include <stddef.h>
#include <stdint.h>

#define MSE_MAX_SOURCES      4u
#define MSE_MAX_BUFFERS      2u  /* video + audio per MediaSource */
#define MSE_EVENT_QUEUE_MAX  32u
#define MSE_MIME_MAX         96u
#define MSE_URL_MAX          64u
#define MSE_BUF_DEFAULT_CAP  (4u * 1024u * 1024u)

enum mse_ready_state {
  MSE_STATE_CLOSED = 0,
  MSE_STATE_OPEN   = 1,
  MSE_STATE_ENDED  = 2
};

enum mse_event_kind {
  MSE_EV_NONE = 0,
  MSE_EV_SOURCEOPEN,
  MSE_EV_UPDATESTART,
  MSE_EV_UPDATE,
  MSE_EV_UPDATEEND,
  MSE_EV_ABORT,
  MSE_EV_SOURCEENDED,
  MSE_EV_QUALITY_SWITCH,
  MSE_EV_REVOKED,
  MSE_EV_ERROR
};

struct mse_event {
  enum mse_event_kind kind;
  uint32_t source_id;
  int sb_index;
  int quality; /* 0 = low, 1 = high for MSE_EV_QUALITY_SWITCH */
  int err_code;
};

struct mse_source_buffer {
  uint8_t used;
  uint8_t updating;
  uint8_t aborted;
  uint8_t is_audio;
  char mime[MSE_MIME_MAX];
  uint8_t *bytes;
  size_t len;
  size_t cap;
  double duration_sec;
  double buffered_start_s;
  double buffered_end_s;
  uint64_t append_count;
  uint64_t remove_count;
};

struct mse_abr_quality {
  uint32_t width;
  uint32_t height;
  uint32_t bitrate_kbps;
};

struct mse_abr_state {
  struct mse_abr_quality levels[2]; /* 0 = low, 1 = high */
  int active_level;
  uint32_t switch_count;
  uint32_t high_hold_ticks;
  uint32_t low_hold_ticks;
};

struct mse_media_source {
  uint8_t used;
  uint8_t revoked;
  uint32_t source_id;
  enum mse_ready_state ready_state;
  char blob_url[MSE_URL_MAX];
  struct mse_source_buffer buffers[MSE_MAX_BUFFERS];
  size_t buffer_count;
  struct mse_abr_state abr;
  struct mse_event events[MSE_EVENT_QUEUE_MAX];
  size_t ev_head;
  size_t ev_tail;
  size_t ev_count;
};

void mse_registry_init(void);
/* Create a MediaSource, assign unique blob:capy-mse/<id>, emit sourceopen. */
int mse_source_create(uint32_t *out_source_id, char *out_url, size_t url_cap);
/* Open MediaSource (explicit transition closed -> open if reopened). */
struct mse_media_source *mse_source_lookup(uint32_t source_id);
struct mse_media_source *mse_source_lookup_url(const char *blob_url);
/* Add audio or video SourceBuffer gated by browser_media_is_type_supported(). */
int mse_source_add_buffer(uint32_t source_id, const char *mime, size_t buf_cap,
                          int *out_sb_index);
/* Begin/complete appendBuffer lifecycle (updating -> update -> updateend). */
int mse_sb_append_buffer(uint32_t source_id, int sb_index,
                         const uint8_t *data, size_t len, double seg_dur_s);
/* Remove buffered range [start_s, end_s) and evict stale bytes proportionally. */
int mse_sb_remove(uint32_t source_id, int sb_index,
                  double start_s, double end_s);
/* Abort active/queued update and emit abort + updateend. */
int mse_sb_abort(uint32_t source_id, int sb_index);
/* Finalize stream (`open` -> `ended`), emitting sourceended. */
int mse_source_end_of_stream(uint32_t source_id);
/* Revoke blob URL and detach/release SourceBuffer memory immediately. */
int mse_source_revoke_url(const char *blob_url);
/* Read queued lifecycle event (FIFO). Returns 1 if dequeued, 0 if empty. */
int mse_source_pop_event(uint32_t source_id, struct mse_event *out_ev);
/* Configure 2 adaptive quality renditions (low=0, high=1) and evaluate switch. */
int mse_abr_configure(uint32_t source_id,
                      struct mse_abr_quality low,
                      struct mse_abr_quality high);
int mse_abr_update(uint32_t source_id, double buffered_ahead_s,
                   uint32_t measured_kbps, uint32_t drop_pct);
/* Provider compatible with browser_media_set_mse_provider(). */
int mse_provider_lookup(const char *blob_url, const uint8_t **out_bytes,
                        size_t *out_len, char *mime_out, size_t mime_cap);

#endif /* CAPYOS_CAPYGFX_BROWSER_MEDIA_MSE_H */

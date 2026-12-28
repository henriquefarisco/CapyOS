/*
 * userland/bin/capygfx/browser_media_mse.c
 *
 * P19b-2 (Etapa 16B): MSE MediaSource/SourceBuffer lifecycle & 2-quality ABR.
 */
#include "browser_media_mse.h"
#include "browser_media.h"

#if defined(__STDC_HOSTED__) && (__STDC_HOSTED__ == 1)
#include <stdlib.h>
#define MSE_HOST_BUILD 1
#else
#include <capylibc/capylibc.h>
#define MSE_HOST_BUILD 0
#endif

static struct mse_media_source g_mse_sources[MSE_MAX_SOURCES];
static uint32_t g_mse_next_id = 1u;

static void mse_copy(char *dst, size_t cap, const char *src) {
  size_t i = 0u;
  if (!dst || cap == 0u) return;
  if (!src) { dst[0] = '\0'; return; }
  while (src[i] && i + 1u < cap) { dst[i] = src[i]; i++; }
  dst[i] = '\0';
}

static int mse_eq(const char *a, const char *b) {
  size_t i = 0u;
  if (!a || !b) return 0;
  while (a[i] && b[i]) {
    if (a[i] != b[i]) return 0;
    i++;
  }
  return a[i] == b[i];
}

static int mse_prefix_ci(const char *s, const char *pfx) {
  size_t i = 0u;
  if (!s || !pfx) return 0;
  while (pfx[i]) {
    char a = s[i];
    char b = pfx[i];
    if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
    if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
    if (a != b) return 0;
    i++;
  }
  return 1;
}

static void *mse_alloc(size_t bytes) {
  if (bytes == 0u) return NULL;
#if MSE_HOST_BUILD
  return calloc(1u, bytes);
#else
  void *p = capy_mmap(NULL, bytes, CAPY_PROT_READ | CAPY_PROT_WRITE, 0u);
  return (p && p != (void *)-1) ? p : NULL;
#endif
}

static void mse_free(void *ptr, size_t bytes) {
  if (!ptr) return;
#if MSE_HOST_BUILD
  (void)bytes;
  free(ptr);
#else
  (void)capy_munmap(ptr, bytes);
#endif
}

static void mse_emit(struct mse_media_source *ms, enum mse_event_kind kind,
                     int sb_index, int quality, int err_code) {
  struct mse_event *ev;
  if (!ms) return;
  if (ms->ev_count >= MSE_EVENT_QUEUE_MAX) {
    ms->ev_head = (ms->ev_head + 1u) % MSE_EVENT_QUEUE_MAX;
    ms->ev_count--;
  }
  ev = &ms->events[ms->ev_tail];
  ev->kind = kind;
  ev->source_id = ms->source_id;
  ev->sb_index = sb_index;
  ev->quality = quality;
  ev->err_code = err_code;
  ms->ev_tail = (ms->ev_tail + 1u) % MSE_EVENT_QUEUE_MAX;
  ms->ev_count++;
}

static void mse_fmt_url(uint32_t id, char *out, size_t cap) {
  static const char pfx[] = "blob:capy-mse/";
  char digits[16];
  int n = 0;
  size_t pos = 0u, i = 0u;
  while (pfx[i] && pos + 1u < cap) out[pos++] = pfx[i++];
  if (id == 0u) digits[n++] = '0';
  else while (id > 0u && n < 15) {
    digits[n++] = (char)('0' + (id % 10u));
    id /= 10u;
  }
  while (n > 0 && pos + 1u < cap) out[pos++] = digits[--n];
  if (cap > 0u) out[pos] = '\0';
}

static void mse_free_source_buffers(struct mse_media_source *ms) {
  size_t i;
  for (i = 0u; i < MSE_MAX_BUFFERS; ++i) {
    if (ms->buffers[i].bytes) {
      mse_free(ms->buffers[i].bytes, ms->buffers[i].cap);
      ms->buffers[i].bytes = NULL;
    }
    ms->buffers[i].cap = 0u;
    ms->buffers[i].len = 0u;
    ms->buffers[i].used = 0u;
    ms->buffers[i].updating = 0u;
  }
  ms->buffer_count = 0u;
}

void mse_registry_init(void) {
  size_t i;
  for (i = 0u; i < MSE_MAX_SOURCES; ++i) {
    mse_free_source_buffers(&g_mse_sources[i]);
    g_mse_sources[i].used = 0u;
    g_mse_sources[i].revoked = 0u;
    g_mse_sources[i].source_id = 0u;
    g_mse_sources[i].ready_state = MSE_STATE_CLOSED;
    g_mse_sources[i].blob_url[0] = '\0';
    g_mse_sources[i].ev_head = 0u;
    g_mse_sources[i].ev_tail = 0u;
    g_mse_sources[i].ev_count = 0u;
  }
  g_mse_next_id = 1u;
}

struct mse_media_source *mse_source_lookup(uint32_t source_id) {
  size_t i;
  if (source_id == 0u) return NULL;
  for (i = 0u; i < MSE_MAX_SOURCES; ++i) {
    if (g_mse_sources[i].used && g_mse_sources[i].source_id == source_id)
      return &g_mse_sources[i];
  }
  return NULL;
}

struct mse_media_source *mse_source_lookup_url(const char *blob_url) {
  size_t i;
  if (!blob_url || !blob_url[0]) return NULL;
  for (i = 0u; i < MSE_MAX_SOURCES; ++i) {
    if (g_mse_sources[i].used && !g_mse_sources[i].revoked &&
        mse_eq(g_mse_sources[i].blob_url, blob_url))
      return &g_mse_sources[i];
  }
  return NULL;
}

int mse_source_create(uint32_t *out_source_id, char *out_url, size_t url_cap) {
  size_t i;
  for (i = 0u; i < MSE_MAX_SOURCES; ++i) {
    if (!g_mse_sources[i].used) {
      struct mse_media_source *ms = &g_mse_sources[i];
      ms->used = 1u;
      ms->revoked = 0u;
      ms->source_id = g_mse_next_id++;
      if (g_mse_next_id == 0u) g_mse_next_id = 1u;
      ms->ready_state = MSE_STATE_OPEN;
      ms->buffer_count = 0u;
      ms->ev_head = 0u;
      ms->ev_tail = 0u;
      ms->ev_count = 0u;
      ms->abr.levels[0].width = 320u;
      ms->abr.levels[0].height = 180u;
      ms->abr.levels[0].bitrate_kbps = 300u;
      ms->abr.levels[1].width = 640u;
      ms->abr.levels[1].height = 360u;
      ms->abr.levels[1].bitrate_kbps = 900u;
      ms->abr.active_level = 0;
      ms->abr.switch_count = 0u;
      ms->abr.high_hold_ticks = 0u;
      ms->abr.low_hold_ticks = 0u;
      mse_fmt_url(ms->source_id, ms->blob_url, sizeof(ms->blob_url));
      mse_emit(ms, MSE_EV_SOURCEOPEN, -1, 0, 0);
      if (out_source_id) *out_source_id = ms->source_id;
      if (out_url && url_cap > 0u) mse_copy(out_url, url_cap, ms->blob_url);
      return 0;
    }
  }
  return -1;
}

int mse_source_add_buffer(uint32_t source_id, const char *mime, size_t buf_cap,
                          int *out_sb_index) {
  struct mse_media_source *ms = mse_source_lookup(source_id);
  struct mse_source_buffer *sb;
  size_t idx;
  if (!ms || ms->revoked || ms->ready_state != MSE_STATE_OPEN || !mime)
    return -1;
  if (!browser_media_is_type_supported(mime)) {
    mse_emit(ms, MSE_EV_ERROR, -1, 0, -2);
    return -2; /* unsupported codec/profile rejected honestly */
  }
  if (ms->buffer_count >= MSE_MAX_BUFFERS) return -3;
  if (buf_cap == 0u) buf_cap = MSE_BUF_DEFAULT_CAP;
  idx = ms->buffer_count;
  sb = &ms->buffers[idx];
  sb->bytes = (uint8_t *)mse_alloc(buf_cap);
  if (!sb->bytes) return -4;
  sb->used = 1u;
  sb->updating = 0u;
  sb->aborted = 0u;
  sb->is_audio = mse_prefix_ci(mime, "audio/") ? 1u : 0u;
  mse_copy(sb->mime, sizeof(sb->mime), mime);
  sb->cap = buf_cap;
  sb->len = 0u;
  sb->duration_sec = 0.0;
  sb->buffered_start_s = 0.0;
  sb->buffered_end_s = 0.0;
  sb->append_count = 0u;
  sb->remove_count = 0u;
  ms->buffer_count++;
  if (out_sb_index) *out_sb_index = (int)idx;
  return 0;
}

int mse_sb_append_buffer(uint32_t source_id, int sb_index,
                         const uint8_t *data, size_t len, double seg_dur_s) {
  struct mse_media_source *ms = mse_source_lookup(source_id);
  struct mse_source_buffer *sb;
  size_t i;
  if (!ms || ms->revoked || sb_index < 0 ||
      (size_t)sb_index >= ms->buffer_count || !data || len == 0u)
    return -1;
  if (ms->ready_state == MSE_STATE_CLOSED) return -1;
  sb = &ms->buffers[sb_index];
  if (!sb->used || sb->updating) return -2;
  /* Reopen ended source on subsequent append (MSE §2.4.4). */
  if (ms->ready_state == MSE_STATE_ENDED) {
    ms->ready_state = MSE_STATE_OPEN;
    mse_emit(ms, MSE_EV_SOURCEOPEN, sb_index, 0, 0);
  }
  sb->updating = 1u;
  sb->aborted = 0u;
  mse_emit(ms, MSE_EV_UPDATESTART, sb_index, 0, 0);
  if (len > sb->cap - sb->len) {
    sb->updating = 0u;
    mse_emit(ms, MSE_EV_ERROR, sb_index, 0, -3);
    mse_emit(ms, MSE_EV_UPDATEEND, sb_index, 0, -3);
    return -3; /* quota exceeded — never silently truncate */
  }
  for (i = 0u; i < len; ++i) sb->bytes[sb->len + i] = data[i];
  sb->len += len;
  if (seg_dur_s > 0.0) {
    sb->buffered_end_s += seg_dur_s;
    if (sb->buffered_end_s > sb->duration_sec)
      sb->duration_sec = sb->buffered_end_s;
  }
  sb->append_count++;
  sb->updating = 0u;
  mse_emit(ms, MSE_EV_UPDATE, sb_index, 0, 0);
  mse_emit(ms, MSE_EV_UPDATEEND, sb_index, 0, 0);
  return 0;
}

int mse_sb_remove(uint32_t source_id, int sb_index,
                  double start_s, double end_s) {
  struct mse_media_source *ms = mse_source_lookup(source_id);
  struct mse_source_buffer *sb;
  if (!ms || ms->revoked || sb_index < 0 ||
      (size_t)sb_index >= ms->buffer_count || end_s <= start_s || start_s < 0.0)
    return -1;
  sb = &ms->buffers[sb_index];
  if (!sb->used || sb->updating) return -2;
  sb->updating = 1u;
  mse_emit(ms, MSE_EV_UPDATESTART, sb_index, 0, 0);
  if (start_s <= sb->buffered_start_s && end_s >= sb->buffered_end_s) {
    sb->len = 0u;
    sb->buffered_start_s = 0.0;
    sb->buffered_end_s = 0.0;
  } else if (start_s <= sb->buffered_start_s && sb->buffered_end_s > sb->buffered_start_s) {
    double span = sb->buffered_end_s - sb->buffered_start_s;
    double drop_frac = (end_s - sb->buffered_start_s) / span;
    size_t drop_bytes = (size_t)((double)sb->len * drop_frac);
    size_t i;
    if (drop_bytes > sb->len) drop_bytes = sb->len;
    for (i = drop_bytes; i < sb->len; ++i)
      sb->bytes[i - drop_bytes] = sb->bytes[i];
    sb->len -= drop_bytes;
    sb->buffered_start_s = end_s;
  } else if (end_s >= sb->buffered_end_s && sb->buffered_end_s > sb->buffered_start_s) {
    double span = sb->buffered_end_s - sb->buffered_start_s;
    double keep_frac = (start_s - sb->buffered_start_s) / span;
    size_t keep_bytes = (size_t)((double)sb->len * keep_frac);
    if (keep_bytes < sb->len) sb->len = keep_bytes;
    sb->buffered_end_s = start_s;
  }
  sb->remove_count++;
  sb->updating = 0u;
  mse_emit(ms, MSE_EV_UPDATE, sb_index, 0, 0);
  mse_emit(ms, MSE_EV_UPDATEEND, sb_index, 0, 0);
  return 0;
}

int mse_sb_abort(uint32_t source_id, int sb_index) {
  struct mse_media_source *ms = mse_source_lookup(source_id);
  struct mse_source_buffer *sb;
  if (!ms || ms->revoked || sb_index < 0 ||
      (size_t)sb_index >= ms->buffer_count)
    return -1;
  sb = &ms->buffers[sb_index];
  if (!sb->used) return -1;
  sb->updating = 0u;
  sb->aborted = 1u;
  mse_emit(ms, MSE_EV_ABORT, sb_index, 0, 0);
  mse_emit(ms, MSE_EV_UPDATEEND, sb_index, 0, 0);
  return 0;
}

int mse_source_end_of_stream(uint32_t source_id) {
  struct mse_media_source *ms = mse_source_lookup(source_id);
  if (!ms || ms->revoked || ms->ready_state != MSE_STATE_OPEN) return -1;
  ms->ready_state = MSE_STATE_ENDED;
  mse_emit(ms, MSE_EV_SOURCEENDED, -1, 0, 0);
  return 0;
}

int mse_source_revoke_url(const char *blob_url) {
  struct mse_media_source *ms = mse_source_lookup_url(blob_url);
  if (!ms) return -1;
  ms->revoked = 1u;
  ms->ready_state = MSE_STATE_CLOSED;
  mse_free_source_buffers(ms);
  mse_emit(ms, MSE_EV_REVOKED, -1, 0, 0);
  return 0;
}

int mse_source_pop_event(uint32_t source_id, struct mse_event *out_ev) {
  struct mse_media_source *ms = mse_source_lookup(source_id);
  if (!ms || !out_ev || ms->ev_count == 0u) return 0;
  *out_ev = ms->events[ms->ev_head];
  ms->ev_head = (ms->ev_head + 1u) % MSE_EVENT_QUEUE_MAX;
  ms->ev_count--;
  return 1;
}

int mse_abr_configure(uint32_t source_id,
                      struct mse_abr_quality low,
                      struct mse_abr_quality high) {
  struct mse_media_source *ms = mse_source_lookup(source_id);
  if (!ms || low.bitrate_kbps == 0u || high.bitrate_kbps < low.bitrate_kbps)
    return -1;
  ms->abr.levels[0] = low;
  ms->abr.levels[1] = high;
  return 0;
}

int mse_abr_update(uint32_t source_id, double buffered_ahead_s,
                   uint32_t measured_kbps, uint32_t drop_pct) {
  struct mse_media_source *ms = mse_source_lookup(source_id);
  struct mse_abr_state *a;
  int want;
  if (!ms || ms->revoked) return -1;
  a = &ms->abr;
  want = a->active_level;
  if (a->active_level == 0) {
    /* Upgrade only with comfortable headroom and low frame drops. */
    if (buffered_ahead_s >= 4.0 &&
        measured_kbps >= (a->levels[1].bitrate_kbps * 12u) / 10u &&
        drop_pct <= 2u) {
      a->high_hold_ticks++;
      if (a->high_hold_ticks >= 2u) {
        want = 1;
        a->high_hold_ticks = 0u;
      }
    } else {
      a->high_hold_ticks = 0u;
    }
  } else {
    /* Downgrade promptly on low buffer, low throughput, or heavy drops. */
    if (buffered_ahead_s < 1.5 ||
        measured_kbps < a->levels[1].bitrate_kbps ||
        drop_pct >= 10u) {
      want = 0;
      a->low_hold_ticks = 0u;
    }
  }
  if (want != a->active_level) {
    a->active_level = want;
    a->switch_count++;
    mse_emit(ms, MSE_EV_QUALITY_SWITCH, -1, want, 0);
  }
  return a->active_level;
}

int mse_provider_lookup(const char *blob_url, const uint8_t **out_bytes,
                        size_t *out_len, char *mime_out, size_t mime_cap) {
  struct mse_media_source *ms = mse_source_lookup_url(blob_url);
  size_t i;
  if (!ms || ms->revoked || !out_bytes || !out_len) return 0;
  /* Prefer the primary video SourceBuffer; fallback to first non-empty track. */
  for (i = 0u; i < ms->buffer_count; ++i) {
    if (ms->buffers[i].used && !ms->buffers[i].is_audio &&
        ms->buffers[i].bytes && ms->buffers[i].len > 0u) {
      *out_bytes = ms->buffers[i].bytes;
      *out_len = ms->buffers[i].len;
      if (mime_out && mime_cap > 0u)
        mse_copy(mime_out, mime_cap, ms->buffers[i].mime);
      return 1;
    }
  }
  for (i = 0u; i < ms->buffer_count; ++i) {
    if (ms->buffers[i].used && ms->buffers[i].bytes && ms->buffers[i].len > 0u) {
      *out_bytes = ms->buffers[i].bytes;
      *out_len = ms->buffers[i].len;
      if (mime_out && mime_cap > 0u)
        mse_copy(mime_out, mime_cap, ms->buffers[i].mime);
      return 1;
    }
  }
  return 0;
}

/*
 * userland/bin/capybrowse/browser_video.h — CapyOS-side video decode adapter
 * over CapyCodecs `capy-codec-video` v1 (Etapa 12+ rich web media).
 *
 * Probing, one-shot decoding, and persistent streaming playback (MP4/H.264
 * Baseline/Main CABAC, MP4/MJPEG, Annex-B H.264, WebM/EBML, Y4M, AVI-MJPEG,
 * MJPEG, animated GIF) into ARGB32 frames. Uses a lazy 16 MiB capy_mmap
 * coalescing free-list on ring-3 (zero .bss bloat) and malloc/free on host.
 */
#ifndef CAPYOS_BROWSER_VIDEO_H
#define CAPYOS_BROWSER_VIDEO_H

#include <stddef.h>
#include <stdint.h>

struct capyos_video_info {
  uint32_t format; /* enum capy_video_format */
  uint32_t width;
  uint32_t height;
  uint32_t frame_count;
  uint32_t fps_num;
  uint32_t fps_den;
};

struct capyos_video_frame {
  uint32_t width;
  uint32_t height;
  uint32_t frame_index;
  uint32_t frame_count;
  uint32_t delay_ms;
  const uint32_t *pixels; /* ARGB32; owned by adapter/session until next call. */
};

struct capyos_video_session;

/* Human-readable short ASCII codec/container name ("MP4-H264", "WEBM", etc.). */
const char *capyos_video_format_name(uint32_t format);

/* Probe container/stream metadata without allocating output pixel buffers.
 * Returns 0 on success (out filled), or -1 on invalid/corrupt/oversized input. */
int capyos_video_probe(const uint8_t *bytes, size_t len,
                       struct capyos_video_info *out);

/* Decode one frame (`frame_index`) to ARGB32. Returns 0 on success, or -1
 * fail-closed on unsupported/corrupt streams or arena exhaustion. */
int capyos_video_decode_frame(const uint8_t *bytes, size_t len,
                              uint32_t frame_index,
                              struct capyos_video_frame *out);

/* Persistent streaming playback session (avoids O(N^2) GOP re-decode).
 * Caller must keep `bytes` alive until capyos_video_session_close(). */
int capyos_video_session_open(const uint8_t *bytes, size_t len,
                              struct capyos_video_info *out_info,
                              struct capyos_video_session **out_session);
int capyos_video_session_next_frame(struct capyos_video_session *session,
                                    struct capyos_video_frame *out_frame);
int capyos_video_session_seek(struct capyos_video_session *session,
                              uint32_t target_frame);
void capyos_video_session_close(struct capyos_video_session *session);

#endif /* CAPYOS_BROWSER_VIDEO_H */

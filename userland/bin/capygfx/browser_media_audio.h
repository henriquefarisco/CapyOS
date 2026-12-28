/*
 * userland/bin/capygfx/browser_media_audio.h — Guarded FLAC & WebM A_VORBIS
 * capability advertising and S16_LE RIFF/WAVE bridge into the continuous PCM
 * ring buffer (browser_media_stream.c).
 */
#ifndef CAPYOS_CAPYGFX_BROWSER_MEDIA_AUDIO_H
#define CAPYOS_CAPYGFX_BROWSER_MEDIA_AUDIO_H

#include <stddef.h>
#include <stdint.h>

/* Returns extra audio bitmask (CAPY_VIDEO_EXT_AUDIO_*) for linked decoders. */
uint32_t browser_media_extra_audio_mask(void);

/* Honest canPlayType() for audio/flac, audio/x-flac, audio/webm and explicit
 * "" for unverified opus/mp3. Returns NULL if caller should delegate. */
const char *browser_media_audio_can_play_type(const char *mime);

/* Returns 1 if Content-Type is an audio container handled by this module. */
int browser_media_audio_is_ct(const char *ct);

/* Sniffs FLAC ("fLaC") or WebM/Matroska EBML (1A 45 DF A3) and decodes to a
 * 44-byte RIFF/WAVE S16_LE buffer capped at wav_cap.
 * Returns: 1 = decoded WAV ready, 0 = disabled/unrecognized magic, -1 = error. */
int browser_media_audio_decode_to_wav(const uint8_t *src, size_t src_len,
                                      uint8_t *wav_out, size_t wav_cap,
                                      size_t *out_wav_len);

#endif /* CAPYOS_CAPYGFX_BROWSER_MEDIA_AUDIO_H */

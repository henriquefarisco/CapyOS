/*
 * userland/bin/capygfx/browser_media_audio.c — Guarded RFC 9639 FLAC and
 * decoupled WebM/Matroska A_VORBIS capability reporting & RIFF/WAVE S16_LE
 * decode bridge for Navegador Capy (userland-only, zero kernel impact).
 */
#include "browser_media_audio.h"

#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
#include "capy_video.h"
#endif
#ifdef CAPYOS_HAVE_CAPYCODECS_FLAC
#include "flac_decode.h"
#endif
#ifdef CAPYOS_HAVE_CAPYCODECS_WEBM_VORBIS
#include "webm_vorbis.h"
#endif

#if defined(__STDC_HOSTED__) && (__STDC_HOSTED__ == 1)
#define BMA_HOST_BUILD 1
#include <stdlib.h>
#include <string.h>
#else
#define BMA_HOST_BUILD 0
#include <capylibc/capylibc.h>
#endif

#define BMA_MAX_INPUT_BYTES  (8u * 1024u * 1024u)
#define BMA_MAX_OUTPUT_BYTES (16u * 1024u * 1024u)
#define BMA_MAX_FRAMES       (48000u * 120u)
#define BMA_MAX_SAMPLE_RATE  96000u

static char bma_lower(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static const char *bma_skip_ws(const char *s) {
  while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
  return s;
}

static size_t bma_tok_len(const char *s, char stop1, char stop2) {
  size_t n = 0u;
  while (s[n] != '\0' && s[n] != stop1 && s[n] != stop2) n++;
  while (n > 0u && (s[n - 1u] == ' ' || s[n - 1u] == '\t' || s[n - 1u] == '"'))
    n--;
  return n;
}

static int bma_ieq_n(const char *a, size_t alen, const char *lit) {
  size_t i = 0u;
  while (lit[i] != '\0') {
    if (i >= alen || bma_lower(a[i]) != bma_lower(lit[i])) return 0;
    i++;
  }
  return i == alen;
}

static int bma_ipfx_n(const char *a, size_t alen, const char *lit) {
  size_t i = 0u;
  while (lit[i] != '\0') {
    if (i >= alen || bma_lower(a[i]) != bma_lower(lit[i])) return 0;
    i++;
  }
  return 1;
}

static const char *bma_find_codecs_param(const char *semi) {
  const char *q;
  if (!semi || *semi != ';') return NULL;
  q = bma_skip_ws(semi + 1u);
  while (*q != '\0') {
    size_t rem = 0u;
    while (q[rem] != '\0' && q[rem] != ';') rem++;
    if (bma_ipfx_n(q, rem, "codecs")) {
      const char *eq = bma_skip_ws(q + 6u);
      if (*eq == '=') {
        eq = bma_skip_ws(eq + 1u);
        if (*eq == '"') eq++;
        return eq;
      }
    }
    q += rem;
    if (*q == ';') q = bma_skip_ws(q + 1u);
  }
  return NULL;
}

static int bma_all_codecs_match(const char *cptr, const char *c1, const char *c2) {
  int count = 0;
  const char *p = cptr;
  while (*p != '\0' && *p != '"' && *p != ';') {
    size_t clen, semi;
    p = bma_skip_ws(p);
    if (*p == '"' || *p == ';' || *p == '\0') break;
    clen = bma_tok_len(p, ',', '"');
    semi = bma_tok_len(p, ';', ',');
    if (semi < clen) clen = semi;
    if (clen == 0u) return 0;
    if (!bma_ieq_n(p, clen, c1) && (!c2 || !bma_ieq_n(p, clen, c2))) return 0;
    count++;
    while (*p != '\0' && *p != ',' && *p != '"' && *p != ';') p++;
    if (*p == ',') p++;
  }
  return count > 0;
}

uint32_t browser_media_extra_audio_mask(void) {
  uint32_t mask = 0u;
#ifdef CAPYOS_HAVE_CAPYCODECS_VIDEO
#ifdef CAPYOS_HAVE_CAPYCODECS_AAC
  mask |= CAPY_VIDEO_EXT_AUDIO_AAC_LC;
#endif
#ifdef CAPYOS_HAVE_CAPYCODECS_WEBM_VORBIS
  if (capy_webm_vorbis_codec_supported() == 1)
    mask |= CAPY_VIDEO_EXT_AUDIO_VORBIS_WEBM;
#endif
#endif
  return mask;
}

const char *browser_media_audio_can_play_type(const char *mime) {
  const char *p, *cptr;
  size_t tlen;
  int has_flac = 0, has_wv = 0;
  if (!mime || !mime[0]) return "";
#ifdef CAPYOS_HAVE_CAPYCODECS_FLAC
  has_flac = (capy_flac_codec_supported() == 1);
#endif
#ifdef CAPYOS_HAVE_CAPYCODECS_WEBM_VORBIS
  has_wv = (capy_webm_vorbis_codec_supported() == 1);
#endif
  p = bma_skip_ws(mime);
  tlen = bma_tok_len(p, ';', '\0');
  cptr = (p[tlen] == ';') ? bma_find_codecs_param(p + tlen) : NULL;

  if (bma_ieq_n(p, tlen, "audio/flac") || bma_ieq_n(p, tlen, "audio/x-flac")) {
    if (!has_flac) return "";
    if (!cptr || *bma_skip_ws(cptr) == '\0' || *bma_skip_ws(cptr) == '"')
      return "probably";
    return bma_all_codecs_match(cptr, "flac", NULL) ? "probably" : "";
  }
  if (bma_ieq_n(p, tlen, "audio/webm")) {
    if (!has_wv) return "";
    if (!cptr || *bma_skip_ws(cptr) == '\0' || *bma_skip_ws(cptr) == '"')
      return "maybe";
    return bma_all_codecs_match(cptr, "vorbis", "a_vorbis") ? "probably" : "";
  }
  /* Never advertise unverified MP3 or Opus decoders. */
  if (bma_ieq_n(p, tlen, "audio/mpeg") || bma_ieq_n(p, tlen, "audio/mp3") ||
      bma_ieq_n(p, tlen, "audio/opus"))
    return "";
  return NULL;
}

int browser_media_audio_is_ct(const char *ct) {
  const char *p;
  size_t tlen;
  if (!ct || !ct[0]) return 0;
  p = bma_skip_ws(ct);
  tlen = bma_tok_len(p, ';', '\0');
  return bma_ieq_n(p, tlen, "audio/flac") ||
         bma_ieq_n(p, tlen, "audio/x-flac") ||
         bma_ieq_n(p, tlen, "audio/webm");
}

#if defined(CAPYOS_HAVE_CAPYCODECS_FLAC) || \
    defined(CAPYOS_HAVE_CAPYCODECS_WEBM_VORBIS)
static void *bma_alloc(size_t size, void *user_data) {
  (void)user_data;
  if (size == 0u || size > SIZE_MAX - 16u) return NULL;
#if BMA_HOST_BUILD
  return calloc(1u, size);
#else
  {
    size_t total = size + 16u;
    uint8_t *base = (uint8_t *)capy_mmap(
        NULL, total, CAPY_PROT_READ | CAPY_PROT_WRITE, 0u);
    if (!base || base == (uint8_t *)(intptr_t)-1) return NULL;
    *(size_t *)base = total;
    return base + 16u;
  }
#endif
}

static void bma_free(void *ptr, void *user_data) {
  (void)user_data;
  if (!ptr) return;
#if BMA_HOST_BUILD
  free(ptr);
#else
  {
    uint8_t *base = (uint8_t *)ptr - 16u;
    size_t total = *(size_t *)base;
    if (total > 16u) (void)capy_munmap(base, total);
  }
#endif
}

static void bma_put_u16le(uint8_t *p, uint16_t v) {
  p[0] = (uint8_t)(v & 0xFFu);
  p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void bma_put_u32le(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)(v & 0xFFu);
  p[1] = (uint8_t)((v >> 8) & 0xFFu);
  p[2] = (uint8_t)((v >> 16) & 0xFFu);
  p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static int16_t bma_read_s16(const uint8_t *s, enum capy_audio_sample_format fmt) {
  if (fmt == CAPY_AUDIO_SAMPLE_S16_LE) {
    uint16_t u = (uint16_t)((uint16_t)s[0] | ((uint16_t)s[1] << 8));
    return (int16_t)u;
  }
  if (fmt == CAPY_AUDIO_SAMPLE_S24_LE_PACKED) {
    uint32_t u = ((uint32_t)s[0] | ((uint32_t)s[1] << 8) | ((uint32_t)s[2] << 16));
    if (u & 0x800000u) u |= 0xFF000000u;
    return (int16_t)((int32_t)u >> 8);
  }
  if (fmt == CAPY_AUDIO_SAMPLE_S32_LE) {
    uint32_t u = ((uint32_t)s[0] | ((uint32_t)s[1] << 8) |
                  ((uint32_t)s[2] << 16) | ((uint32_t)s[3] << 24));
    return (int16_t)((int32_t)u >> 16);
  }
  if (fmt == CAPY_AUDIO_SAMPLE_F32_LE) {
    uint32_t u = ((uint32_t)s[0] | ((uint32_t)s[1] << 8) |
                  ((uint32_t)s[2] << 16) | ((uint32_t)s[3] << 24));
    union { uint32_t u; float f; } v;
    v.u = u;
    if (!(v.f == v.f)) return 0;
    if (v.f >= 1.0f) return 32767;
    if (v.f <= -1.0f) return -32768;
    return (int16_t)(v.f * 32767.0f);
  }
  return 0;
}

static int bma_sample_bytes(enum capy_audio_sample_format fmt) {
  switch (fmt) {
    case CAPY_AUDIO_SAMPLE_S16_LE:        return 2;
    case CAPY_AUDIO_SAMPLE_S24_LE_PACKED: return 3;
    case CAPY_AUDIO_SAMPLE_S32_LE:        return 4;
    case CAPY_AUDIO_SAMPLE_F32_LE:        return 4;
    default:                              return 0;
  }
}

static int bma_pcm_to_wav(const struct capy_audio_pcm *pcm, uint8_t *wav_out,
                          size_t wav_cap, size_t *out_wav_len) {
  uint32_t sr, in_ch, out_ch, bytes_per_samp, out_stride;
  uint64_t frames, max_frames, out_frames;
  size_t data_bytes, fi, c;
  if (!pcm || !pcm->samples || !wav_out || wav_cap <= 44u || !out_wav_len)
    return -1;
  sr = pcm->metadata.sample_rate;
  in_ch = pcm->metadata.channels;
  frames = pcm->metadata.frame_count;
  bytes_per_samp = (uint32_t)bma_sample_bytes(pcm->metadata.sample_format);
  if (sr < 8000u || sr > 192000u || in_ch == 0u || frames == 0u ||
      bytes_per_samp == 0u || pcm->metadata.block_align < in_ch * bytes_per_samp)
    return -1;
  if (pcm->metadata.pcm_bytes < (size_t)frames * pcm->metadata.block_align)
    return -1;

  out_ch = (in_ch == 1u) ? 1u : 2u;
  out_stride = out_ch * 2u;
  max_frames = (uint64_t)((wav_cap - 44u) / out_stride);
  if (max_frames == 0u) return -1;
  out_frames = (frames > max_frames) ? max_frames : frames;
  data_bytes = (size_t)out_frames * out_stride;

  wav_out[0] = 'R'; wav_out[1] = 'I'; wav_out[2] = 'F'; wav_out[3] = 'F';
  bma_put_u32le(wav_out + 4u, (uint32_t)(36u + data_bytes));
  wav_out[8] = 'W'; wav_out[9] = 'A'; wav_out[10] = 'V'; wav_out[11] = 'E';
  wav_out[12] = 'f'; wav_out[13] = 'm'; wav_out[14] = 't'; wav_out[15] = ' ';
  bma_put_u32le(wav_out + 16u, 16u);
  bma_put_u16le(wav_out + 20u, 1u);
  bma_put_u16le(wav_out + 22u, (uint16_t)out_ch);
  bma_put_u32le(wav_out + 24u, sr);
  bma_put_u32le(wav_out + 28u, sr * out_stride);
  bma_put_u16le(wav_out + 32u, (uint16_t)out_stride);
  bma_put_u16le(wav_out + 34u, 16u);
  wav_out[36] = 'd'; wav_out[37] = 'a'; wav_out[38] = 't'; wav_out[39] = 'a';
  bma_put_u32le(wav_out + 40u, (uint32_t)data_bytes);

  for (fi = 0u; fi < (size_t)out_frames; ++fi) {
    const uint8_t *src_f = pcm->samples + fi * pcm->metadata.block_align;
    uint8_t *dst_f = wav_out + 44u + fi * out_stride;
    for (c = 0u; c < out_ch; ++c) {
      int16_t s = bma_read_s16(src_f + c * bytes_per_samp,
                               pcm->metadata.sample_format);
      bma_put_u16le(dst_f + c * 2u, (uint16_t)s);
    }
  }
  *out_wav_len = 44u + data_bytes;
  return 1;
}
#endif

int browser_media_audio_decode_to_wav(const uint8_t *src, size_t src_len,
                                      uint8_t *wav_out, size_t wav_cap,
                                      size_t *out_wav_len) {
  if (!src || src_len < 4u || !wav_out || wav_cap <= 44u || !out_wav_len)
    return 0;
  *out_wav_len = 0u;
#if defined(CAPYOS_HAVE_CAPYCODECS_FLAC) || \
    defined(CAPYOS_HAVE_CAPYCODECS_WEBM_VORBIS)
  {
    struct capy_audio_allocator alloc = { bma_alloc, bma_free, NULL };
    struct capy_audio_limits lim;
    struct capy_audio_pcm pcm = {0};
    int rc = 0, matched = 0;

    lim.max_input_bytes = BMA_MAX_INPUT_BYTES;
    lim.max_output_bytes = BMA_MAX_OUTPUT_BYTES;
    lim.max_frames = BMA_MAX_FRAMES;
    lim.max_sample_rate = BMA_MAX_SAMPLE_RATE;
    lim.max_channels = CAPY_AUDIO_MAX_CHANNELS;
    lim.max_chunks = CAPY_AUDIO_MAX_CHUNKS;

#ifdef CAPYOS_HAVE_CAPYCODECS_FLAC
    if (src[0] == 'f' && src[1] == 'L' && src[2] == 'a' && src[3] == 'C') {
      matched = 1;
      rc = capy_flac_decode_memory(src, src_len, &alloc, &lim, &pcm);
    }
#endif
#ifdef CAPYOS_HAVE_CAPYCODECS_WEBM_VORBIS
    if (!matched && src[0] == 0x1Au && src[1] == 0x45u &&
        src[2] == 0xDFu && src[3] == 0xA3u) {
      matched = 1;
      rc = capy_webm_vorbis_decode_memory(src, src_len, &alloc, &lim, &pcm);
    }
#endif
    if (!matched) return 0;
    if (rc != CAPY_AUDIO_OK) {
      if (pcm.samples) bma_free(pcm.samples, NULL);
      return -1;
    }
    rc = bma_pcm_to_wav(&pcm, wav_out, wav_cap, out_wav_len);
    if (pcm.samples) bma_free(pcm.samples, NULL);
    return rc;
  }
#else
  (void)src; (void)src_len; (void)wav_out; (void)wav_cap;
  return 0;
#endif
}

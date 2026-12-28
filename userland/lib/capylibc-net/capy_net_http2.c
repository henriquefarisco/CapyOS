/*
 * userland/lib/capylibc-net/capy_net_http2.c
 *
 * P13b-2a (Etapa 16B): Freestanding HTTP/2 framing (RFC 9113) + HPACK codec.
 */
#include "capy_net_http2.h"
#include "capy_net_http2_huffman.h"

struct hpack_static_entry {
  const char *name;
  const char *value;
};

/* Core RFC 7541 Appendix A static entries (1-based index). */
static const struct hpack_static_entry k_static[] = {
  {NULL, NULL},
  {":authority", ""},
  {":method", "GET"},
  {":method", "POST"},
  {":path", "/"},
  {":path", "/index.html"},
  {":scheme", "http"},
  {":scheme", "https"},
  {":status", "200"},
  {":status", "204"},
  {":status", "206"},
  {":status", "304"},
  {":status", "400"},
  {":status", "404"},
  {":status", "500"},
  {"accept-charset", ""},
  {"accept-encoding", "gzip, deflate"},
  {"accept-language", ""},
  {"accept-ranges", ""},
  {"accept", ""},
  {"access-control-allow-origin", ""},
  {"age", ""},
  {"allow", ""},
  {"authorization", ""},
  {"cache-control", ""},
  {"content-disposition", ""},
  {"content-encoding", ""},
  {"content-language", ""},
  {"content-length", ""},
  {"content-location", ""},
  {"content-range", ""},
  {"content-type", ""},
  {"cookie", ""},
  {"date", ""},
  {"etag", ""},
  {"expect", ""},
  {"expires", ""},
  {"from", ""},
  {"host", ""},
  {"if-match", ""},
  {"if-modified-since", ""},
  {"if-none-match", ""},
  {"if-range", ""},
  {"if-unmodified-since", ""},
  {"last-modified", ""},
  {"link", ""},
  {"location", ""},
  {"max-forwards", ""},
  {"proxy-authenticate", ""},
  {"proxy-authorization", ""},
  {"range", ""},
  {"referer", ""},
  {"refresh", ""},
  {"retry-after", ""},
  {"server", ""},
  {"set-cookie", ""},
  {"strict-transport-security", ""},
  {"transfer-encoding", ""},
  {"user-agent", ""},
  {"vary", ""},
  {"via", ""},
  {"www-authenticate", ""}
};

#define HPACK_STATIC_COUNT (sizeof(k_static) / sizeof(k_static[0]) - 1u)

static int g_h2_last_diag_code = 0;
static uint8_t g_h2_last_diag_ftype = 0u;
static uint32_t g_h2_last_diag_detail = 0u;

const char *capy_h2_diag_name(int code) {
  switch (code) {
    case CAPY_H2_DIAG_NONE: return "none";
    case CAPY_H2_DIAG_IO_READ: return "io-read";
    case CAPY_H2_DIAG_IO_WRITE: return "io-write";
    case CAPY_H2_DIAG_FRAME_LEN: return "frame-len";
    case CAPY_H2_DIAG_SETTINGS: return "settings";
    case CAPY_H2_DIAG_CONT_STATE: return "cont-state";
    case CAPY_H2_DIAG_HDR_BLOCK_OVF: return "hdr-block-ovf";
    case CAPY_H2_DIAG_HPACK_DECODE: return "hpack-decode";
    case CAPY_H2_DIAG_HPACK_STR: return "hpack-str";
    case CAPY_H2_DIAG_HPACK_DYN_SZ: return "hpack-dyn-sz";
    case CAPY_H2_DIAG_HPACK_IDX: return "hpack-idx";
    case CAPY_H2_DIAG_STATUS: return "status";
    case CAPY_H2_DIAG_RST_STREAM: return "rst-stream";
    case CAPY_H2_DIAG_GOAWAY: return "goaway";
    case CAPY_H2_DIAG_FALLBACK_H1: return "fallback-h1";
    case CAPY_H2_DIAG_PADDING: return "padding";
    case CAPY_H2_DIAG_CL_MISMATCH: return "cl-mismatch";
    default: return "unknown";
  }
}

void capy_h2_set_last_diag(int code, uint8_t frame_type, uint32_t detail) {
  g_h2_last_diag_code = code;
  g_h2_last_diag_ftype = frame_type;
  g_h2_last_diag_detail = detail;
}

int capy_h2_last_diag(uint8_t *out_frame_type, uint32_t *out_detail) {
  if (out_frame_type) *out_frame_type = g_h2_last_diag_ftype;
  if (out_detail) *out_detail = g_h2_last_diag_detail;
  return g_h2_last_diag_code;
}

static int h2_eq(const char *a, const char *b);

static int h2_copy_bytes_trunc(char *dst, size_t cap, const char *src,
                               size_t len, int *out_trunc) {
  size_t i, store = len;
  if (!dst || cap == 0u) return -1;
  if (out_trunc) *out_trunc = 0;
  for (i = 0u; i < len; ++i) {
    unsigned char c = (unsigned char)src[i];
    if (c < 0x20u && c != '\t') return -1; /* reject CTL injection */
  }
  if (store + 1u > cap) {
    store = cap - 1u;
    if (out_trunc) *out_trunc = 1;
  }
  for (i = 0u; i < store; ++i) dst[i] = src[i];
  dst[store] = '\0';
  return 0;
}

static int h2_is_framing_or_pseudo(const char *name) {
  return !name || name[0] == ':' || h2_eq(name, "content-length") ||
         h2_eq(name, "content-encoding") || h2_eq(name, "transfer-encoding");
}

static size_t h2_strlen(const char *s) {
  size_t n = 0u;
  while (s && s[n]) n++;
  return n;
}

void capy_h2_conn_init(struct capy_h2_conn_state *st) {
  if (!st) return;
  st->max_frame_size = CAPY_H2_DEFAULT_MAX_FRAME;
  st->next_stream_id = 1u;
  st->send_window = CAPY_H2_DEFAULT_WINDOW;
  st->recv_window = CAPY_H2_DEFAULT_WINDOW;
  st->goaway_received = 0;
  st->goaway_last_stream = 0u;
  st->goaway_error_code = 0u;
}

int capy_h2_encode_frame_hdr(const struct capy_h2_frame_hdr *h,
                             uint8_t out[CAPY_H2_FRAME_HDR_LEN]) {
  if (!h || !out || h->length > CAPY_H2_MAX_FRAME_LIMIT) return -1;
  out[0] = (uint8_t)((h->length >> 16) & 0xFFu);
  out[1] = (uint8_t)((h->length >> 8) & 0xFFu);
  out[2] = (uint8_t)(h->length & 0xFFu);
  out[3] = h->type;
  out[4] = h->flags;
  out[5] = (uint8_t)((h->stream_id >> 24) & 0x7Fu);
  out[6] = (uint8_t)((h->stream_id >> 16) & 0xFFu);
  out[7] = (uint8_t)((h->stream_id >> 8) & 0xFFu);
  out[8] = (uint8_t)(h->stream_id & 0xFFu);
  return 0;
}

int capy_h2_decode_frame_hdr(const uint8_t in[CAPY_H2_FRAME_HDR_LEN],
                             uint32_t max_frame_size,
                             struct capy_h2_frame_hdr *out) {
  uint32_t len;
  if (!in || !out) return -1;
  if (max_frame_size < CAPY_H2_DEFAULT_MAX_FRAME ||
      max_frame_size > CAPY_H2_MAX_FRAME_LIMIT) {
    max_frame_size = CAPY_H2_DEFAULT_MAX_FRAME;
  }
  len = ((uint32_t)in[0] << 16) | ((uint32_t)in[1] << 8) | in[2];
  if (len > max_frame_size) return -1;
  out->length = len;
  out->type = in[3];
  out->flags = in[4];
  out->stream_id = (((uint32_t)in[5] & 0x7Fu) << 24) |
                   ((uint32_t)in[6] << 16) |
                   ((uint32_t)in[7] << 8) | in[8];
  return 0;
}

uint32_t capy_h2_next_stream(struct capy_h2_conn_state *st) {
  uint32_t id;
  if (!st || st->goaway_received || st->next_stream_id > 0x7FFFFFFDu) return 0u;
  id = st->next_stream_id;
  st->next_stream_id += 2u;
  return id;
}

int capy_h2_apply_settings(struct capy_h2_conn_state *st,
                           const uint8_t *payload, size_t len) {
  size_t off = 0u;
  if (!st || (len % 6u) != 0u || (len > 0u && !payload)) return -1;
  while (off + 6u <= len) {
    uint16_t id = (uint16_t)(((uint16_t)payload[off] << 8) | payload[off + 1u]);
    uint32_t val = ((uint32_t)payload[off + 2u] << 24) |
                   ((uint32_t)payload[off + 3u] << 16) |
                   ((uint32_t)payload[off + 4u] << 8) | payload[off + 5u];
    off += 6u;
    if (id == CAPY_H2_SET_MAX_FRAME) {
      if (val < CAPY_H2_DEFAULT_MAX_FRAME || val > CAPY_H2_MAX_FRAME_LIMIT)
        return -1;
      st->max_frame_size = val;
    } else if (id == CAPY_H2_SET_INITIAL_WIN) {
      if (val > (uint32_t)CAPY_H2_MAX_WINDOW) return -1;
    } else if (id == CAPY_H2_SET_ENABLE_PUSH) {
      if (val > 1u) return -1;
    }
  }
  return 0;
}

int capy_h2_apply_window_update(struct capy_h2_conn_state *st,
                                const uint8_t payload[4], int is_send) {
  uint32_t inc;
  int32_t *win;
  if (!st || !payload) return -1;
  inc = (((uint32_t)payload[0] & 0x7Fu) << 24) |
        ((uint32_t)payload[1] << 16) |
        ((uint32_t)payload[2] << 8) | payload[3];
  if (inc == 0u) return -1;
  win = is_send ? &st->send_window : &st->recv_window;
  if ((int64_t)*win + (int64_t)inc > (int64_t)CAPY_H2_MAX_WINDOW) return -1;
  *win += (int32_t)inc;
  return 0;
}

int capy_h2_apply_goaway(struct capy_h2_conn_state *st, uint32_t stream_id,
                         const uint8_t *payload, size_t len) {
  if (!st || stream_id != 0u || !payload || len < 8u) return -1;
  st->goaway_received = 1;
  st->goaway_last_stream = (((uint32_t)payload[0] & 0x7Fu) << 24) |
                           ((uint32_t)payload[1] << 16) |
                           ((uint32_t)payload[2] << 8) | payload[3];
  st->goaway_error_code = ((uint32_t)payload[4] << 24) |
                          ((uint32_t)payload[5] << 16) |
                          ((uint32_t)payload[6] << 8) | payload[7];
  return 0;
}

int capy_h2_build_ping_ack(const uint8_t opaque8[8],
                           uint8_t out[CAPY_H2_FRAME_HDR_LEN + 8u]) {
  struct capy_h2_frame_hdr h;
  size_t i;
  if (!opaque8 || !out) return -1;
  h.length = 8u;
  h.type = CAPY_H2_FRAME_PING;
  h.flags = CAPY_H2_FLAG_ACK;
  h.stream_id = 0u;
  if (capy_h2_encode_frame_hdr(&h, out) != 0) return -1;
  for (i = 0u; i < 8u; ++i) out[CAPY_H2_FRAME_HDR_LEN + i] = opaque8[i];
  return (int)(CAPY_H2_FRAME_HDR_LEN + 8u);
}

int capy_hpack_encode_int(uint32_t val, uint8_t prefix_bits, uint8_t top_mask,
                          uint8_t *out, size_t out_cap, size_t *out_len) {
  uint32_t max_pfx;
  size_t pos = 0u;
  if (!out || out_cap == 0u || prefix_bits == 0u || prefix_bits > 8u) return -1;
  max_pfx = (1u << prefix_bits) - 1u;
  if (val < max_pfx) {
    out[pos++] = (uint8_t)(top_mask | (uint8_t)val);
    if (out_len) *out_len = pos;
    return 0;
  }
  out[pos++] = (uint8_t)(top_mask | (uint8_t)max_pfx);
  val -= max_pfx;
  while (val >= 128u) {
    if (pos >= out_cap) return -1;
    out[pos++] = (uint8_t)((val & 0x7Fu) | 0x80u);
    val >>= 7;
  }
  if (pos >= out_cap) return -1;
  out[pos++] = (uint8_t)val;
  if (out_len) *out_len = pos;
  return 0;
}

int capy_hpack_decode_int(const uint8_t *in, size_t in_len, uint8_t prefix_bits,
                          uint32_t *out_val, size_t *consumed) {
  uint32_t max_pfx, val, m = 0u;
  size_t pos = 0u;
  if (!in || in_len == 0u || !out_val || prefix_bits == 0u || prefix_bits > 8u)
    return -1;
  max_pfx = (1u << prefix_bits) - 1u;
  val = in[pos++] & max_pfx;
  if (val < max_pfx) {
    *out_val = val;
    if (consumed) *consumed = pos;
    return 0;
  }
  for (;;) {
    uint8_t b;
    uint32_t add;
    if (pos >= in_len || m >= 28u) return -1;
    b = in[pos++];
    add = (uint32_t)(b & 0x7Fu);
    if (add > ((0xFFFFFFFFu - val) >> m)) return -1;
    val += (add << m);
    m += 7u;
    if ((b & 0x80u) == 0u) break;
  }
  *out_val = val;
  if (consumed) *consumed = pos;
  return 0;
}

static int hpack_read_str_trunc(const uint8_t *in, size_t in_len, size_t *pos,
                                char *out, size_t out_cap,
                                size_t *out_full_len, int *out_trunc) {
  uint32_t slen = 0u;
  size_t used = 0u, full_len = 0u;
  int is_huff;
  if (out_trunc) *out_trunc = 0;
  if (out_full_len) *out_full_len = 0u;
  if (*pos >= in_len) return -1;
  is_huff = (in[*pos] & 0x80u) != 0u;
  if (capy_hpack_decode_int(in + *pos, in_len - *pos, 7u, &slen, &used) != 0)
    return -1;
  *pos += used;
  if (slen > in_len - *pos) return -1;
  if (is_huff) {
    if (capy_hpack_huffman_decode_ex(in + *pos, slen, out, out_cap, NULL,
                                     &full_len, out_trunc) != 0)
      return -1;
  } else {
    full_len = (size_t)slen;
    if (h2_copy_bytes_trunc(out, out_cap, (const char *)(in + *pos), slen,
                            out_trunc) != 0)
      return -1;
  }
  if (out_full_len) *out_full_len = full_len;
  *pos += slen;
  return 0;
}

static int h2_eq(const char *a, const char *b) {
  size_t i = 0u;
  while (a[i] && b[i]) {
    if (a[i] != b[i]) return 0;
    i++;
  }
  return a[i] == b[i];
}

int capy_h2_build_preface_and_settings(uint8_t *out, size_t out_cap,
                                       size_t *out_len) {
  static const char pfx[] = CAPY_H2_PREFACE;
  struct capy_h2_frame_hdr sh;
  size_t pos = 0u, i;
  size_t need = CAPY_H2_PREFACE_LEN + CAPY_H2_FRAME_HDR_LEN + 18u;
  if (!out || out_cap < need) return -1;
  for (i = 0u; i < CAPY_H2_PREFACE_LEN; ++i) out[pos++] = (uint8_t)pfx[i];
  sh.length = 18u;
  sh.type = CAPY_H2_FRAME_SETTINGS;
  sh.flags = 0u;
  sh.stream_id = 0u;
  if (capy_h2_encode_frame_hdr(&sh, out + pos) != 0) return -1;
  pos += CAPY_H2_FRAME_HDR_LEN;
  /* ENABLE_PUSH = 0 */
  out[pos++] = 0u; out[pos++] = CAPY_H2_SET_ENABLE_PUSH;
  out[pos++] = 0u; out[pos++] = 0u; out[pos++] = 0u; out[pos++] = 0u;
  /* INITIAL_WINDOW_SIZE = 262144 (256 KiB; improves >500 KB H2 throughput) */
  out[pos++] = 0u; out[pos++] = CAPY_H2_SET_INITIAL_WIN;
  out[pos++] = 0u; out[pos++] = 0x04u; out[pos++] = 0x00u; out[pos++] = 0x00u;
  /* MAX_FRAME_SIZE = 16384 */
  out[pos++] = 0u; out[pos++] = CAPY_H2_SET_MAX_FRAME;
  out[pos++] = 0u; out[pos++] = 0u; out[pos++] = 0x40u; out[pos++] = 0x00u;
  if (out_len) *out_len = pos;
  return 0;
}

static int hpack_write_str(const char *s, uint8_t *out, size_t out_cap,
                           size_t *pos) {
  size_t slen = h2_strlen(s), used = 0u, i;
  for (i = 0u; i < slen; ++i) {
    unsigned char c = (unsigned char)s[i];
    if (c < 0x20u && c != '\t') return -1;
  }
  if (capy_hpack_encode_int((uint32_t)slen, 7u, 0x00u, out + *pos,
                            out_cap - *pos, &used) != 0)
    return -1;
  *pos += used;
  if (slen > out_cap - *pos) return -1;
  for (i = 0u; i < slen; ++i) out[(*pos)++] = (uint8_t)s[i];
  return 0;
}

int capy_hpack_encode_headers(const struct capy_h2_header *hdrs, size_t count,
                              uint8_t *out, size_t out_cap, size_t *out_len) {
  size_t i, pos = 0u;
  if (!out || !out_len || (count > 0u && !hdrs)) return -1;
  for (i = 0u; i < count; ++i) {
    size_t exact = 0u, name_hit = 0u, j, used = 0u;
    if (!hdrs[i].name[0]) return -1;
    for (j = 1u; j <= HPACK_STATIC_COUNT; ++j) {
      if (h2_eq(k_static[j].name, hdrs[i].name)) {
        if (!name_hit) name_hit = j;
        if (k_static[j].value[0] && h2_eq(k_static[j].value, hdrs[i].value)) {
          exact = j;
          break;
        }
      }
    }
    if (exact) {
      if (capy_hpack_encode_int((uint32_t)exact, 7u, 0x80u, out + pos,
                                out_cap - pos, &used) != 0)
        return -1;
      pos += used;
    } else if (name_hit) {
      if (capy_hpack_encode_int((uint32_t)name_hit, 4u, 0x00u, out + pos,
                                out_cap - pos, &used) != 0)
        return -1;
      pos += used;
      if (hpack_write_str(hdrs[i].value, out, out_cap, &pos) != 0) return -1;
    } else {
      if (pos >= out_cap) return -1;
      out[pos++] = 0x00u;
      if (hpack_write_str(hdrs[i].name, out, out_cap, &pos) != 0 ||
          hpack_write_str(hdrs[i].value, out, out_cap, &pos) != 0)
        return -1;
    }
  }
  *out_len = pos;
  return 0;
}

void capy_hpack_dyn_init(struct capy_hpack_dyn *dt, size_t max_bytes) {
  if (!dt) return;
  dt->count = 0u;
  dt->bytes = 0u;
  dt->max_bytes = (max_bytes <= CAPY_H2_DYNAMIC_MAX_BYTES)
                      ? max_bytes
                      : CAPY_H2_DYNAMIC_MAX_BYTES;
}

static size_t hpack_dyn_entry_size(const struct capy_hpack_dyn *dt, size_t idx) {
  if (dt->entry_bytes[idx] > 0u) return (size_t)dt->entry_bytes[idx];
  return h2_strlen(dt->entries[idx].name) +
         h2_strlen(dt->entries[idx].value) + 32u;
}

static void hpack_dyn_evict_to(struct capy_hpack_dyn *dt, size_t limit) {
  while (dt->count > 0u && dt->bytes > limit) {
    size_t esz = hpack_dyn_entry_size(dt, dt->count - 1u);
    dt->bytes = (dt->bytes >= esz) ? (dt->bytes - esz) : 0u;
    dt->count--;
  }
}

static void hpack_dyn_add(struct capy_hpack_dyn *dt,
                          const struct capy_h2_header *h,
                          size_t full_name_len, size_t full_val_len,
                          uint8_t is_trunc) {
  size_t esz, i;
  if (!dt) return;
  if (full_name_len > dt->max_bytes || full_val_len > dt->max_bytes ||
      full_name_len + full_val_len + 32u > dt->max_bytes) {
    dt->count = 0u;
    dt->bytes = 0u;
    return;
  }
  esz = full_name_len + full_val_len + 32u;
  hpack_dyn_evict_to(dt, dt->max_bytes - esz);
  if (dt->count >= CAPY_H2_DYN_MAX_ENTRIES) {
    size_t last = hpack_dyn_entry_size(dt, dt->count - 1u);
    dt->bytes = (dt->bytes >= last) ? (dt->bytes - last) : 0u;
    dt->count--;
  }
  for (i = dt->count; i > 0u; --i) {
    dt->entries[i] = dt->entries[i - 1u];
    dt->entry_bytes[i] = dt->entry_bytes[i - 1u];
    dt->entry_trunc[i] = dt->entry_trunc[i - 1u];
  }
  dt->entries[0] = *h;
  dt->entry_bytes[0] = (uint16_t)esz;
  dt->entry_trunc[0] = is_trunc;
  dt->count++;
  dt->bytes += esz;
}

static int hpack_lookup_idx(const struct capy_hpack_dyn *dt, uint32_t idx,
                            const char **out_name, const char **out_val,
                            uint8_t *out_trunc) {
  if (out_trunc) *out_trunc = 0u;
  if (idx == 0u) return -1;
  if (idx <= HPACK_STATIC_COUNT) {
    *out_name = k_static[idx].name;
    *out_val = k_static[idx].value;
    return 0;
  }
  if (dt) {
    size_t didx = (size_t)(idx - HPACK_STATIC_COUNT - 1u);
    if (didx < dt->count) {
      *out_name = dt->entries[didx].name;
      *out_val = dt->entries[didx].value;
      if (out_trunc) *out_trunc = dt->entry_trunc[didx];
      return 0;
    }
  }
  return -1;
}

int capy_hpack_decode_block_dyn(struct capy_hpack_dyn *dt,
                                const uint8_t *in, size_t in_len,
                                struct capy_h2_header *out, size_t out_cap,
                                size_t *out_count) {
  static struct capy_h2_header s_scratch;
  size_t pos = 0u, count = 0u;
  if (!out || !out_count || (in_len > 0u && !in)) return -1;
  while (pos < in_len) {
    uint8_t b = in[pos];
    int can_store = (count < out_cap);
    struct capy_h2_header *dst = can_store ? &out[count] : &s_scratch;
    int trunc_v = 0, trunc_n = 0;
    if ((b & 0x80u) != 0u) {
      uint32_t idx = 0u;
      size_t used = 0u;
      uint8_t dtrunc = 0u;
      const char *nm = NULL, *vl = NULL;
      if (capy_hpack_decode_int(in + pos, in_len - pos, 7u, &idx, &used) != 0 ||
          hpack_lookup_idx(dt, idx, &nm, &vl, &dtrunc) != 0) {
        capy_h2_set_last_diag(CAPY_H2_DIAG_HPACK_IDX, CAPY_H2_FRAME_HEADERS, idx);
        return -1;
      }
      pos += used;
      if (h2_copy_bytes_trunc(dst->name, CAPY_H2_NAME_MAX, nm, h2_strlen(nm), &trunc_n) != 0 ||
          h2_copy_bytes_trunc(dst->value, CAPY_H2_VAL_MAX, vl, h2_strlen(vl), &trunc_v) != 0) {
        capy_h2_set_last_diag(CAPY_H2_DIAG_HPACK_STR, CAPY_H2_FRAME_HEADERS, idx);
        return -1;
      }
      if ((trunc_n || trunc_v || dtrunc) && h2_is_framing_or_pseudo(dst->name)) {
        capy_h2_set_last_diag(CAPY_H2_DIAG_HPACK_STR, CAPY_H2_FRAME_HEADERS, idx);
        return -1;
      }
      if (can_store) {
        count++;
      } else if (out_cap > 0u &&
                 (h2_is_framing_or_pseudo(dst->name) ||
                  h2_eq(dst->name, "location"))) {
        size_t victim = out_cap;
        for (size_t k = out_cap; k > 0u; --k) {
          const char *kn = out[k - 1u].name;
          if (!h2_is_framing_or_pseudo(kn) && !h2_eq(kn, "location") &&
              !h2_eq(kn, "set-cookie")) {
            victim = k - 1u;
            break;
          }
        }
        if (victim < out_cap) out[victim] = *dst;
      }
    } else if ((b & 0x40u) != 0u || (b & 0xF0u) == 0u || (b & 0xF0u) == 0x10u) {
      int incremental = (b & 0x40u) != 0u;
      uint8_t pfx = incremental ? 6u : 4u;
      uint32_t nidx = 0u;
      size_t used = 0u, full_nl = 0u, full_vl = 0u;
      uint8_t dtrunc = 0u;
      if (capy_hpack_decode_int(in + pos, in_len - pos, pfx, &nidx, &used) != 0) {
        capy_h2_set_last_diag(CAPY_H2_DIAG_HPACK_DECODE, CAPY_H2_FRAME_HEADERS, (uint32_t)pos);
        return -1;
      }
      pos += used;
      if (nidx == 0u) {
        if (hpack_read_str_trunc(in, in_len, &pos, dst->name,
                                 CAPY_H2_NAME_MAX, &full_nl, &trunc_n) != 0) {
          capy_h2_set_last_diag(CAPY_H2_DIAG_HPACK_STR, CAPY_H2_FRAME_HEADERS, (uint32_t)pos);
          return -1;
        }
      } else {
        const char *nm = NULL, *vl = NULL;
        if (hpack_lookup_idx(dt, nidx, &nm, &vl, &dtrunc) != 0 ||
            h2_copy_bytes_trunc(dst->name, CAPY_H2_NAME_MAX, nm, h2_strlen(nm),
                                &trunc_n) != 0) {
          capy_h2_set_last_diag(CAPY_H2_DIAG_HPACK_IDX, CAPY_H2_FRAME_HEADERS, nidx);
          return -1;
        }
        full_nl = h2_strlen(nm);
        if (dtrunc) {
          if (nidx > HPACK_STATIC_COUNT && dt) {
            size_t didx = (size_t)(nidx - HPACK_STATIC_COUNT - 1u);
            if (didx < dt->count && dt->entry_trunc[didx] == 2u) {
              full_nl = CAPY_H2_DYNAMIC_MAX_BYTES + 1u;
              trunc_n = 1;
            }
          }
        }
      }
      if (hpack_read_str_trunc(in, in_len, &pos, dst->value,
                               CAPY_H2_VAL_MAX, &full_vl, &trunc_v) != 0) {
        capy_h2_set_last_diag(CAPY_H2_DIAG_HPACK_STR, CAPY_H2_FRAME_HEADERS, (uint32_t)pos);
        return -1;
      }
      if ((trunc_n || trunc_v) && h2_is_framing_or_pseudo(dst->name)) {
        capy_h2_set_last_diag(CAPY_H2_DIAG_HPACK_STR, CAPY_H2_FRAME_HEADERS, (uint32_t)pos);
        return -1;
      }
      if (incremental && dt) {
        /* RFC 7541 §4.3: insert using exact decoded lengths so eviction &
         * subsequent dynamic-table indices remain 100% aligned across reused
         * H2 connections even when a header value exceeds CAPY_H2_VAL_MAX. */
        uint8_t tflag = trunc_n ? 2u : (trunc_v ? 1u : 0u);
        hpack_dyn_add(dt, dst, full_nl, full_vl, tflag);
      }
      if (can_store && !trunc_n) {
        count++;
      } else if (!can_store && out_cap > 0u &&
                 (h2_is_framing_or_pseudo(dst->name) ||
                  h2_eq(dst->name, "location"))) {
        /* Overwrite last non-critical slot so :status / content-encoding /
         * content-length / location survive >32 header responses! */
        size_t victim = out_cap;
        for (size_t k = out_cap; k > 0u; --k) {
          const char *kn = out[k - 1u].name;
          if (!h2_is_framing_or_pseudo(kn) && !h2_eq(kn, "location") &&
              !h2_eq(kn, "set-cookie")) {
            victim = k - 1u;
            break;
          }
        }
        if (victim < out_cap) out[victim] = *dst;
      }
    } else if ((b & 0xE0u) == 0x20u) {
      uint32_t sz = 0u;
      size_t used = 0u;
      if (capy_hpack_decode_int(in + pos, in_len - pos, 5u, &sz, &used) != 0) {
        capy_h2_set_last_diag(CAPY_H2_DIAG_HPACK_DYN_SZ, CAPY_H2_FRAME_HEADERS, (uint32_t)pos);
        return -1;
      }
      pos += used;
      if (sz > CAPY_H2_DYNAMIC_MAX_BYTES) {
        capy_h2_set_last_diag(CAPY_H2_DIAG_HPACK_DYN_SZ, CAPY_H2_FRAME_HEADERS, sz);
        return -1;
      }
      if (dt) {
        dt->max_bytes = (size_t)sz;
        hpack_dyn_evict_to(dt, (size_t)sz);
      }
    } else {
      capy_h2_set_last_diag(CAPY_H2_DIAG_HPACK_DECODE, CAPY_H2_FRAME_HEADERS, (uint32_t)b);
      return -1;
    }
  }
  *out_count = count;
  return 0;
}

int capy_hpack_decode_block(const uint8_t *in, size_t in_len,
                            struct capy_h2_header *out, size_t out_cap,
                            size_t *out_count) {
  return capy_hpack_decode_block_dyn(NULL, in, in_len, out, out_cap, out_count);
}

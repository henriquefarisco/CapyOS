/*
 * userland/lib/capylibc-net/capy_net_http2.h
 *
 * P13b-2a (Etapa 16B): Freestanding HTTP/2 framing (RFC 9113) + HPACK
 * integer/header codec (RFC 7541). Pure C11, bounded memory, zero host libc.
 */
#ifndef CAPY_NET_HTTP2_H
#define CAPY_NET_HTTP2_H

#include <stddef.h>
#include <stdint.h>

#define CAPY_H2_PREFACE           "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n"
#define CAPY_H2_PREFACE_LEN       24u
#define CAPY_H2_FRAME_HDR_LEN     9u
#define CAPY_H2_DEFAULT_MAX_FRAME 16384u
#define CAPY_H2_MAX_FRAME_LIMIT   16777215u
#define CAPY_H2_DEFAULT_WINDOW    65535
#define CAPY_H2_MAX_WINDOW        2147483647
#define CAPY_H2_DYNAMIC_MAX_BYTES 4096u
#define CAPY_H2_MAX_HEADERS       32u
#define CAPY_H2_NAME_MAX          64u
#define CAPY_H2_VAL_MAX           512u
#define CAPY_H2_DYN_MAX_ENTRIES   64u
#define CAPY_H2_SET_HEADER_TABLE  0x1u

#define CAPY_H2_FRAME_DATA          0x0u
#define CAPY_H2_FRAME_HEADERS       0x1u
#define CAPY_H2_FRAME_PRIORITY      0x2u
#define CAPY_H2_FRAME_RST_STREAM    0x3u
#define CAPY_H2_FRAME_SETTINGS      0x4u
#define CAPY_H2_FRAME_PING          0x6u
#define CAPY_H2_FRAME_GOAWAY        0x7u
#define CAPY_H2_FRAME_WINDOW_UPDATE 0x8u
#define CAPY_H2_FRAME_CONTINUATION  0x9u

#define CAPY_H2_FLAG_END_STREAM     0x01u
#define CAPY_H2_FLAG_ACK            0x01u
#define CAPY_H2_FLAG_END_HEADERS    0x04u
#define CAPY_H2_FLAG_PADDED         0x08u

#define CAPY_H2_SET_ENABLE_PUSH     0x2u
#define CAPY_H2_SET_MAX_STREAMS     0x3u
#define CAPY_H2_SET_INITIAL_WIN     0x4u
#define CAPY_H2_SET_MAX_FRAME       0x5u
#define CAPY_H2_SET_MAX_HDR_LIST    0x6u

struct capy_h2_frame_hdr {
  uint32_t length;
  uint8_t type;
  uint8_t flags;
  uint32_t stream_id; /* 31-bit */
};

struct capy_h2_header {
  char name[CAPY_H2_NAME_MAX];
  char value[CAPY_H2_VAL_MAX];
};

struct capy_h2_conn_state {
  uint32_t max_frame_size;
  uint32_t next_stream_id; /* odd, starts at 1 */
  int32_t send_window;
  int32_t recv_window;
  int goaway_received;
  uint32_t goaway_last_stream;
  uint32_t goaway_error_code;
};

void capy_h2_conn_init(struct capy_h2_conn_state *st);

/* Diagnostic bitmask / last failure code for HTTP/2 client & transport. */
enum capy_h2_diag_code {
  CAPY_H2_DIAG_NONE = 0,
  CAPY_H2_DIAG_IO_READ,
  CAPY_H2_DIAG_IO_WRITE,
  CAPY_H2_DIAG_FRAME_LEN,
  CAPY_H2_DIAG_SETTINGS,
  CAPY_H2_DIAG_CONT_STATE,
  CAPY_H2_DIAG_HDR_BLOCK_OVF,
  CAPY_H2_DIAG_HPACK_DECODE,
  CAPY_H2_DIAG_HPACK_STR,
  CAPY_H2_DIAG_HPACK_DYN_SZ,
  CAPY_H2_DIAG_HPACK_IDX,
  CAPY_H2_DIAG_STATUS,
  CAPY_H2_DIAG_RST_STREAM,
  CAPY_H2_DIAG_GOAWAY,
  CAPY_H2_DIAG_FALLBACK_H1,
  CAPY_H2_DIAG_PADDING,
  CAPY_H2_DIAG_CL_MISMATCH
};
const char *capy_h2_diag_name(int code);
void capy_h2_set_last_diag(int code, uint8_t frame_type, uint32_t detail);
int capy_h2_last_diag(uint8_t *out_frame_type, uint32_t *out_detail);

/* Encode/decode 9-byte HTTP/2 frame header. Decode rejects length > max_frame. */
int capy_h2_encode_frame_hdr(const struct capy_h2_frame_hdr *h,
                             uint8_t out[CAPY_H2_FRAME_HDR_LEN]);
int capy_h2_decode_frame_hdr(const uint8_t in[CAPY_H2_FRAME_HDR_LEN],
                             uint32_t max_frame_size,
                             struct capy_h2_frame_hdr *out);

/* Allocate next client-initiated odd stream id (returns 0 when exhausted). */
uint32_t capy_h2_next_stream(struct capy_h2_conn_state *st);

/* Apply SETTINGS payload (must be multiple of 6 bytes). Rejects invalid limits. */
int capy_h2_apply_settings(struct capy_h2_conn_state *st,
                           const uint8_t *payload, size_t len);

/* Apply WINDOW_UPDATE delta (rejects 0 and int32 overflow per RFC 9113 §6.9.1). */
int capy_h2_apply_window_update(struct capy_h2_conn_state *st,
                                const uint8_t payload[4], int is_send);

/* Record GOAWAY frame (requires >= 8 bytes on stream 0). */
int capy_h2_apply_goaway(struct capy_h2_conn_state *st, uint32_t stream_id,
                         const uint8_t *payload, size_t len);

/* Build complete WINDOW_UPDATE or PING ACK frame (payload + 9-byte header). */
int capy_h2_build_ping_ack(const uint8_t opaque8[8],
                           uint8_t out[CAPY_H2_FRAME_HDR_LEN + 8u]);

/* RFC 7541 §5.1 HPACK integer codec. */
int capy_hpack_encode_int(uint32_t val, uint8_t prefix_bits, uint8_t top_mask,
                          uint8_t *out, size_t out_cap, size_t *out_len);
int capy_hpack_decode_int(const uint8_t *in, size_t in_len, uint8_t prefix_bits,
                          uint32_t *out_val, size_t *consumed);

/* Build client connection preface + initial SETTINGS frame (ENABLE_PUSH=0). */
int capy_h2_build_preface_and_settings(uint8_t *out, size_t out_cap,
                                       size_t *out_len);

/* Encode request headers using RFC 7541 static table + literal-without-index
 * (rejects CTL bytes in names/values). */
int capy_hpack_encode_headers(const struct capy_h2_header *hdrs, size_t count,
                              uint8_t *out, size_t out_cap, size_t *out_len);

/* #define removed duplicate below */

struct capy_hpack_dyn {
  struct capy_h2_header entries[CAPY_H2_DYN_MAX_ENTRIES];
  uint16_t entry_bytes[CAPY_H2_DYN_MAX_ENTRIES]; /* true RFC 7541 §4.1 size */
  uint8_t entry_trunc[CAPY_H2_DYN_MAX_ENTRIES];  /* 1 if name/val > storage cap */
  size_t count;
  size_t bytes;
  size_t max_bytes;
};

void capy_hpack_dyn_init(struct capy_hpack_dyn *dt, size_t max_bytes);

/* Decode a minimal HPACK header block (static + optional dynamic table).
 * Rejects oversized headers, CTL bytes, and invalid indices. */
int capy_hpack_decode_block_dyn(struct capy_hpack_dyn *dt,
                                const uint8_t *in, size_t in_len,
                                struct capy_h2_header *out, size_t out_cap,
                                size_t *out_count);

/* Decode a minimal HPACK header block (static indexed, literal w/ or w/o
 * indexing, non-Huffman strings). Rejects oversized headers and invalid indices. */
int capy_hpack_decode_block(const uint8_t *in, size_t in_len,
                            struct capy_h2_header *out, size_t out_cap,
                            size_t *out_count);

#endif /* CAPY_NET_HTTP2_H */

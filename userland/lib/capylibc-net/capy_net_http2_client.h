/*
 * userland/lib/capylibc-net/capy_net_http2_client.h
 *
 * P13b-2d (Etapa 16B): Transport-agnostic freestanding HTTP/2 client session
 * loop (RFC 9113) built over capy_net_http2.{h,c} + HPACK Huffman.
 * Pure C11, zero malloc, zero globals, bounded caller-supplied stream buffers.
 */
#ifndef CAPY_NET_HTTP2_CLIENT_H
#define CAPY_NET_HTTP2_CLIENT_H

#include "capy_net_http2.h"

#define CAPY_H2C_OK            0
#define CAPY_H2C_EOF           1
#define CAPY_H2C_ERR_IO        (-1)
#define CAPY_H2C_ERR_PROTO     (-2)
#define CAPY_H2C_ERR_GOAWAY    (-3)
#define CAPY_H2C_ERR_OVERFLOW  (-4)
#define CAPY_H2C_ERR_INVAL     (-5)
#define CAPY_H2C_ERR_ABORTED   (-6)

#define CAPY_H2C_HDR_BLOCK_MAX 16384u

typedef int (*capy_h2_poll_fn)(void *ctx);

struct capy_h2_io {
  int (*read)(void *ctx, uint8_t *buf, size_t len);
  int (*write)(void *ctx, const uint8_t *buf, size_t len);
  void *ctx;
};

struct capy_h2_stream_resp {
  uint32_t stream_id;
  int status_code;
  int headers_done;
  int done;
  int reset;
  uint32_t reset_error;
  struct capy_h2_header headers[CAPY_H2_MAX_HEADERS];
  size_t header_count;
  uint8_t *body;
  size_t body_len;
  size_t body_cap;
  int32_t send_window;
  int32_t recv_window;
};

struct capy_h2_client {
  struct capy_h2_io io;
  struct capy_h2_conn_state conn;
  struct capy_hpack_dyn dyn_in;
  int handshake_sent;
  int cont_active;
  uint32_t cont_stream_id;
  int cont_end_stream;
  uint32_t recv_window;
  uint32_t recv_consumed; /* batched connection WINDOW_UPDATE counter */
  uint32_t stream_consumed;
  int32_t initial_send_window;
  capy_h2_poll_fn poll_cb;
  void *poll_ctx;
  uint8_t hdr_block[CAPY_H2C_HDR_BLOCK_MAX];
  size_t hdr_block_len;
  uint8_t frame_buf[CAPY_H2_DEFAULT_MAX_FRAME];
};

void capy_h2_client_init(struct capy_h2_client *c, struct capy_h2_io io);
void capy_h2_client_set_poll(struct capy_h2_client *c,
                             capy_h2_poll_fn poll_cb, void *poll_ctx);
int capy_h2_client_handshake(struct capy_h2_client *c);

int capy_h2_client_open_stream(struct capy_h2_client *c,
                               const char *method, const char *scheme,
                               const char *authority, const char *path,
                               const struct capy_h2_header *extra_hdrs,
                               size_t extra_count,
                               const uint8_t *body, size_t body_len,
                               uint32_t *out_stream_id);

int capy_h2_client_send_rst_stream(struct capy_h2_client *c,
                                   uint32_t stream_id, uint32_t error_code);

/* Read and process one HTTP/2 frame from peer, dispatching into matching entry
 * in `streams[0..stream_count-1]`. Automatically emits SETTINGS ACK, PING ACK,
 * and WINDOW_UPDATE frames. Returns CAPY_H2C_OK, CAPY_H2C_EOF, or <0 error. */
int capy_h2_client_poll_frame(struct capy_h2_client *c,
                              struct capy_h2_stream_resp *streams,
                              size_t stream_count);

#endif /* CAPY_NET_HTTP2_CLIENT_H */

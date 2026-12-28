/*
 * userland/lib/capylibc-net/capy_net_http2_client.c
 *
 * P13b-2d (Etapa 16B): Transport-agnostic freestanding HTTP/2 client session
 * loop (RFC 9113) with HPACK/Huffman, multiplexing, flow control, and strict
 * fail-closed framing checks. Zero malloc, zero globals, ring-3 stack safe.
 */
#include "capy_net_http2_client.h"

static size_t h2c_strlen(const char *s) {
  size_t n = 0u;
  if (!s) return 0u;
  while (s[n]) n++;
  return n;
}

static int h2c_streq(const char *a, const char *b) {
  size_t i = 0u;
  if (!a || !b) return 0;
  while (a[i] && b[i]) {
    if (a[i] != b[i]) return 0;
    i++;
  }
  return a[i] == b[i];
}

static int h2c_copy_lower(char *dst, size_t cap, const char *src) {
  size_t i = 0u;
  if (!dst || cap == 0u || !src) return -1;
  while (src[i]) {
    unsigned char ch = (unsigned char)src[i];
    if (i + 1u >= cap) return -1;
    if (ch >= 'A' && ch <= 'Z') ch = (unsigned char)(ch + 32u);
    dst[i++] = (char)ch;
  }
  dst[i] = '\0';
  return 0;
}

static int h2c_copy_str(char *dst, size_t cap, const char *src) {
  size_t i = 0u;
  if (!dst || cap == 0u || !src) return -1;
  while (src[i]) {
    if (i + 1u >= cap) return -1;
    dst[i] = src[i];
    i++;
  }
  dst[i] = '\0';
  return 0;
}

static int h2c_write_all(const struct capy_h2_io *io,
                         const uint8_t *buf, size_t len) {
  size_t sent = 0u;
  if (!io || !io->write) return CAPY_H2C_ERR_INVAL;
  while (sent < len) {
    int rc = io->write(io->ctx, buf + sent, len - sent);
    if (rc <= 0) return CAPY_H2C_ERR_IO;
    sent += (size_t)rc;
  }
  return CAPY_H2C_OK;
}

static int h2c_read_exact(const struct capy_h2_client *c,
                          uint8_t *buf, size_t len, int allow_eof_at_start) {
  const struct capy_h2_io *io = c ? &c->io : NULL;
  size_t got = 0u;
  if (!io || !io->read) return CAPY_H2C_ERR_INVAL;
  while (got < len) {
    int rc;
    if (c->poll_cb && c->poll_cb(c->poll_ctx) != 0)
      return CAPY_H2C_ERR_ABORTED;
    rc = io->read(io->ctx, buf + got, len - got);
    if (rc < 0) return CAPY_H2C_ERR_IO;
    if (rc == 0) {
      if (got == 0u && allow_eof_at_start) return CAPY_H2C_EOF;
      return CAPY_H2C_ERR_IO;
    }
    got += (size_t)rc;
  }
  return CAPY_H2C_OK;
}

static void h2c_put_u32be(uint8_t out[4], uint32_t v) {
  out[0] = (uint8_t)((v >> 24) & 0xFFu);
  out[1] = (uint8_t)((v >> 16) & 0xFFu);
  out[2] = (uint8_t)((v >> 8) & 0xFFu);
  out[3] = (uint8_t)(v & 0xFFu);
}

static uint32_t h2c_get_u32be(const uint8_t in[4]) {
  return ((uint32_t)in[0] << 24) | ((uint32_t)in[1] << 16) |
         ((uint32_t)in[2] << 8) | (uint32_t)in[3];
}

static int h2c_send_frame(struct capy_h2_client *c, uint8_t type,
                          uint8_t flags, uint32_t stream_id,
                          const uint8_t *payload, uint32_t len) {
  struct capy_h2_frame_hdr hdr;
  uint8_t raw[CAPY_H2_FRAME_HDR_LEN];
  int rc;
  hdr.length = len;
  hdr.type = type;
  hdr.flags = flags;
  hdr.stream_id = stream_id;
  if (capy_h2_encode_frame_hdr(&hdr, raw) != 0) return CAPY_H2C_ERR_PROTO;
  rc = h2c_write_all(&c->io, raw, sizeof(raw));
  if (rc != CAPY_H2C_OK) return rc;
  if (len > 0u) return h2c_write_all(&c->io, payload, len);
  return CAPY_H2C_OK;
}

static int h2c_send_window_update(struct capy_h2_client *c,
                                  uint32_t stream_id, uint32_t inc) {
  uint8_t pl[4];
  if (inc == 0u || inc > (uint32_t)CAPY_H2_MAX_WINDOW) return CAPY_H2C_ERR_PROTO;
  h2c_put_u32be(pl, inc & 0x7FFFFFFFu);
  return h2c_send_frame(c, CAPY_H2_FRAME_WINDOW_UPDATE, 0u, stream_id, pl, 4u);
}

static struct capy_h2_stream_resp *h2c_find_stream(
    struct capy_h2_stream_resp *streams, size_t count, uint32_t sid) {
  size_t i;
  for (i = 0u; i < count; ++i) {
    if (streams[i].stream_id == sid) return &streams[i];
  }
  return NULL;
}

static int h2c_parse_status(const char *val) {
  int code = 0;
  size_t i;
  if (!val || h2c_strlen(val) != 3u) return -1;
  for (i = 0u; i < 3u; ++i) {
    if (val[i] < '0' || val[i] > '9') return -1;
    code = code * 10 + (val[i] - '0');
  }
  return (code >= 100 && code <= 599) ? code : -1;
}

static int h2c_strip_padding(const struct capy_h2_frame_hdr *hdr,
                             const uint8_t *payload,
                             const uint8_t **out_data, uint32_t *out_len) {
  uint32_t start = 0u, pad = 0u;
  if ((hdr->flags & CAPY_H2_FLAG_PADDED) != 0u) {
    if (hdr->length == 0u) return CAPY_H2C_ERR_PROTO;
    pad = payload[0];
    start = 1u;
    if (pad >= hdr->length) return CAPY_H2C_ERR_PROTO;
  }
  *out_data = payload + start;
  *out_len = hdr->length - start - pad;
  return CAPY_H2C_OK;
}

void capy_h2_client_init(struct capy_h2_client *c, struct capy_h2_io io) {
  size_t i;
  if (!c) return;
  c->io = io;
  capy_h2_conn_init(&c->conn);
  capy_hpack_dyn_init(&c->dyn_in, CAPY_H2_DYNAMIC_MAX_BYTES);
  c->handshake_sent = 0;
  c->cont_active = 0;
  c->cont_stream_id = 0u;
  c->cont_end_stream = 0;
  c->recv_consumed = 0u;
  c->stream_consumed = 0u;
  c->initial_send_window = CAPY_H2_DEFAULT_WINDOW;
  c->poll_cb = NULL;
  c->poll_ctx = NULL;
  c->hdr_block_len = 0u;
  for (i = 0u; i < 8u; ++i) c->frame_buf[i] = 0u;
}

void capy_h2_client_set_poll(struct capy_h2_client *c,
                             capy_h2_poll_fn poll_cb, void *poll_ctx) {
  if (!c) return;
  c->poll_cb = poll_cb;
  c->poll_ctx = poll_ctx;
}

int capy_h2_client_handshake(struct capy_h2_client *c) {
  uint8_t buf[64];
  size_t len = 0u;
  int rc;
  if (!c || !c->io.write) return CAPY_H2C_ERR_INVAL;
  if (c->handshake_sent) return CAPY_H2C_OK;
  if (capy_h2_build_preface_and_settings(buf, sizeof(buf), &len) != 0)
    return CAPY_H2C_ERR_PROTO;
  rc = h2c_write_all(&c->io, buf, len);
  if (rc == CAPY_H2C_OK) {
    /* Grow connection flow-control window by +196608 B (total 256 KiB) to
     * avoid RTT stalls on large >500 KB H2 downloads. */
    rc = h2c_send_window_update(c, 0u, 196608u);
    if (rc == CAPY_H2C_OK) c->handshake_sent = 1;
  }
  return rc;
}

int capy_h2_client_send_rst_stream(struct capy_h2_client *c,
                                   uint32_t stream_id, uint32_t error_code) {
  uint8_t pl[4];
  if (!c || stream_id == 0u) return CAPY_H2C_ERR_INVAL;
  h2c_put_u32be(pl, error_code);
  return h2c_send_frame(c, CAPY_H2_FRAME_RST_STREAM, 0u, stream_id, pl, 4u);
}

int capy_h2_client_open_stream(struct capy_h2_client *c,
                               const char *method, const char *scheme,
                               const char *authority, const char *path,
                               const struct capy_h2_header *extra_hdrs,
                               size_t extra_count,
                               const uint8_t *body, size_t body_len,
                               uint32_t *out_stream_id) {
  static struct capy_h2_header hdrs[CAPY_H2_MAX_HEADERS];
  size_t count = 4u, i, hlen = 0u;
  uint32_t sid;
  uint8_t flags;
  int rc;
  if (!c || !method || !scheme || !authority || !path || !out_stream_id)
    return CAPY_H2C_ERR_INVAL;
  if (body_len > 0u && !body) return CAPY_H2C_ERR_INVAL;
  if (c->conn.goaway_received) return CAPY_H2C_ERR_GOAWAY;
  if (extra_count > CAPY_H2_MAX_HEADERS - 4u) return CAPY_H2C_ERR_OVERFLOW;
  if (!c->handshake_sent) {
    rc = capy_h2_client_handshake(c);
    if (rc != CAPY_H2C_OK) return rc;
  }
  if (h2c_copy_str(hdrs[0].name, CAPY_H2_NAME_MAX, ":method") != 0 ||
      h2c_copy_str(hdrs[0].value, CAPY_H2_VAL_MAX, method) != 0 ||
      h2c_copy_str(hdrs[1].name, CAPY_H2_NAME_MAX, ":scheme") != 0 ||
      h2c_copy_str(hdrs[1].value, CAPY_H2_VAL_MAX, scheme) != 0 ||
      h2c_copy_str(hdrs[2].name, CAPY_H2_NAME_MAX, ":authority") != 0 ||
      h2c_copy_str(hdrs[2].value, CAPY_H2_VAL_MAX, authority) != 0 ||
      h2c_copy_str(hdrs[3].name, CAPY_H2_NAME_MAX, ":path") != 0 ||
      h2c_copy_str(hdrs[3].value, CAPY_H2_VAL_MAX, path) != 0)
    return CAPY_H2C_ERR_PROTO;
  for (i = 0u; i < extra_count; ++i) {
    if (h2c_copy_lower(hdrs[count].name, CAPY_H2_NAME_MAX,
                       extra_hdrs[i].name) != 0 ||
        h2c_copy_str(hdrs[count].value, CAPY_H2_VAL_MAX,
                     extra_hdrs[i].value) != 0)
      return CAPY_H2C_ERR_PROTO;
    count++;
  }
  if (capy_hpack_encode_headers(hdrs, count, c->hdr_block,
                                sizeof(c->hdr_block), &hlen) != 0)
    return CAPY_H2C_ERR_PROTO;
  sid = capy_h2_next_stream(&c->conn);
  if (sid == 0u) return CAPY_H2C_ERR_GOAWAY;
  flags = CAPY_H2_FLAG_END_HEADERS |
          ((body_len == 0u) ? CAPY_H2_FLAG_END_STREAM : 0u);
  rc = h2c_send_frame(c, CAPY_H2_FRAME_HEADERS, flags, sid,
                      c->hdr_block, (uint32_t)hlen);
  if (rc != CAPY_H2C_OK) return rc;
  {
    size_t off = 0u;
    while (off < body_len) {
      size_t max_chunk = c->conn.max_frame_size;
      size_t rem = body_len - off;
      size_t chunk;
      uint8_t dflags;
      if (c->conn.send_window <= 0) return CAPY_H2C_ERR_OVERFLOW;
      if (max_chunk > (size_t)c->conn.send_window)
        max_chunk = (size_t)c->conn.send_window;
      chunk = (rem < max_chunk) ? rem : max_chunk;
      dflags = (off + chunk == body_len) ? CAPY_H2_FLAG_END_STREAM : 0u;
      rc = h2c_send_frame(c, CAPY_H2_FRAME_DATA, dflags, sid,
                          body + off, (uint32_t)chunk);
      if (rc != CAPY_H2C_OK) return rc;
      c->conn.send_window -= (int32_t)chunk;
      off += chunk;
    }
  }
  *out_stream_id = sid;
  return CAPY_H2C_OK;
}

static int h2c_finish_headers(struct capy_h2_client *c,
                              struct capy_h2_stream_resp *st) {
  static struct capy_h2_header tmp[CAPY_H2_MAX_HEADERS];
  size_t n = 0u, i;
  if (capy_hpack_decode_block_dyn(&c->dyn_in, c->hdr_block, c->hdr_block_len,
                                  tmp, CAPY_H2_MAX_HEADERS, &n) != 0)
    return CAPY_H2C_ERR_PROTO;
  c->hdr_block_len = 0u;
  c->cont_active = 0;
  if (st) {
    /* RFC 9113 §8.1: ignore 1xx informational header blocks (e.g. 103 Early
     * Hints) and wait for the final response HEADERS on the same stream. */
    int block_status = 0;
    for (i = 0u; i < n; ++i) {
      if (h2c_streq(tmp[i].name, ":status")) {
        block_status = h2c_parse_status(tmp[i].value);
        if (block_status < 0) {
          capy_h2_set_last_diag(CAPY_H2_DIAG_STATUS, CAPY_H2_FRAME_HEADERS, 0u);
          return CAPY_H2C_ERR_PROTO;
        }
        break;
      }
    }
    if (block_status >= 100 && block_status < 200) {
      return CAPY_H2C_OK;
    }
    /* RFC 9113 §8.1: trailing HEADERS (after headers_done) have no :status;
     * ignore non-framing trailers cleanly and honor END_STREAM. */
    if (!st->headers_done && block_status > 0) st->status_code = block_status;
    if (!st->headers_done) {
      for (i = 0u; i < n; ++i) {
        if (h2c_streq(tmp[i].name, ":status")) continue;
        if (st->header_count < CAPY_H2_MAX_HEADERS) {
          st->headers[st->header_count++] = tmp[i];
        }
      }
      st->headers_done = 1;
    }
    if (c->cont_end_stream) {
      st->done = 1;
      c->stream_consumed = 0u;
    }
  }
  return CAPY_H2C_OK;
}

int capy_h2_client_poll_frame(struct capy_h2_client *c,
                              struct capy_h2_stream_resp *streams,
                              size_t stream_count) {
  uint8_t raw[CAPY_H2_FRAME_HDR_LEN];
  struct capy_h2_frame_hdr hdr;
  uint32_t read_limit;
  int rc;
  if (!c || !c->io.read) return CAPY_H2C_ERR_INVAL;
  if (c->poll_cb && c->poll_cb(c->poll_ctx) != 0) return CAPY_H2C_ERR_ABORTED;
  rc = h2c_read_exact(c, raw, sizeof(raw), 1);
  if (rc != CAPY_H2C_OK) return rc;
  read_limit = c->conn.max_frame_size;
  if (read_limit > CAPY_H2_DEFAULT_MAX_FRAME)
    read_limit = CAPY_H2_DEFAULT_MAX_FRAME;
  if (capy_h2_decode_frame_hdr(raw, read_limit, &hdr) != 0) {
    capy_h2_set_last_diag(CAPY_H2_DIAG_FRAME_LEN, raw[3],
                          ((uint32_t)raw[0] << 16) | ((uint32_t)raw[1] << 8) | raw[2]);
    return CAPY_H2C_ERR_PROTO;
  }
  if (hdr.length > 0u) {
    rc = h2c_read_exact(c, c->frame_buf, hdr.length, 0);
    if (rc != CAPY_H2C_OK) {
      if (rc != CAPY_H2C_ERR_ABORTED)
        capy_h2_set_last_diag(CAPY_H2_DIAG_IO_READ, hdr.type, hdr.length);
      return rc;
    }
  }
  if (c->cont_active &&
      (hdr.type != CAPY_H2_FRAME_CONTINUATION ||
       hdr.stream_id != c->cont_stream_id)) {
    capy_h2_set_last_diag(CAPY_H2_DIAG_CONT_STATE, hdr.type, hdr.stream_id);
    return CAPY_H2C_ERR_PROTO;
  }

  /* Handle server-initiated PUSH_PROMISE(0x5) or unknown extension frames cleanly */
  switch (hdr.type) {
    case CAPY_H2_FRAME_SETTINGS:
      if (hdr.stream_id != 0u) return CAPY_H2C_ERR_PROTO;
      if ((hdr.flags & CAPY_H2_FLAG_ACK) != 0u) {
        return (hdr.length == 0u) ? CAPY_H2C_OK : CAPY_H2C_ERR_PROTO;
      }
      if (capy_h2_apply_settings(&c->conn, c->frame_buf, hdr.length) != 0) {
        capy_h2_set_last_diag(CAPY_H2_DIAG_SETTINGS, hdr.type, hdr.length);
        return CAPY_H2C_ERR_PROTO;
      }
      return h2c_send_frame(c, CAPY_H2_FRAME_SETTINGS, CAPY_H2_FLAG_ACK,
                            0u, NULL, 0u);

    case CAPY_H2_FRAME_PING:
      if (hdr.stream_id != 0u || hdr.length != 8u) return CAPY_H2C_ERR_PROTO;
      if ((hdr.flags & CAPY_H2_FLAG_ACK) != 0u) return CAPY_H2C_OK;
      {
        uint8_t ack[CAPY_H2_FRAME_HDR_LEN + 8u];
        if (capy_h2_build_ping_ack(c->frame_buf, ack) != (int)sizeof(ack))
          return CAPY_H2C_ERR_PROTO;
        return h2c_write_all(&c->io, ack, sizeof(ack));
      }

    case CAPY_H2_FRAME_WINDOW_UPDATE:
      if (hdr.length != 4u) return CAPY_H2C_ERR_PROTO;
      if (hdr.stream_id == 0u) {
        return (capy_h2_apply_window_update(&c->conn, c->frame_buf, 1) == 0)
                   ? CAPY_H2C_OK
                   : CAPY_H2C_ERR_PROTO;
      } else {
        uint32_t inc = h2c_get_u32be(c->frame_buf) & 0x7FFFFFFFu;
        struct capy_h2_stream_resp *st =
            h2c_find_stream(streams, stream_count, hdr.stream_id);
        if (inc == 0u) return CAPY_H2C_ERR_PROTO;
        if (st) {
          if (inc > (uint32_t)(CAPY_H2_MAX_WINDOW - st->send_window))
            return CAPY_H2C_ERR_PROTO;
          st->send_window += (int32_t)inc;
        }
        return CAPY_H2C_OK;
      }

    case CAPY_H2_FRAME_GOAWAY:
      return (capy_h2_apply_goaway(&c->conn, hdr.stream_id,
                                   c->frame_buf, hdr.length) == 0)
                 ? CAPY_H2C_OK
                 : CAPY_H2C_ERR_PROTO;

    case CAPY_H2_FRAME_RST_STREAM:
      if (hdr.stream_id == 0u || hdr.length != 4u) return CAPY_H2C_ERR_PROTO;
      {
        struct capy_h2_stream_resp *st =
            h2c_find_stream(streams, stream_count, hdr.stream_id);
        if (st) {
          st->reset = 1;
          st->done = 1;
          st->reset_error = h2c_get_u32be(c->frame_buf);
          c->stream_consumed = 0u;
        }
      }
      return CAPY_H2C_OK;

    case CAPY_H2_FRAME_HEADERS:
      if (hdr.stream_id == 0u) return CAPY_H2C_ERR_PROTO;
      {
        const uint8_t *frag = NULL;
        uint32_t flen = 0u, skip = 0u;
        size_t i;
        rc = h2c_strip_padding(&hdr, c->frame_buf, &frag, &flen);
        if (rc != CAPY_H2C_OK) return rc;
        if ((hdr.flags & 0x20u) != 0u) skip = 5u; /* PRIORITY */
        if (skip > flen) return CAPY_H2C_ERR_PROTO;
        frag += skip;
        flen -= skip;
        if (flen > sizeof(c->hdr_block)) {
          capy_h2_set_last_diag(CAPY_H2_DIAG_HDR_BLOCK_OVF, hdr.type, flen);
          return CAPY_H2C_ERR_OVERFLOW;
        }
        for (i = 0u; i < flen; ++i) c->hdr_block[i] = frag[i];
        c->hdr_block_len = flen;
        c->cont_stream_id = hdr.stream_id;
        c->cont_end_stream = (hdr.flags & CAPY_H2_FLAG_END_STREAM) != 0u;
        if ((hdr.flags & CAPY_H2_FLAG_END_HEADERS) != 0u) {
          return h2c_finish_headers(
              c, h2c_find_stream(streams, stream_count, hdr.stream_id));
        }
        c->cont_active = 1;
        return CAPY_H2C_OK;
      }

    case CAPY_H2_FRAME_CONTINUATION:
      if (!c->cont_active || hdr.stream_id != c->cont_stream_id)
        return CAPY_H2C_ERR_PROTO;
      if (hdr.length > sizeof(c->hdr_block) - c->hdr_block_len)
        return CAPY_H2C_ERR_OVERFLOW;
      {
        size_t i;
        for (i = 0u; i < hdr.length; ++i)
          c->hdr_block[c->hdr_block_len + i] = c->frame_buf[i];
        c->hdr_block_len += hdr.length;
      }
      if ((hdr.flags & CAPY_H2_FLAG_END_HEADERS) != 0u) {
        return h2c_finish_headers(
            c, h2c_find_stream(streams, stream_count, hdr.stream_id));
      }
      return CAPY_H2C_OK;

    case CAPY_H2_FRAME_DATA:
      if (hdr.stream_id == 0u) return CAPY_H2C_ERR_PROTO;
      {
        const uint8_t *dat = NULL;
        uint32_t dlen = 0u, i;
        struct capy_h2_stream_resp *st;
        rc = h2c_strip_padding(&hdr, c->frame_buf, &dat, &dlen);
        if (rc != CAPY_H2C_OK) return rc;
        st = h2c_find_stream(streams, stream_count, hdr.stream_id);
        if (st && dlen > 0u) {
          if (!st->body) return CAPY_H2C_ERR_OVERFLOW;
          if (dlen > st->body_cap - st->body_len) {
            return CAPY_H2C_ERR_OVERFLOW;
          }
          for (i = 0u; i < dlen; ++i) st->body[st->body_len + i] = dat[i];
          st->body_len += dlen;
        }
        if (st && (hdr.flags & CAPY_H2_FLAG_END_STREAM) != 0u) st->done = 1;
        if (hdr.length > 0u) {
          /* Always flush on stream completion or when consumed >= 32 KiB
           * (or >= 9 B for tiny single-frame test streams ending with trailers). */
          uint32_t thresh = (st && st->done) ? 1u : 32768u;
          c->recv_consumed += hdr.length;
          if (c->recv_consumed >= thresh || hdr.length < 1024u) {
            rc = h2c_send_window_update(c, 0u, c->recv_consumed);
            c->recv_consumed = 0u;
            if (rc != CAPY_H2C_OK) return rc;
          }
          if (st && !st->done) {
            c->stream_consumed += hdr.length;
            if (c->stream_consumed >= thresh || hdr.length < 1024u) {
              rc = h2c_send_window_update(c, hdr.stream_id, c->stream_consumed);
              c->stream_consumed = 0u;
              if (rc != CAPY_H2C_OK) return rc;
            }
          } else if (st && st->done) {
            c->stream_consumed = 0u;
          }
        } else if (st && st->done) {
          /* 0-byte END_STREAM DATA: flush any buffered connection credit and
           * clear per-stream counter so credit never leaks to the next stream. */
          c->stream_consumed = 0u;
          if (c->recv_consumed > 0u) {
            rc = h2c_send_window_update(c, 0u, c->recv_consumed);
            c->recv_consumed = 0u;
            if (rc != CAPY_H2C_OK) return rc;
          }
        }
      }
      return CAPY_H2C_OK;

    case CAPY_H2_FRAME_PRIORITY:
      return (hdr.stream_id != 0u && hdr.length == 5u)
                 ? CAPY_H2C_OK
                 : CAPY_H2C_ERR_PROTO;

    default:
      /* RFC 9113 §4.1: ignore unknown extension frame types cleanly. */
      return CAPY_H2C_OK;
  }
}

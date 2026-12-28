/*
 * userland/lib/capylibc-tls/capy_tls13_rec.c
 *
 * Wave 9a: RFC 8446 §5 TLS 1.3 AEAD record layer (AES-128-GCM, AES-256-GCM,
 * ChaCha20-Poly1305) reusing BearSSL primitives and bearssl_iobuf. Fail-closed
 * on bad tag, bad outer/inner type, sequence exhaustion, or fatal alert.
 */
#include "capy_tls13_internal.h"

static br_poly1305_run t13_poly_impl(void) {
  br_poly1305_run p = br_poly1305_ctmulq_get();
  return p ? p : br_poly1305_ctmul_run;
}

int capy_t13_read_exact(struct capy_t13_state *st, uint8_t *buf, size_t len) {
  size_t got = 0u;
  if (!st || !st->io.read) return CAPY_T13_ERR_INVAL;
  while (got < len) {
    int n = st->io.read(st->io.ctx, buf + got, len - got);
    if (n <= 0) return CAPY_T13_ERR_IO;
    got += (size_t)n;
  }
  return CAPY_T13_OK;
}

int capy_t13_write_all(struct capy_t13_state *st,
                       const uint8_t *buf, size_t len) {
  size_t sent = 0u;
  if (!st || !st->io.write) return CAPY_T13_ERR_INVAL;
  while (sent < len) {
    int n = st->io.write(st->io.ctx, buf + sent, len - sent);
    if (n <= 0) return CAPY_T13_ERR_IO;
    sent += (size_t)n;
  }
  return CAPY_T13_OK;
}

int capy_t13_rec_write_plain(struct capy_t13_state *st, uint8_t ct,
                             const uint8_t *data, size_t len) {
  uint8_t hdr[5];
  int rc;
  if (len > CAPY_T13_MAX_PLAINTEXT) return CAPY_T13_ERR_INVAL;
  hdr[0] = ct;
  hdr[1] = 0x03u;
  hdr[2] = (ct == CAPY_T13_CT_HANDSHAKE && !st->handshake_done) ? 0x01u : 0x03u;
  capy_t13_put16(hdr + 3, (uint16_t)len);
  rc = capy_t13_write_all(st, hdr, 5u);
  if (rc != CAPY_T13_OK || len == 0u) return rc;
  return capy_t13_write_all(st, data, len);
}

int capy_t13_rec_write_enc(struct capy_t13_state *st, uint8_t inner_ct,
                           const uint8_t *data, size_t len) {
  uint8_t nonce[CAPY_T13_IV_LEN];
  uint8_t tag[CAPY_T13_TAG_LEN];
  uint8_t *rec = st->rec_buf;
  size_t plen, rlen, i;

  if (!st || !st->tx.active || len > CAPY_T13_MAX_PLAINTEXT)
    return CAPY_T13_ERR_INVAL;
  if (st->tx.seq == 0xFFFFFFFFFFFFFFFFULL) return CAPY_T13_ERR_PROTO;
  plen = len + 1u; /* payload || inner content type */
  rlen = plen + CAPY_T13_TAG_LEN;
  if (5u + rlen > CAPY_T13_RX_SPLIT) return CAPY_T13_ERR_INVAL;

  rec[0] = CAPY_T13_CT_APPDATA;
  rec[1] = 0x03u;
  rec[2] = 0x03u;
  capy_t13_put16(rec + 3, (uint16_t)rlen);
  for (i = 0u; i < len; ++i) rec[5u + i] = data[i];
  rec[5u + len] = inner_ct;

  capy_t13_make_nonce(st->tx.iv, st->tx.seq++, nonce);
  if (st->is_chacha) {
    t13_poly_impl()(st->tx.key, nonce, rec + 5u, plen, rec, 5u, tag,
                    br_chacha20_ct_run, 1);
  } else {
    br_gcm_reset(&st->tx.gcm, nonce, CAPY_T13_IV_LEN);
    br_gcm_aad_inject(&st->tx.gcm, rec, 5u);
    br_gcm_flip(&st->tx.gcm);
    br_gcm_run(&st->tx.gcm, 1, rec + 5u, plen);
    br_gcm_get_tag(&st->tx.gcm, tag);
  }
  for (i = 0u; i < CAPY_T13_TAG_LEN; ++i) rec[5u + plen + i] = tag[i];
  capy_t13_zero(nonce, sizeof(nonce));
  return capy_t13_write_all(st, rec, 5u + rlen);
}

int capy_t13_rec_read(struct capy_t13_state *st, uint8_t *out_ct,
                      uint8_t *out_buf, size_t out_cap, size_t *out_len) {
  uint8_t hdr[5];
  uint8_t nonce[CAPY_T13_IV_LEN];
  int rc;
  size_t rlen, plen, i;

  for (;;) {
    rc = capy_t13_read_exact(st, hdr, 5u);
    if (rc != CAPY_T13_OK) return rc;
    rlen = (size_t)capy_t13_get16(hdr + 3);
    if (hdr[1] != 0x03u || (hdr[2] != 0x03u && hdr[2] != 0x01u))
      return CAPY_T13_ERR_PROTO;
    /* RFC 8446 §5: middlebox compatibility ChangeCipherSpec(20) {0x01}. */
    if (hdr[0] == CAPY_T13_CT_CCS) {
      uint8_t ccs = 0u;
      if (st->handshake_done || rlen != 1u) return CAPY_T13_ERR_PROTO;
      rc = capy_t13_read_exact(st, &ccs, 1u);
      if (rc != CAPY_T13_OK || ccs != 0x01u) return CAPY_T13_ERR_PROTO;
      continue;
    }
    break;
  }

  if (!st->rx.active) {
    if (hdr[0] == CAPY_T13_CT_ALERT) {
      uint8_t al[2];
      if (rlen != 2u || capy_t13_read_exact(st, al, 2u) != CAPY_T13_OK)
        return CAPY_T13_ERR_PROTO;
      return CAPY_T13_ERR_ALERT;
    }
    if (rlen > CAPY_T13_MAX_PLAINTEXT || rlen > out_cap)
      return CAPY_T13_ERR_PROTO;
    rc = capy_t13_read_exact(st, out_buf, rlen);
    if (rc != CAPY_T13_OK) return rc;
    *out_ct = hdr[0];
    *out_len = rlen;
    return CAPY_T13_OK;
  }

  /* Encrypted TLS 1.3 record: outer type MUST be application_data(23). */
  if (hdr[0] != CAPY_T13_CT_APPDATA || hdr[2] != 0x03u)
    return CAPY_T13_ERR_PROTO;
  if (rlen < CAPY_T13_TAG_LEN + 1u || rlen > CAPY_T13_MAX_INNER + CAPY_T13_TAG_LEN)
    return CAPY_T13_ERR_PROTO;
  if (st->rx.seq == 0xFFFFFFFFFFFFFFFFULL) return CAPY_T13_ERR_PROTO;
  if (5u + rlen > CAPY_T13_RX_SPLIT) return CAPY_T13_ERR_PROTO;

  for (i = 0u; i < 5u; ++i) st->rec_buf[i] = hdr[i];
  rc = capy_t13_read_exact(st, st->rec_buf + 5u, rlen);
  if (rc != CAPY_T13_OK) return rc;

  plen = rlen - CAPY_T13_TAG_LEN;
  capy_t13_make_nonce(st->rx.iv, st->rx.seq++, nonce);
  if (st->is_chacha) {
    uint8_t tag[CAPY_T13_TAG_LEN];
    t13_poly_impl()(st->rx.key, nonce, st->rec_buf + 5u, plen, st->rec_buf, 5u,
                    tag, br_chacha20_ct_run, 0);
    if (!capy_t13_ct_eq(tag, st->rec_buf + 5u + plen, CAPY_T13_TAG_LEN)) {
      capy_t13_zero(st->rec_buf + 5u, plen);
      capy_t13_zero(nonce, sizeof(nonce));
      st->fatal_err = 1;
      return CAPY_T13_ERR_PROTO;
    }
  } else {
    br_gcm_reset(&st->rx.gcm, nonce, CAPY_T13_IV_LEN);
    br_gcm_aad_inject(&st->rx.gcm, st->rec_buf, 5u);
    br_gcm_flip(&st->rx.gcm);
    br_gcm_run(&st->rx.gcm, 0, st->rec_buf + 5u, plen);
    if (!br_gcm_check_tag(&st->rx.gcm, st->rec_buf + 5u + plen)) {
      capy_t13_zero(st->rec_buf + 5u, plen);
      capy_t13_zero(nonce, sizeof(nonce));
      st->fatal_err = 1;
      return CAPY_T13_ERR_PROTO;
    }
  }
  capy_t13_zero(nonce, sizeof(nonce));

  /* Strip trailing zero padding to recover inner content type (RFC 8446 §5.4). */
  while (plen > 0u && st->rec_buf[5u + plen - 1u] == 0u) plen--;
  if (plen == 0u) {
    st->fatal_err = 1;
    return CAPY_T13_ERR_PROTO;
  }
  *out_ct = st->rec_buf[5u + plen - 1u];
  plen--;
  if (plen > CAPY_T13_MAX_PLAINTEXT || plen > out_cap) {
    st->fatal_err = 1;
    return CAPY_T13_ERR_PROTO;
  }
  for (i = 0u; i < plen; ++i) out_buf[i] = st->rec_buf[5u + i];
  *out_len = plen;
  return CAPY_T13_OK;
}

void capy_t13_send_alert(struct capy_t13_state *st, uint8_t level, uint8_t desc) {
  uint8_t al[2] = { level, desc };
  if (!st) return;
  if (st->tx.active) (void)capy_t13_rec_write_enc(st, CAPY_T13_CT_ALERT, al, 2u);
  else (void)capy_t13_rec_write_plain(st, CAPY_T13_CT_ALERT, al, 2u);
}

static int t13_handle_post_hs(struct capy_t13_state *st,
                              const uint8_t *msg, size_t len) {
  size_t off = 0u;
  while (off + 4u <= len) {
    uint8_t ht = msg[off];
    uint32_t hl = capy_t13_get24(msg + off + 1u);
    if (off + 4u + hl > len) return CAPY_T13_ERR_PROTO;
    if (ht == CAPY_T13_HS_NEW_SESSION_TICKET) {
      /* Post-handshake ticket accepted & ignored (stateless client). */
    } else if (ht == CAPY_T13_HS_KEY_UPDATE) {
      uint8_t req;
      if (hl != 1u) return CAPY_T13_ERR_PROTO;
      req = msg[off + 4u];
      if (req > 1u) return CAPY_T13_ERR_PROTO;
      capy_t13_ratchet_secret(st, &st->rx);
      if (req == 1u) {
        uint8_t ku[5] = { CAPY_T13_HS_KEY_UPDATE, 0u, 0u, 1u, 0u };
        int rc = capy_t13_rec_write_enc(st, CAPY_T13_CT_HANDSHAKE, ku, 5u);
        if (rc != CAPY_T13_OK) return rc;
        capy_t13_ratchet_secret(st, &st->tx);
      }
    } else {
      return CAPY_T13_ERR_PROTO;
    }
    off += 4u + hl;
  }
  return (off == len) ? CAPY_T13_OK : CAPY_T13_ERR_PROTO;
}

int capy_t13_send_app(struct capy_t13_state *st, const void *data, size_t len) {
  const uint8_t *p = (const uint8_t *)data;
  size_t sent = 0u;
  if (!st || !st->handshake_done || st->fatal_err) return -1;
  while (sent < len) {
    size_t chunk = len - sent;
    int rc;
    if (chunk > CAPY_T13_MAX_PLAINTEXT) chunk = CAPY_T13_MAX_PLAINTEXT;
    rc = capy_t13_rec_write_enc(st, CAPY_T13_CT_APPDATA, p + sent, chunk);
    if (rc != CAPY_T13_OK) {
      st->fatal_err = 1;
      return -1;
    }
    sent += chunk;
  }
  return (int)sent;
}

int capy_t13_recv_app(struct capy_t13_state *st, void *buf, size_t len) {
  uint8_t *dst = (uint8_t *)buf;
  size_t n, i;
  if (!st || !st->handshake_done || st->fatal_err) return -1;
  if (st->app_off < st->app_len) {
    n = st->app_len - st->app_off;
    if (n > len) n = len;
    for (i = 0u; i < n; ++i) dst[i] = st->app_buf[st->app_off + i];
    st->app_off += n;
    return (int)n;
  }
  if (st->peer_closed) return 0;

  for (;;) {
    uint8_t ct = 0u;
    size_t rlen = 0u;
    int rc = capy_t13_rec_read(st, &ct, st->app_buf, st->app_buf_cap, &rlen);
    if (rc != CAPY_T13_OK) {
      st->fatal_err = 1;
      return -1;
    }
    if (ct == CAPY_T13_CT_APPDATA) {
      if (rlen == 0u) continue;
      st->app_off = 0u;
      st->app_len = rlen;
      n = (rlen < len) ? rlen : len;
      for (i = 0u; i < n; ++i) dst[i] = st->app_buf[i];
      st->app_off = n;
      return (int)n;
    }
    if (ct == CAPY_T13_CT_HANDSHAKE) {
      /* Post-handshake KeyUpdate / NewSessionTicket (reassemble across records). */
      size_t have = rlen, off = 0u;
      if (have == 0u) {
        st->fatal_err = 1;
        return -1;
      }
      while (off < have) {
        uint32_t hl;
        while (have - off < 4u) {
          uint8_t nct = 0u;
          size_t more = 0u;
          if (have >= st->app_buf_cap) {
            st->fatal_err = 1;
            return -1;
          }
          rc = capy_t13_rec_read(st, &nct, st->app_buf + have,
                                 st->app_buf_cap - have, &more);
          if (rc != CAPY_T13_OK || nct != CAPY_T13_CT_HANDSHAKE || more == 0u) {
            st->fatal_err = 1;
            return -1;
          }
          have += more;
        }
        hl = capy_t13_get24(st->app_buf + off + 1u);
        if (st->app_buf_cap < 4u || (size_t)hl > st->app_buf_cap - 4u ||
            (size_t)hl > st->app_buf_cap - 4u - off) {
          st->fatal_err = 1;
          return -1;
        }
        while (have - off < 4u + (size_t)hl) {
          uint8_t nct = 0u;
          size_t more = 0u;
          rc = capy_t13_rec_read(st, &nct, st->app_buf + have,
                                 st->app_buf_cap - have, &more);
          if (rc != CAPY_T13_OK || nct != CAPY_T13_CT_HANDSHAKE || more == 0u) {
            st->fatal_err = 1;
            return -1;
          }
          have += more;
        }
        off += 4u + (size_t)hl;
      }
      rc = t13_handle_post_hs(st, st->app_buf, have);
      if (rc != CAPY_T13_OK) {
        st->fatal_err = 1;
        return -1;
      }
      continue;
    }
    if (ct == CAPY_T13_CT_ALERT) {
      if (rlen == 2u && st->app_buf[1] == 0u) {
        st->peer_closed = 1;
        return 0; /* clean close_notify -> EOF */
      }
      st->fatal_err = 1;
      return -1;
    }
    st->fatal_err = 1;
    return -1;
  }
}

int capy_t13_close(struct capy_t13_state *st) {
  if (!st) return -1;
  if (st->handshake_done && !st->fatal_err) {
    capy_t13_send_alert(st, 1u, 0u); /* warning, close_notify */
  }
  st->peer_closed = 1;
  st->handshake_done = 0;
  return 0;
}

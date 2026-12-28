/*
 * userland/lib/capylibc-tls/capy_tls13_hs.c
 *
 * Wave 9a: RFC 8446 TLS 1.3 client handshake reusing BearSSL constant-time
 * X25519/P-256, RSA-PSS, ECDSA-ASN1, and br_x509_minimal_context validation.
 * Fail-closed on cert, signature, Finished, downgrade sentinel, or alert error.
 */
#include "capy_tls13_internal.h"

/* RFC 8446 §4.1.3 HelloRetryRequest magic random */
static const uint8_t k_hrr_random[32] = {
  0xCF,0x21,0xAD,0x74,0xE5,0x9A,0x61,0x11,0xBE,0x1D,0x8C,0x02,0x1E,0x65,0xB8,0x91,
  0xC2,0xA2,0x11,0x16,0x7A,0xBB,0x8C,0x5E,0x07,0x9E,0x09,0xE2,0xC8,0xA8,0x33,0x9C
};
static const uint8_t k_dng_12[8] = { 'D','O','W','N','G','R','D',0x01 };
static const uint8_t k_dng_11[8] = { 'D','O','W','N','G','R','D',0x00 };

static const br_ec_impl *t13_x25519_impl(void) {
  const br_ec_impl *p = br_ec_c25519_m62_get();
  return p ? p : &br_ec_c25519_i31;
}

static const br_ec_impl *t13_p256_impl(void) {
  const br_ec_impl *p = br_ec_p256_m62_get();
  return p ? p : &br_ec_prime_i31;
}

static size_t t13_str_len(const char *s) {
  size_t n = 0u;
  while (s && s[n]) n++;
  return n;
}

static int t13_be_lt(const uint8_t *a, const uint8_t *b, size_t n) {
  size_t i;
  for (i = 0u; i < n; ++i) {
    if (a[i] < b[i]) return 1;
    if (a[i] > b[i]) return 0;
  }
  return 0;
}

static int t13_is_zero(const uint8_t *a, size_t n) {
  uint8_t acc = 0u;
  size_t i;
  for (i = 0u; i < n; ++i) acc |= a[i];
  return acc == 0u;
}

static int t13_gen_keypair(uint16_t group, const uint8_t *seed,
                           uint8_t priv[32], uint8_t pub[65], size_t *pub_len) {
  size_t i;
  if (group == CAPY_T13_GRP_X25519) {
    const br_ec_impl *ec = t13_x25519_impl();
    for (i = 0u; i < 32u; ++i) priv[i] = seed[i];
    if (t13_is_zero(priv, 32u)) priv[31] = 1u;
    *pub_len = ec->mulgen(pub, priv, 32u, BR_EC_curve25519);
    return (*pub_len == 32u) ? CAPY_T13_OK : CAPY_T13_ERR_PROTO;
  }
  if (group == CAPY_T13_GRP_SECP256R1) {
    const br_ec_impl *ec = t13_p256_impl();
    size_t olen = 0u;
    const uint8_t *ord = ec->order(BR_EC_secp256r1, &olen);
    for (i = 0u; i < 32u; ++i) priv[i] = seed[i];
    if (!t13_be_lt(priv, ord, 32u)) priv[0] &= 0x7Fu;
    if (t13_is_zero(priv, 32u)) priv[31] = 1u;
    *pub_len = ec->mulgen(pub, priv, 32u, BR_EC_secp256r1);
    return (*pub_len == 65u) ? CAPY_T13_OK : CAPY_T13_ERR_PROTO;
  }
  return CAPY_T13_ERR_PROTO;
}

static int t13_ecdh(uint16_t group, const uint8_t priv[32],
                    const uint8_t *peer_pub, size_t peer_len,
                    uint8_t out[32]) {
  uint8_t tmp[65];
  size_t i;
  if (group == CAPY_T13_GRP_X25519) {
    const br_ec_impl *ec = t13_x25519_impl();
    if (peer_len != 32u) return CAPY_T13_ERR_PROTO;
    for (i = 0u; i < 32u; ++i) tmp[i] = peer_pub[i];
    if (!ec->mul(tmp, 32u, priv, 32u, BR_EC_curve25519))
      return CAPY_T13_ERR_PROTO;
    if (t13_is_zero(tmp, 32u)) return CAPY_T13_ERR_PROTO; /* RFC 8446 §7.4.1 */
    for (i = 0u; i < 32u; ++i) out[i] = tmp[i];
    capy_t13_zero(tmp, 32u);
    return CAPY_T13_OK;
  }
  if (group == CAPY_T13_GRP_SECP256R1) {
    const br_ec_impl *ec = t13_p256_impl();
    size_t xoff, xlen = 0u;
    if (peer_len != 65u || peer_pub[0] != 0x04u) return CAPY_T13_ERR_PROTO;
    for (i = 0u; i < 65u; ++i) tmp[i] = peer_pub[i];
    if (!ec->mul(tmp, 65u, priv, 32u, BR_EC_secp256r1))
      return CAPY_T13_ERR_PROTO;
    xoff = ec->xoff(BR_EC_secp256r1, &xlen);
    if (xlen != 32u) return CAPY_T13_ERR_PROTO;
    for (i = 0u; i < 32u; ++i) out[i] = tmp[xoff + i];
    capy_t13_zero(tmp, sizeof(tmp));
    return CAPY_T13_OK;
  }
  return CAPY_T13_ERR_PROTO;
}

static size_t t13_build_client_hello(uint8_t *out, size_t cap,
                                     const uint8_t random[32],
                                     const uint8_t sid[32],
                                     const char *host,
                                     const char *const *alpn, size_t alpn_n,
                                     uint16_t ks_group,
                                     const uint8_t *pub, size_t pub_len,
                                     const uint8_t *cookie, size_t cookie_len) {
  size_t p = 4u, ext_len_pos, ext_start, i, j, hlen = t13_str_len(host);
  capy_t13_put16(out + p, 0x0303u); p += 2u;
  for (i = 0u; i < 32u; ++i) out[p++] = random[i];
  out[p++] = 32u;
  for (i = 0u; i < 32u; ++i) out[p++] = sid[i];
  /* Cipher suites: AES-128-GCM, AES-256-GCM, ChaCha20-Poly1305 */
  capy_t13_put16(out + p, 6u); p += 2u;
  capy_t13_put16(out + p, CAPY_T13_CS_AES_128_GCM_SHA256); p += 2u;
  capy_t13_put16(out + p, CAPY_T13_CS_AES_256_GCM_SHA384); p += 2u;
  capy_t13_put16(out + p, CAPY_T13_CS_CHACHA20_POLY1305); p += 2u;
  out[p++] = 1u; out[p++] = 0u; /* legacy_compression_methods = {null} */

  ext_len_pos = p; p += 2u;
  ext_start = p;
  /* SNI (0x0000) */
  if (hlen > 0u && hlen <= 253u && p + 9u + hlen < cap) {
    capy_t13_put16(out + p, 0x0000u); p += 2u;
    capy_t13_put16(out + p, (uint16_t)(hlen + 5u)); p += 2u;
    capy_t13_put16(out + p, (uint16_t)(hlen + 3u)); p += 2u;
    out[p++] = 0u;
    capy_t13_put16(out + p, (uint16_t)hlen); p += 2u;
    for (i = 0u; i < hlen; ++i) out[p++] = (uint8_t)host[i];
  }
  /* supported_versions (0x002B): TLS 1.3 + TLS 1.2 */
  capy_t13_put16(out + p, 0x002Bu); p += 2u;
  capy_t13_put16(out + p, 5u); p += 2u;
  out[p++] = 4u;
  capy_t13_put16(out + p, 0x0304u); p += 2u;
  capy_t13_put16(out + p, 0x0303u); p += 2u;
  /* supported_groups (0x000A): x25519, secp256r1 */
  capy_t13_put16(out + p, 0x000Au); p += 2u;
  capy_t13_put16(out + p, 6u); p += 2u;
  capy_t13_put16(out + p, 4u); p += 2u;
  capy_t13_put16(out + p, CAPY_T13_GRP_X25519); p += 2u;
  capy_t13_put16(out + p, CAPY_T13_GRP_SECP256R1); p += 2u;
  /* signature_algorithms (0x000D) */
  capy_t13_put16(out + p, 0x000Du); p += 2u;
  capy_t13_put16(out + p, 12u); p += 2u;
  capy_t13_put16(out + p, 10u); p += 2u;
  capy_t13_put16(out + p, 0x0804u); p += 2u; /* rsa_pss_rsae_sha256 */
  capy_t13_put16(out + p, 0x0805u); p += 2u; /* rsa_pss_rsae_sha384 */
  capy_t13_put16(out + p, 0x0806u); p += 2u; /* rsa_pss_rsae_sha512 */
  capy_t13_put16(out + p, 0x0403u); p += 2u; /* ecdsa_secp256r1_sha256 */
  capy_t13_put16(out + p, 0x0503u); p += 2u; /* ecdsa_secp384r1_sha384 */
  /* psk_key_exchange_modes (0x002D): psk_dhe_ke */
  capy_t13_put16(out + p, 0x002Du); p += 2u;
  capy_t13_put16(out + p, 2u); p += 2u;
  out[p++] = 1u; out[p++] = 1u;
  /* ALPN (0x0010) */
  if (alpn && alpn_n > 0u) {
    size_t list_len = 0u;
    for (i = 0u; i < alpn_n; ++i) list_len += 1u + t13_str_len(alpn[i]);
    if (p + 6u + list_len < cap) {
      capy_t13_put16(out + p, 0x0010u); p += 2u;
      capy_t13_put16(out + p, (uint16_t)(list_len + 2u)); p += 2u;
      capy_t13_put16(out + p, (uint16_t)list_len); p += 2u;
      for (i = 0u; i < alpn_n; ++i) {
        size_t l = t13_str_len(alpn[i]);
        out[p++] = (uint8_t)l;
        for (j = 0u; j < l; ++j) out[p++] = (uint8_t)alpn[i][j];
      }
    }
  }
  /* cookie (0x002C) if HRR requested */
  if (cookie && cookie_len > 0u && p + 4u + cookie_len < cap) {
    capy_t13_put16(out + p, 0x002Cu); p += 2u;
    capy_t13_put16(out + p, (uint16_t)cookie_len); p += 2u;
    for (i = 0u; i < cookie_len; ++i) out[p++] = cookie[i];
  }
  /* key_share (0x0033) */
  if (p + 10u + pub_len >= cap) return 0u;
  capy_t13_put16(out + p, 0x0033u); p += 2u;
  capy_t13_put16(out + p, (uint16_t)(6u + pub_len)); p += 2u;
  capy_t13_put16(out + p, (uint16_t)(4u + pub_len)); p += 2u;
  capy_t13_put16(out + p, ks_group); p += 2u;
  capy_t13_put16(out + p, (uint16_t)pub_len); p += 2u;
  for (i = 0u; i < pub_len; ++i) out[p++] = pub[i];

  capy_t13_put16(out + ext_len_pos, (uint16_t)(p - ext_start));
  out[0] = CAPY_T13_HS_CLIENT_HELLO;
  capy_t13_put24(out + 1u, (uint32_t)(p - 4u));
  return p;
}

static int t13_next_hs_msg(struct capy_t13_state *st, uint8_t *out_type,
                           const uint8_t **out_body, size_t *out_len) {
  size_t need;
  for (;;) {
    if (st->hs_len - st->hs_off >= 4u) {
      uint32_t blen = capy_t13_get24(st->app_buf + st->hs_off + 1u);
      need = 4u + (size_t)blen;
      if (need > st->app_buf_cap) return CAPY_T13_ERR_PROTO;
      if (st->hs_len - st->hs_off >= need) {
        *out_type = st->app_buf[st->hs_off];
        *out_body = st->app_buf + st->hs_off + 4u;
        *out_len = (size_t)blen;
        st->hs_off += need;
        return CAPY_T13_OK;
      }
    }
    if (st->hs_off > 0u) {
      size_t rem = st->hs_len - st->hs_off, i;
      for (i = 0u; i < rem; ++i) st->app_buf[i] = st->app_buf[st->hs_off + i];
      st->hs_off = 0u;
      st->hs_len = rem;
    }
    {
      uint8_t ct = 0u;
      size_t rlen = 0u;
      int rc = capy_t13_rec_read(st, &ct, st->app_buf + st->hs_len,
                                 st->app_buf_cap - st->hs_len, &rlen);
      if (rc != CAPY_T13_OK) return rc;
      if (ct == CAPY_T13_CT_ALERT) return CAPY_T13_ERR_ALERT;
      if (ct != CAPY_T13_CT_HANDSHAKE) return CAPY_T13_ERR_PROTO;
      st->hs_len += rlen;
    }
  }
}

static int t13_parse_server_hello(const uint8_t *b, size_t len,
                                  const uint8_t req_sid[32],
                                  int *is_hrr, uint16_t *out_ver,
                                  uint16_t *out_cs, uint16_t *out_grp,
                                  const uint8_t **out_ks, size_t *out_ks_len,
                                  const uint8_t **out_ck, size_t *out_ck_len) {
  size_t p = 0u, sid_len, ext_end;
  *is_hrr = 0; *out_ver = 0u; *out_cs = 0u; *out_grp = 0u;
  *out_ks = NULL; *out_ks_len = 0u; *out_ck = NULL; *out_ck_len = 0u;
  if (len < 38u) return CAPY_T13_ERR_PROTO;
  if (capy_t13_get16(b) != 0x0303u) return CAPY_T13_ERR_PROTO;
  p = 2u;
  if (capy_t13_ct_eq(b + p, k_hrr_random, 32u)) *is_hrr = 1;
  /* RFC 8446 §4.1.3 downgrade sentinel check (reject immediately!). */
  if (capy_t13_ct_eq(b + p + 24u, k_dng_12, 8u) ||
      capy_t13_ct_eq(b + p + 24u, k_dng_11, 8u)) {
    return CAPY_T13_ERR_DOWNGRADE;
  }
  p += 32u;
  sid_len = b[p++];
  if (p + sid_len + 3u > len) return CAPY_T13_ERR_PROTO;
  if (sid_len == 32u && !capy_t13_ct_eq(b + p, req_sid, 32u))
    return CAPY_T13_ERR_PROTO;
  p += sid_len;
  *out_cs = capy_t13_get16(b + p); p += 2u;
  if (b[p++] != 0u) return CAPY_T13_ERR_PROTO;
  if (p == len) { *out_ver = 0x0303u; return CAPY_T13_OK; }
  if (p + 2u > len) return CAPY_T13_ERR_PROTO;
  ext_end = p + 2u + capy_t13_get16(b + p);
  p += 2u;
  if (ext_end != len) return CAPY_T13_ERR_PROTO;
  while (p + 4u <= ext_end) {
    uint16_t et = capy_t13_get16(b + p);
    uint16_t el = capy_t13_get16(b + p + 2u);
    p += 4u;
    if (p + el > ext_end) return CAPY_T13_ERR_PROTO;
    if (et == 0x002Bu) { /* supported_versions */
      if (el != 2u) return CAPY_T13_ERR_PROTO;
      *out_ver = capy_t13_get16(b + p);
    } else if (et == 0x0033u) { /* key_share */
      if (*is_hrr) {
        if (el != 2u) return CAPY_T13_ERR_PROTO;
        *out_grp = capy_t13_get16(b + p);
      } else {
        uint16_t kl;
        if (el < 4u) return CAPY_T13_ERR_PROTO;
        *out_grp = capy_t13_get16(b + p);
        kl = capy_t13_get16(b + p + 2u);
        if (4u + kl != el) return CAPY_T13_ERR_PROTO;
        *out_ks = b + p + 4u;
        *out_ks_len = kl;
      }
    } else if (et == 0x002Cu && *is_hrr) {
      *out_ck = b + p;
      *out_ck_len = el;
    }
    p += el;
  }
  if (*out_ver == 0u) *out_ver = 0x0303u;
  return CAPY_T13_OK;
}

static int t13_parse_encrypted_ext(struct capy_t13_state *st,
                                   const uint8_t *b, size_t len,
                                   const char *const *alpn, size_t alpn_n) {
  size_t p = 2u, end, i;
  if (len < 2u) return CAPY_T13_ERR_PROTO;
  end = 2u + capy_t13_get16(b);
  if (end != len) return CAPY_T13_ERR_PROTO;
  while (p + 4u <= end) {
    uint16_t et = capy_t13_get16(b + p);
    uint16_t el = capy_t13_get16(b + p + 2u);
    p += 4u;
    if (p + el > end) return CAPY_T13_ERR_PROTO;
    if (et == 0x0010u) {
      size_t llen, slen, matched = 0u;
      if (el < 4u) return CAPY_T13_ERR_PROTO;
      llen = capy_t13_get16(b + p);
      slen = b[p + 2u];
      if (2u + llen != el || 1u + slen != llen || slen >= sizeof(st->alpn))
        return CAPY_T13_ERR_PROTO;
      for (i = 0u; i < slen; ++i) st->alpn[i] = (char)b[p + 3u + i];
      st->alpn[slen] = '\0';
      if (alpn && alpn_n > 0u) {
        for (i = 0u; i < alpn_n; ++i) {
          size_t ol = t13_str_len(alpn[i]);
          if (ol == slen &&
              capy_t13_ct_eq((const uint8_t *)st->alpn,
                             (const uint8_t *)alpn[i], slen)) {
            matched = 1u;
            break;
          }
        }
        if (!matched) return CAPY_T13_ERR_PROTO;
      }
    }
    p += el;
  }
  return CAPY_T13_OK;
}

static int t13_verify_cert_verify(const br_x509_pkey *pk, uint16_t scheme,
                                  const uint8_t *sig, size_t sig_len,
                                  const uint8_t *tr_cert, size_t tr_len) {
  static const char k_ctx[] = "TLS 1.3, server CertificateVerify";
  uint8_t msg[64u + 34u + CAPY_T13_MAX_HASH];
  uint8_t digest[64];
  const br_hash_class *hf = NULL;
  size_t hlen = 0u, i;
  br_hash_compat_context hc;

  if (!pk || tr_len > CAPY_T13_MAX_HASH) return CAPY_T13_ERR_SIG;
  for (i = 0u; i < 64u; ++i) msg[i] = 0x20u;
  for (i = 0u; i < 34u; ++i) msg[64u + i] = (uint8_t)k_ctx[i]; /* incl. NUL */
  for (i = 0u; i < tr_len; ++i) msg[98u + i] = tr_cert[i];

  if (scheme == 0x0804u || scheme == 0x0403u) { hf = &br_sha256_vtable; hlen = 32u; }
  else if (scheme == 0x0805u || scheme == 0x0503u) { hf = &br_sha384_vtable; hlen = 48u; }
  else if (scheme == 0x0806u) { hf = &br_sha512_vtable; hlen = 64u; }
  else return CAPY_T13_ERR_SIG;

  hf->init(&hc.vtable);
  hf->update(&hc.vtable, msg, 98u + tr_len);
  hf->out(&hc.vtable, digest);

  if (scheme >= 0x0804u && scheme <= 0x0806u) {
    br_rsa_pss_vrfy pss = br_rsa_pss_vrfy_get_default();
    if (pk->key_type != BR_KEYTYPE_RSA || !pss) return CAPY_T13_ERR_SIG;
    return pss(sig, sig_len, hf, hf, digest, hlen, &pk->key.rsa)
               ? CAPY_T13_OK
               : CAPY_T13_ERR_SIG;
  }
  if (pk->key_type != BR_KEYTYPE_EC) return CAPY_T13_ERR_SIG;
  if (scheme == 0x0403u && pk->key.ec.curve != BR_EC_secp256r1)
    return CAPY_T13_ERR_SIG;
  if (scheme == 0x0503u && pk->key.ec.curve != BR_EC_secp384r1)
    return CAPY_T13_ERR_SIG;
  {
    const br_ec_impl *ec = (pk->key.ec.curve == BR_EC_secp256r1)
                               ? t13_p256_impl()
                               : &br_ec_prime_i31;
    return br_ecdsa_i31_vrfy_asn1(ec, digest, hlen, &pk->key.ec, sig, sig_len)
               ? CAPY_T13_OK
               : CAPY_T13_ERR_SIG;
  }
}

static int t13_verify_cert_chain(br_x509_minimal_context *xc,
                                 const br_x509_trust_anchor *anchors,
                                 size_t anchor_count, const char *host,
                                 uint32_t now_days, uint32_t now_secs,
                                 const uint8_t *b, size_t len,
                                 const br_x509_pkey **out_pk) {
  size_t p = 0u, ctx_len, list_end;
  unsigned err;
  *out_pk = NULL;
  if (len < 4u) return CAPY_T13_ERR_CERT;
  ctx_len = b[p++];
  if (ctx_len != 0u || p + 3u > len) return CAPY_T13_ERR_CERT;
  list_end = p + 3u + capy_t13_get24(b + p);
  p += 3u;
  if (list_end != len || p == list_end) return CAPY_T13_ERR_CERT;

  br_x509_minimal_init_full(xc, anchors, anchor_count);
  br_x509_minimal_set_time(xc, now_days, now_secs);
  xc->vtable->start_chain(&xc->vtable, host);
  while (p < list_end) {
    size_t clen, exlen;
    if (p + 3u > list_end) return CAPY_T13_ERR_CERT;
    clen = capy_t13_get24(b + p); p += 3u;
    if (clen == 0u || p + clen + 2u > list_end) return CAPY_T13_ERR_CERT;
    xc->vtable->start_cert(&xc->vtable, clen);
    xc->vtable->append(&xc->vtable, b + p, clen);
    xc->vtable->end_cert(&xc->vtable);
    p += clen;
    exlen = capy_t13_get16(b + p); p += 2u;
    if (p + exlen > list_end) return CAPY_T13_ERR_CERT;
    p += exlen;
  }
  err = xc->vtable->end_chain(&xc->vtable);
  if (err != 0u) return CAPY_T13_ERR_CERT;
  {
    unsigned usages = 0u;
    *out_pk = xc->vtable->get_pkey(&xc->vtable, &usages);
    if (!*out_pk) return CAPY_T13_ERR_CERT;
    if (usages != 0u && (usages & BR_KEYTYPE_SIGN) == 0u)
      return CAPY_T13_ERR_CERT;
  }
  return CAPY_T13_OK;
}

int capy_t13_connect(struct capy_t13_state *st, struct capy_t13_io io,
                     uint8_t *iobuf, size_t iobuf_len,
                     const char *hostname,
                     const char *const *alpn, size_t alpn_count,
                     br_x509_minimal_context *xc,
                     const br_x509_trust_anchor *anchors, size_t anchor_count,
                     uint32_t now_days, uint32_t now_seconds,
                     const uint8_t *entropy, size_t entropy_len) {
  uint8_t c_rand[32], c_sid[32], priv[32], pub[65], ecdhe[32];
  uint8_t tr_hash[CAPY_T13_MAX_HASH], fin_exp[CAPY_T13_MAX_HASH];
  uint8_t cookie[256];
  size_t pub_len = 0u, cookie_len = 0u, ch_len, i;
  uint16_t cur_group = CAPY_T13_GRP_X25519;
  int hrr_done = 0, rc;
  const br_x509_pkey *ee_pk = NULL;

  if (!st || !io.read || !io.write || !iobuf ||
      iobuf_len < CAPY_T13_RX_SPLIT + 16384u ||
      !xc || !anchors || anchor_count == 0u ||
      !entropy || entropy_len < 96u) {
    return CAPY_T13_ERR_INVAL;
  }
  capy_t13_zero(st, sizeof(*st));
  st->io = io;
  st->rec_buf = iobuf;
  st->app_buf = iobuf + CAPY_T13_RX_SPLIT;
  st->app_buf_cap = iobuf_len - CAPY_T13_RX_SPLIT;
  for (i = 0u; i < 32u; ++i) { c_rand[i] = entropy[i]; c_sid[i] = entropy[32u + i]; }
  capy_t13_th_init(st);

  for (;;) {
    uint8_t ht = 0u;
    const uint8_t *hb = NULL, *ks = NULL, *ck = NULL;
    size_t hl = 0u, ks_len = 0u, ck_len = 0u;
    int is_hrr = 0;
    uint16_t ver = 0u, cs = 0u, grp = 0u;
    uint8_t hrr_seed[32];
    const uint8_t *kseed = entropy + 64u;
    if (hrr_done) {
      br_sha256_context sc;
      br_sha256_init(&sc);
      br_sha256_update(&sc, entropy + 64u, 32u);
      br_sha256_update(&sc, "hrr", 3u);
      br_sha256_out(&sc, hrr_seed);
      kseed = hrr_seed;
    }

    rc = t13_gen_keypair(cur_group, kseed, priv, pub, &pub_len);
    capy_t13_zero(hrr_seed, sizeof(hrr_seed));
    if (rc != CAPY_T13_OK) goto fail;
    ch_len = t13_build_client_hello(st->app_buf, st->app_buf_cap, c_rand, c_sid,
                                    hostname, alpn, alpn_count, cur_group,
                                    pub, pub_len, cookie, cookie_len);
    if (ch_len == 0u) { rc = CAPY_T13_ERR_PROTO; goto fail; }
    capy_t13_th_update(st, st->app_buf, ch_len);
    rc = capy_t13_rec_write_plain(st, CAPY_T13_CT_HANDSHAKE, st->app_buf, ch_len);
    if (rc != CAPY_T13_OK) goto fail;

    rc = t13_next_hs_msg(st, &ht, &hb, &hl);
    if (rc != CAPY_T13_OK) goto fail;
    if (ht != CAPY_T13_HS_SERVER_HELLO) { rc = CAPY_T13_ERR_PROTO; goto fail; }
    rc = t13_parse_server_hello(hb, hl, c_sid, &is_hrr, &ver, &cs, &grp,
                                &ks, &ks_len, &ck, &ck_len);
    if (rc != CAPY_T13_OK) goto fail;
    if (ver != 0x0304u) {
      rc = (ver == 0x0303u && !is_hrr) ? CAPY_T13_FALLBACK_TLS12
                                       : CAPY_T13_ERR_PROTO;
      goto fail;
    }
    rc = capy_t13_set_cipher(st, cs);
    if (rc != CAPY_T13_OK) goto fail;

    if (is_hrr) {
      uint8_t ch1_hash[CAPY_T13_MAX_HASH], mh[4u + CAPY_T13_MAX_HASH];
      if (hrr_done || grp != CAPY_T13_GRP_SECP256R1 || ck_len > sizeof(cookie)) {
        rc = CAPY_T13_ERR_PROTO; goto fail;
      }
      capy_t13_th_digest(st, ch1_hash);
      /* RFC 8446 §4.4.1 transcript replacement with message_hash(254) */
      mh[0] = 254u;
      capy_t13_put24(mh + 1u, (uint32_t)st->hash_len);
      for (i = 0u; i < st->hash_len; ++i) mh[4u + i] = ch1_hash[i];
      capy_t13_th_init(st);
      capy_t13_th_update(st, mh, 4u + st->hash_len);
      capy_t13_th_update(st, hb - 4u, hl + 4u);
      for (i = 0u; i < ck_len; ++i) cookie[i] = ck[i];
      cookie_len = ck_len;
      cur_group = grp;
      hrr_done = 1;
      continue;
    }
    if (grp != cur_group || !ks) { rc = CAPY_T13_ERR_PROTO; goto fail; }
    st->group = grp;
    capy_t13_th_update(st, hb - 4u, hl + 4u);
    rc = t13_ecdh(grp, priv, ks, ks_len, ecdhe);
    if (rc != CAPY_T13_OK) goto fail;
    break;
  }
  capy_t13_zero(priv, sizeof(priv));

  capy_t13_th_digest(st, tr_hash);
  capy_t13_schedule_handshake(st, ecdhe, 32u, tr_hash, st->hash_len);
  capy_t13_zero(ecdhe, sizeof(ecdhe));
  capy_t13_install_keys(st, &st->tx, st->c_hs_secret);
  capy_t13_install_keys(st, &st->rx, st->s_hs_secret);

  /* EncryptedExtensions -> Certificate -> CertificateVerify -> Finished */
  {
    uint8_t ht = 0u;
    const uint8_t *hb = NULL;
    size_t hl = 0u;

    rc = t13_next_hs_msg(st, &ht, &hb, &hl);
    if (rc != CAPY_T13_OK || ht != CAPY_T13_HS_ENCRYPTED_EXT)
      { rc = (rc != CAPY_T13_OK) ? rc : CAPY_T13_ERR_PROTO; goto fail; }
    rc = t13_parse_encrypted_ext(st, hb, hl, alpn, alpn_count);
    if (rc != CAPY_T13_OK) goto fail;
    capy_t13_th_update(st, hb - 4u, hl + 4u);

    rc = t13_next_hs_msg(st, &ht, &hb, &hl);
    if (rc != CAPY_T13_OK) goto fail;
    if (ht == CAPY_T13_HS_CERT_REQUEST) {
      rc = CAPY_T13_ERR_PROTO; /* client auth not supported */
      goto fail;
    }
    if (ht != CAPY_T13_HS_CERTIFICATE) { rc = CAPY_T13_ERR_PROTO; goto fail; }
    rc = t13_verify_cert_chain(xc, anchors, anchor_count, hostname,
                               now_days, now_seconds, hb, hl, &ee_pk);
    if (rc != CAPY_T13_OK) goto fail;
    capy_t13_th_update(st, hb - 4u, hl + 4u);

    capy_t13_th_digest(st, tr_hash);
    rc = t13_next_hs_msg(st, &ht, &hb, &hl);
    if (rc != CAPY_T13_OK || ht != CAPY_T13_HS_CERT_VERIFY || hl < 4u)
      { rc = (rc != CAPY_T13_OK) ? rc : CAPY_T13_ERR_PROTO; goto fail; }
    {
      uint16_t scheme = capy_t13_get16(hb);
      uint16_t slen = capy_t13_get16(hb + 2u);
      if (4u + slen != hl) { rc = CAPY_T13_ERR_SIG; goto fail; }
      rc = t13_verify_cert_verify(ee_pk, scheme, hb + 4u, slen,
                                  tr_hash, st->hash_len);
      if (rc != CAPY_T13_OK) goto fail;
    }
    capy_t13_th_update(st, hb - 4u, hl + 4u);

    capy_t13_th_digest(st, tr_hash);
    rc = t13_next_hs_msg(st, &ht, &hb, &hl);
    if (rc != CAPY_T13_OK || ht != CAPY_T13_HS_FINISHED || hl != st->hash_len)
      { rc = (rc != CAPY_T13_OK) ? rc : CAPY_T13_ERR_PROTO; goto fail; }
    capy_t13_compute_finished(st->hash_vtable, st->hash_len,
                              st->s_hs_secret, tr_hash, fin_exp);
    if (!capy_t13_ct_eq(fin_exp, hb, st->hash_len)) {
      rc = CAPY_T13_ERR_SIG; goto fail;
    }
    capy_t13_th_update(st, hb - 4u, hl + 4u);
    capy_t13_th_digest(st, tr_hash);

    /* Send client Finished using c_hs_traffic keys, then switch to app keys. */
    {
      uint8_t cfin[4u + CAPY_T13_MAX_HASH];
      cfin[0] = CAPY_T13_HS_FINISHED;
      capy_t13_put24(cfin + 1u, (uint32_t)st->hash_len);
      capy_t13_compute_finished(st->hash_vtable, st->hash_len,
                                st->c_hs_secret, tr_hash, cfin + 4u);
      rc = capy_t13_rec_write_enc(st, CAPY_T13_CT_HANDSHAKE,
                                  cfin, 4u + st->hash_len);
      capy_t13_zero(cfin, sizeof(cfin));
      if (rc != CAPY_T13_OK) goto fail;
    }
  }

  capy_t13_schedule_master(st, tr_hash, st->hash_len);
  capy_t13_zero(st->early_secret, sizeof(st->early_secret));
  capy_t13_zero(st->hs_secret, sizeof(st->hs_secret));
  capy_t13_zero(st->c_hs_secret, sizeof(st->c_hs_secret));
  capy_t13_zero(st->s_hs_secret, sizeof(st->s_hs_secret));
  st->app_off = 0u;
  st->app_len = 0u;
  st->hs_off = 0u;
  st->hs_len = 0u;
  st->handshake_done = 1;
  return CAPY_T13_OK;

fail:
  capy_t13_zero(priv, sizeof(priv));
  capy_t13_zero(ecdhe, sizeof(ecdhe));
  capy_t13_zero(fin_exp, sizeof(fin_exp));
  st->fatal_err = 1;
  return rc;
}

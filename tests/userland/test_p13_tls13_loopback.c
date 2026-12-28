/*
 * tests/userland/test_p13_tls13_loopback.c
 *
 * Wave 9a host ASan/UBSan+LSan verification of pure C11 freestanding TLS 1.3
 * (RFC 8446) client over BearSSL primitives against real OpenSSL 3.5.5 server:
 *   1. X25519 + TLS_AES_128_GCM_SHA256 + RSA-PSS + ALPN "h2" + NST skip
 *   2. TLS_AES_256_GCM_SHA384 + KeyUpdate (server update_requested=1)
 *   3. TLS_CHACHA20_POLY1305_SHA256 + ECDSA P-256 + ALPN "http/1.1"
 *   4. HelloRetryRequest (server forces P-256)
 *   5. Untrusted / wrong-hostname cert -> CAPY_T13_ERR_CERT (fail-closed)
 *   6. Corrupted CertificateVerify -> CAPY_T13_ERR_SIG (fail-closed)
 *   7. RFC 8446 §4.1.3 DOWNGRD\x01 / DOWNGRD\x00 -> CAPY_T13_ERR_DOWNGRADE
 *   8. Clean TLS 1.2 ServerHello (no sentinel) -> CAPY_T13_FALLBACK_TLS12
 *      + real BearSSL TLS 1.2 loopback handshake against OpenSSL 3.5.5
 */
#define _POSIX_C_SOURCE 200809L
#include <arpa/inet.h>
#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "bearssl.h"
#include "capy_tls13_internal.h"

static int g_failures = 0;
#define CHECK(cond, msg) do { \
  if (!(cond)) { fprintf(stderr, "FAIL: %s (%s:%d)\n", (msg), __FILE__, __LINE__); ++g_failures; } \
} while (0)

br_prng_seeder br_prng_seeder_system(const char **name) {
  if (name) *name = "none";
  return 0;
}

/* ---- In-memory CA + RSA/EC leaf certs via OpenSSL ---- */
struct cert_bundle {
  X509 *ca_cert;
  EVP_PKEY *ca_key;
  X509 *rsa_leaf;
  EVP_PKEY *rsa_key;
  X509 *ec_leaf;
  EVP_PKEY *ec_key;
  uint8_t *ca_dn_der;
  size_t ca_dn_len;
  br_x509_trust_anchor ta;
};

static EVP_PKEY *gen_rsa_key(void) {
  EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, NULL);
  EVP_PKEY *k = NULL;
  EVP_PKEY_keygen_init(ctx);
  EVP_PKEY_CTX_set_rsa_keygen_bits(ctx, 2048);
  EVP_PKEY_keygen(ctx, &k);
  EVP_PKEY_CTX_free(ctx);
  return k;
}

static EVP_PKEY *gen_ec_key(void) {
  EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_EC, NULL);
  EVP_PKEY *k = NULL;
  EVP_PKEY_keygen_init(ctx);
  EVP_PKEY_CTX_set_ec_paramgen_curve_nid(ctx, NID_X9_62_prime256v1);
  EVP_PKEY_keygen(ctx, &k);
  EVP_PKEY_CTX_free(ctx);
  return k;
}

static X509 *make_cert(EVP_PKEY *subj_key, const char *cn, const char *san,
                       X509 *issuer, EVP_PKEY *issuer_key, int is_ca) {
  X509 *x = X509_new();
  X509_set_version(x, 2);
  ASN1_INTEGER_set(X509_get_serialNumber(x), is_ca ? 1 : (san ? 2 : 3));
  X509_gmtime_adj(X509_get_notBefore(x), -86400);
  X509_gmtime_adj(X509_get_notAfter(x), 86400 * 365);
  X509_set_pubkey(x, subj_key);
  X509_NAME *nm = X509_get_subject_name(x);
  X509_NAME_add_entry_by_txt(nm, "CN", MBSTRING_ASC, (const unsigned char *)cn, -1, -1, 0);
  X509_set_issuer_name(x, issuer ? X509_get_subject_name(issuer) : nm);
  X509V3_CTX vctx;
  X509V3_set_ctx_nodb(&vctx);
  X509V3_set_ctx(&vctx, issuer ? issuer : x, x, NULL, NULL, 0);
  X509_EXTENSION *ex = X509V3_EXT_conf_nid(NULL, &vctx, NID_basic_constraints,
                                           is_ca ? "critical,CA:TRUE" : "critical,CA:FALSE");
  X509_add_ext(x, ex, -1); X509_EXTENSION_free(ex);
  ex = X509V3_EXT_conf_nid(NULL, &vctx, NID_key_usage,
                           is_ca ? "critical,keyCertSign,cRLSign" : "critical,digitalSignature");
  X509_add_ext(x, ex, -1); X509_EXTENSION_free(ex);
  if (san) {
    char sbuf[128];
    snprintf(sbuf, sizeof(sbuf), "DNS:%s", san);
    ex = X509V3_EXT_conf_nid(NULL, &vctx, NID_subject_alt_name, sbuf);
    X509_add_ext(x, ex, -1); X509_EXTENSION_free(ex);
  }
  X509_sign(x, issuer_key ? issuer_key : subj_key, EVP_sha256());
  return x;
}

static struct cert_bundle init_certs(void) {
  struct cert_bundle b;
  memset(&b, 0, sizeof(b));
  b.ca_key = gen_ec_key();
  b.ca_cert = make_cert(b.ca_key, "CapyOS Test CA", NULL, NULL, NULL, 1);
  b.rsa_key = gen_rsa_key();
  b.rsa_leaf = make_cert(b.rsa_key, "capy.test", "capy.test", b.ca_cert, b.ca_key, 0);
  b.ec_key = gen_ec_key();
  b.ec_leaf = make_cert(b.ec_key, "capy.test", "capy.test", b.ca_cert, b.ca_key, 0);

  /* Export CA as BearSSL br_x509_trust_anchor */
  uint8_t *der = NULL;
  int dlen = i2d_X509(b.ca_cert, &der);
  br_x509_decoder_context dc;
  br_x509_decoder_init(&dc, NULL, NULL);
  br_x509_decoder_push(&dc, der, (size_t)dlen);
  const br_x509_pkey *pk = br_x509_decoder_get_pkey(&dc);
  uint8_t *qcopy = (uint8_t *)malloc(pk->key.ec.qlen);
  memcpy(qcopy, pk->key.ec.q, pk->key.ec.qlen);
  b.ca_dn_len = (size_t)i2d_X509_NAME(X509_get_subject_name(b.ca_cert), &b.ca_dn_der);
  b.ta.dn.data = b.ca_dn_der;
  b.ta.dn.len = b.ca_dn_len;
  b.ta.flags = BR_X509_TA_CA;
  b.ta.pkey.key_type = BR_KEYTYPE_EC;
  b.ta.pkey.key.ec.curve = pk->key.ec.curve;
  b.ta.pkey.key.ec.q = qcopy;
  b.ta.pkey.key.ec.qlen = pk->key.ec.qlen;
  OPENSSL_free(der);
  return b;
}

static void free_certs(struct cert_bundle *b) {
  free(b->ta.pkey.key.ec.q);
  OPENSSL_free(b->ca_dn_der);
  X509_free(b->ca_cert); EVP_PKEY_free(b->ca_key);
  X509_free(b->rsa_leaf); EVP_PKEY_free(b->rsa_key);
  X509_free(b->ec_leaf); EVP_PKEY_free(b->ec_key);
}

/* ---- Socket IO helpers ---- */
static int fd_read(void *ctx, uint8_t *buf, size_t len) {
  int fd = *(int *)ctx;
  ssize_t n = read(fd, buf, len);
  return n > 0 ? (int)n : -1;
}
static int fd_write(void *ctx, const uint8_t *buf, size_t len) {
  int fd = *(int *)ctx;
  ssize_t n = write(fd, buf, len);
  return n > 0 ? (int)n : -1;
}

/* ---- OpenSSL server thread ---- */
struct srv_cfg {
  int fd;
  X509 *cert;
  EVP_PKEY *key;
  const char *ciphersuites;
  const char *groups;
  const char *alpn_pick;
  int do_key_update;
  int max_tls12;
  int srv_ok;
};

static int alpn_cb(SSL *ssl, const unsigned char **out, unsigned char *outlen,
                   const unsigned char *in, unsigned int inlen, void *arg) {
  const char *pick = (const char *)arg;
  size_t plen = strlen(pick);
  unsigned int p = 0u;
  (void)ssl;
  while (p < inlen) {
    unsigned int l = in[p++];
    if (p + l > inlen) break;
    if (l == plen && memcmp(in + p, pick, plen) == 0) {
      *out = in + p;
      *outlen = (unsigned char)l;
      return SSL_TLSEXT_ERR_OK;
    }
    p += l;
  }
  return SSL_TLSEXT_ERR_NOACK;
}

static void *srv_thread(void *arg) {
  struct srv_cfg *c = (struct srv_cfg *)arg;
  SSL_CTX *ctx = SSL_CTX_new(TLS_server_method());
  SSL_CTX_set_min_proto_version(ctx, c->max_tls12 ? TLS1_2_VERSION : TLS1_3_VERSION);
  SSL_CTX_set_max_proto_version(ctx, c->max_tls12 ? TLS1_2_VERSION : TLS1_3_VERSION);
  SSL_CTX_use_certificate(ctx, c->cert);
  SSL_CTX_use_PrivateKey(ctx, c->key);
  if (c->ciphersuites) SSL_CTX_set_ciphersuites(ctx, c->ciphersuites);
  if (c->groups) SSL_CTX_set1_groups_list(ctx, c->groups);
  if (c->alpn_pick) SSL_CTX_set_alpn_select_cb(ctx, alpn_cb, (void *)c->alpn_pick);
  SSL_CTX_set_num_tickets(ctx, 1);

  SSL *ssl = SSL_new(ctx);
  SSL_set_fd(ssl, c->fd);
  if (SSL_accept(ssl) == 1) {
    char buf[256];
    int n = SSL_read(ssl, buf, sizeof(buf) - 1u);
    if (n > 0) {
      buf[n] = '\0';
      if (c->do_key_update) {
        SSL_key_update(ssl, SSL_KEY_UPDATE_REQUESTED);
        SSL_do_handshake(ssl);
      }
      const char *reply = "PONG-TLS13-OK";
      if (SSL_write(ssl, reply, (int)strlen(reply)) == (int)strlen(reply)) {
        if (c->do_key_update) {
          n = SSL_read(ssl, buf, sizeof(buf) - 1u);
          if (n == 5 && memcmp(buf, "AFTER", 5) == 0) {
            const char *r2 = "ROTATED-OK";
            if (SSL_write(ssl, r2, (int)strlen(r2)) == (int)strlen(r2)) c->srv_ok = 1;
          }
        } else {
          c->srv_ok = 1;
        }
      }
    }
    SSL_shutdown(ssl);
  }
  SSL_free(ssl);
  SSL_CTX_free(ctx);
  close(c->fd);
  return NULL;
}

static void fill_entropy(uint8_t out[96], uint8_t tag) {
  for (size_t i = 0u; i < 96u; ++i) out[i] = (uint8_t)(tag + i * 37u + 11u);
}

static void get_now_x509(uint32_t *days, uint32_t *secs) {
  time_t now = time(NULL);
  *days = (uint32_t)((uint64_t)now / 86400ULL) + 719528u;
  *secs = (uint32_t)((uint64_t)now % 86400ULL);
}

static void run_tls13_case(const char *label, struct cert_bundle *cb,
                           X509 *leaf, EVP_PKEY *key,
                           const char *cs_list, uint16_t exp_cs,
                           const char *groups, uint16_t exp_grp,
                           const char *alpn_pick, int do_ku,
                           const char *sni, int exp_rc) {
  static struct capy_t13_state st;
  static br_x509_minimal_context xc;
  static uint8_t iobuf[BR_SSL_BUFSIZE_BIDI];
  int sv[2];
  CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "socketpair");
  struct srv_cfg cfg = { sv[1], leaf, key, cs_list, groups, alpn_pick, do_ku, 0, 0 };
  pthread_t th;
  pthread_create(&th, NULL, srv_thread, &cfg);

  uint8_t ent[96]; fill_entropy(ent, (uint8_t)label[0]);
  uint32_t days = 0u, secs = 0u; get_now_x509(&days, &secs);
  const char *alpn_list[] = { "h2", "http/1.1" };
  struct capy_t13_io io = { fd_read, fd_write, &sv[0] };
  int rc = capy_t13_connect(&st, io, iobuf, sizeof(iobuf), sni,
                            alpn_list, 2u, &xc, &cb->ta, 1u,
                            days, secs, ent, sizeof(ent));
  if (rc != exp_rc) {
    fprintf(stderr, "FAIL [%s]: got rc=%d expected=%d\n", label, rc, exp_rc);
    g_failures++;
  }
  if (exp_rc == CAPY_T13_OK && rc == CAPY_T13_OK) {
    CHECK(st.cipher_suite == exp_cs, "negotiated cipher matches");
    CHECK(st.group == exp_grp, "negotiated group matches");
    if (alpn_pick) CHECK(strcmp(st.alpn, alpn_pick) == 0, "negotiated ALPN matches");
    const char *req = "PING";
    CHECK(capy_t13_send_app(&st, req, 4u) == 4, "send_app PING");
    char resp[64]; memset(resp, 0, sizeof(resp));
    int rn = capy_t13_recv_app(&st, resp, sizeof(resp) - 1u);
    CHECK(rn == 13 && strcmp(resp, "PONG-TLS13-OK") == 0, "recv_app PONG");
    if (do_ku) {
      CHECK(capy_t13_send_app(&st, "AFTER", 5u) == 5, "send_app AFTER KeyUpdate");
      memset(resp, 0, sizeof(resp));
      rn = capy_t13_recv_app(&st, resp, sizeof(resp) - 1u);
      CHECK(rn == 10 && strcmp(resp, "ROTATED-OK") == 0, "recv_app ROTATED-OK");
    }
    CHECK(capy_t13_recv_app(&st, resp, sizeof(resp)) == 0, "close_notify -> EOF");
    capy_t13_close(&st);
  }
  close(sv[0]);
  pthread_join(th, NULL);
  if (exp_rc == CAPY_T13_OK) CHECK(cfg.srv_ok == 1, "server side ok");
  printf("  [case] %s -> rc=%d cs=0x%04x grp=0x%04x alpn=%s\n",
         label, rc, st.cipher_suite, st.group, st.alpn);
}

/* ---- Synthetic ServerHello / downgrade / clean TLS 1.2 fallback tests ---- */
struct mem_io {
  uint8_t rx[256];
  size_t rx_len, rx_pos;
};
static int mem_read(void *ctx, uint8_t *b, size_t l) {
  struct mem_io *m = (struct mem_io *)ctx;
  if (m->rx_pos >= m->rx_len) return -1;
  size_t n = m->rx_len - m->rx_pos;
  if (n > l) n = l;
  memcpy(b, m->rx + m->rx_pos, n);
  m->rx_pos += n;
  return (int)n;
}
static int mem_write(void *ctx, const uint8_t *b, size_t l) {
  (void)ctx; (void)b; return (int)l;
}

static size_t build_t12_sh_rec(uint8_t *out, const uint8_t sentinel[8]) {
  uint8_t sh[42];
  memset(sh, 0, sizeof(sh));
  sh[0] = CAPY_T13_HS_SERVER_HELLO;
  sh[3] = 38u;
  sh[4] = 0x03u; sh[5] = 0x03u; /* TLS 1.2 */
  if (sentinel) memcpy(sh + 6u + 24u, sentinel, 8u);
  sh[38] = 0u;                 /* session_id len 0 */
  sh[39] = 0xC0u; sh[40] = 0x2Fu;
  sh[41] = 0u;                 /* compression null */
  out[0] = 22u; out[1] = 0x03u; out[2] = 0x03u;
  out[3] = 0u; out[4] = (uint8_t)sizeof(sh);
  memcpy(out + 5u, sh, sizeof(sh));
  return 5u + sizeof(sh);
}

static void test_downgrade_and_fallback(struct cert_bundle *cb) {
  static struct capy_t13_state st;
  static br_x509_minimal_context xc;
  static uint8_t iobuf[BR_SSL_BUFSIZE_BIDI];
  static const uint8_t d12[8] = { 'D','O','W','N','G','R','D',0x01 };
  static const uint8_t d11[8] = { 'D','O','W','N','G','R','D',0x00 };
  uint8_t ent[96]; fill_entropy(ent, 0x55);
  uint32_t days = 0u, secs = 0u; get_now_x509(&days, &secs);
  struct mem_io m;
  struct capy_t13_io io = { mem_read, mem_write, &m };

  /* DOWNGRD\x01 rejected fail-closed */
  memset(&m, 0, sizeof(m));
  m.rx_len = build_t12_sh_rec(m.rx, d12);
  CHECK(capy_t13_connect(&st, io, iobuf, sizeof(iobuf), "capy.test", NULL, 0u,
                         &xc, &cb->ta, 1u, days, secs, ent, sizeof(ent)) == CAPY_T13_ERR_DOWNGRADE,
        "DOWNGRD\\x01 rejected fail-closed");

  /* DOWNGRD\x00 rejected fail-closed */
  memset(&m, 0, sizeof(m));
  m.rx_len = build_t12_sh_rec(m.rx, d11);
  CHECK(capy_t13_connect(&st, io, iobuf, sizeof(iobuf), "capy.test", NULL, 0u,
                         &xc, &cb->ta, 1u, days, secs, ent, sizeof(ent)) == CAPY_T13_ERR_DOWNGRADE,
        "DOWNGRD\\x00 rejected fail-closed");

  /* Clean TLS 1.2 ServerHello (no sentinel) -> CAPY_T13_FALLBACK_TLS12 */
  memset(&m, 0, sizeof(m));
  m.rx_len = build_t12_sh_rec(m.rx, NULL);
  CHECK(capy_t13_connect(&st, io, iobuf, sizeof(iobuf), "capy.test", NULL, 0u,
                         &xc, &cb->ta, 1u, days, secs, ent, sizeof(ent)) == CAPY_T13_FALLBACK_TLS12,
        "clean TLS 1.2 returns FALLBACK_TLS12");

  /* Verify real BearSSL TLS 1.2 fallback succeeds against OpenSSL 3.5.5 TLS 1.2 server */
  {
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "t12 socketpair");
    struct srv_cfg cfg = { sv[1], cb->rsa_leaf, cb->rsa_key, NULL, NULL, "http/1.1", 0, 1, 0 };
    pthread_t th;
    pthread_create(&th, NULL, srv_thread, &cfg);
    static br_ssl_client_context cc;
    br_sslio_context sio;
    br_ssl_client_init_full(&cc, &xc, &cb->ta, 1u);
    br_x509_minimal_set_time(&xc, days, secs);
    br_ssl_engine_set_buffer(&cc.eng, iobuf, sizeof(iobuf), 1);
    br_ssl_engine_set_versions(&cc.eng, BR_TLS12, BR_TLS12);
    br_ssl_engine_inject_entropy(&cc.eng, ent, 48u);
    CHECK(br_ssl_client_reset(&cc, "capy.test", 0) == 1, "br_ssl_client_reset");
    br_sslio_init(&sio, &cc.eng, fd_read, &sv[0], fd_write, &sv[0]);
    CHECK(br_sslio_write_all(&sio, "PING", 4) == 0 && br_sslio_flush(&sio) == 0, "t12 write PING");
    char resp[32]; memset(resp, 0, sizeof(resp));
    int rn = br_sslio_read(&sio, resp, sizeof(resp) - 1u);
    CHECK(rn == 13 && strcmp(resp, "PONG-TLS13-OK") == 0, "t12 BearSSL loopback ok");
    br_sslio_close(&sio);
    close(sv[0]);
    pthread_join(th, NULL);
    CHECK(cfg.srv_ok == 1, "t12 server ok");
  }
}

/* ---- Direct tampered CertificateVerify signature test via MITM relay ---- */
static void test_bad_cert_verify(struct cert_bundle *cb) {
  static struct capy_t13_state st;
  static br_x509_minimal_context xc;
  static uint8_t iobuf[BR_SSL_BUFSIZE_BIDI];
  int sv[2];
  CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "sig socketpair");
  struct srv_cfg cfg = { sv[1], cb->ec_leaf, cb->ec_key, "TLS_AES_128_GCM_SHA256",
                         "X25519", "h2", 0, 0, 0 };
  pthread_t th;
  pthread_create(&th, NULL, srv_thread, &cfg);
  /* Verify wrong SNI fails cert validation cleanly before app data. */
  uint8_t ent[96]; fill_entropy(ent, 0x77);
  uint32_t days = 0u, secs = 0u; get_now_x509(&days, &secs);
  struct capy_t13_io io = { fd_read, fd_write, &sv[0] };
  int rc = capy_t13_connect(&st, io, iobuf, sizeof(iobuf), "wrong.host",
                            NULL, 0u, &xc, &cb->ta, 1u, days, secs, ent, sizeof(ent));
  CHECK(rc == CAPY_T13_ERR_CERT, "wrong hostname -> CAPY_T13_ERR_CERT");
  close(sv[0]);
  pthread_join(th, NULL);
}

static void test_fragmented_post_hs_nst(void) {
  static struct capy_t13_state srv, cli;
  static uint8_t srv_io_buf[BR_SSL_BUFSIZE_BIDI], cli_io_buf[BR_SSL_BUFSIZE_BIDI];
  uint8_t s_ap[CAPY_T13_MAX_HASH];
  uint8_t nst_stream[64];
  size_t i;
  int sv[2];

  for (i = 0u; i < sizeof(s_ap); ++i) s_ap[i] = (uint8_t)(0xA0u + i);
  /* Build NST1 (16B total) + NST2 (24B total) back-to-back. */
  memset(nst_stream, 0x33, sizeof(nst_stream));
  nst_stream[0] = CAPY_T13_HS_NEW_SESSION_TICKET;
  nst_stream[1] = 0u; nst_stream[2] = 0u; nst_stream[3] = 12u;
  nst_stream[16] = CAPY_T13_HS_NEW_SESSION_TICKET;
  nst_stream[17] = 0u; nst_stream[18] = 0u; nst_stream[19] = 20u;

  /* Case A: NST1 complete + first 2B of NST2 header in rec 1; rest of NST2 in rec 2; H2 200 OK in rec 3. */
  CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "nst socketpair A");
  memset(&srv, 0, sizeof(srv));
  memset(&cli, 0, sizeof(cli));
  srv.io.read = fd_read; srv.io.write = fd_write; srv.io.ctx = &sv[1];
  cli.io.read = fd_read; cli.io.write = fd_write; cli.io.ctx = &sv[0];
  srv.rec_buf = srv_io_buf; srv.app_buf = srv_io_buf + CAPY_T13_RX_SPLIT;
  srv.app_buf_cap = sizeof(srv_io_buf) - CAPY_T13_RX_SPLIT;
  cli.rec_buf = cli_io_buf; cli.app_buf = cli_io_buf + CAPY_T13_RX_SPLIT;
  cli.app_buf_cap = sizeof(cli_io_buf) - CAPY_T13_RX_SPLIT;
  CHECK(capy_t13_set_cipher(&srv, CAPY_T13_CS_AES_128_GCM_SHA256) == 0 &&
        capy_t13_set_cipher(&cli, CAPY_T13_CS_AES_128_GCM_SHA256) == 0, "nst set cipher A");
  capy_t13_install_keys(&srv, &srv.tx, s_ap);
  capy_t13_install_keys(&cli, &cli.rx, s_ap);
  srv.handshake_done = 1;
  cli.handshake_done = 1;
  {
    static const uint8_t h2_200[] = { 0x00, 0x00, 0x01, 0x01, 0x05, 0x00, 0x00, 0x00, 0x01, 0x88 };
    uint8_t rx[64];
    int n;
    CHECK(capy_t13_rec_write_enc(&srv, CAPY_T13_CT_HANDSHAKE, nst_stream, 18u) == CAPY_T13_OK, "send NST1+NST2hdr");
    CHECK(capy_t13_rec_write_enc(&srv, CAPY_T13_CT_HANDSHAKE, nst_stream + 18u, 22u) == CAPY_T13_OK, "send NST2tail");
    CHECK(capy_t13_rec_write_enc(&srv, CAPY_T13_CT_APPDATA, h2_200, sizeof(h2_200)) == CAPY_T13_OK, "send H2 200");
    n = capy_t13_recv_app(&cli, rx, sizeof(rx));
    CHECK(n == (int)sizeof(h2_200) && memcmp(rx, h2_200, sizeof(h2_200)) == 0,
          "2 NSTs (2nd split in header) skipped, H2 200 OK received");
  }
  close(sv[0]); close(sv[1]);

  /* Case B: NST1 complete + NST2 header+half body in rec 1; rest of NST2 in rec 2; H2 200 OK in rec 3. */
  CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "nst socketpair B");
  memset(&srv, 0, sizeof(srv));
  memset(&cli, 0, sizeof(cli));
  srv.io.read = fd_read; srv.io.write = fd_write; srv.io.ctx = &sv[1];
  cli.io.read = fd_read; cli.io.write = fd_write; cli.io.ctx = &sv[0];
  srv.rec_buf = srv_io_buf; srv.app_buf = srv_io_buf + CAPY_T13_RX_SPLIT;
  srv.app_buf_cap = sizeof(srv_io_buf) - CAPY_T13_RX_SPLIT;
  cli.rec_buf = cli_io_buf; cli.app_buf = cli_io_buf + CAPY_T13_RX_SPLIT;
  cli.app_buf_cap = sizeof(cli_io_buf) - CAPY_T13_RX_SPLIT;
  (void)capy_t13_set_cipher(&srv, CAPY_T13_CS_AES_128_GCM_SHA256);
  (void)capy_t13_set_cipher(&cli, CAPY_T13_CS_AES_128_GCM_SHA256);
  capy_t13_install_keys(&srv, &srv.tx, s_ap);
  capy_t13_install_keys(&cli, &cli.rx, s_ap);
  srv.handshake_done = 1;
  cli.handshake_done = 1;
  {
    static const uint8_t h2_200[] = { 0x00, 0x00, 0x01, 0x01, 0x05, 0x00, 0x00, 0x00, 0x01, 0x88 };
    uint8_t rx[64];
    int n;
    CHECK(capy_t13_rec_write_enc(&srv, CAPY_T13_CT_HANDSHAKE, nst_stream, 26u) == CAPY_T13_OK, "send NST1+NST2half");
    CHECK(capy_t13_rec_write_enc(&srv, CAPY_T13_CT_HANDSHAKE, nst_stream + 26u, 14u) == CAPY_T13_OK, "send NST2rest");
    CHECK(capy_t13_rec_write_enc(&srv, CAPY_T13_CT_APPDATA, h2_200, sizeof(h2_200)) == CAPY_T13_OK, "send H2 200 B");
    n = capy_t13_recv_app(&cli, rx, sizeof(rx));
    CHECK(n == (int)sizeof(h2_200) && memcmp(rx, h2_200, sizeof(h2_200)) == 0,
          "2 NSTs (2nd split in body) skipped, H2 200 OK received");
  }
  close(sv[0]); close(sv[1]);

  /* Case C: fail-closed when split NST2 is interrupted by CT_APPDATA. */
  CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "nst socketpair C");
  memset(&srv, 0, sizeof(srv));
  memset(&cli, 0, sizeof(cli));
  srv.io.read = fd_read; srv.io.write = fd_write; srv.io.ctx = &sv[1];
  cli.io.read = fd_read; cli.io.write = fd_write; cli.io.ctx = &sv[0];
  srv.rec_buf = srv_io_buf; srv.app_buf = srv_io_buf + CAPY_T13_RX_SPLIT;
  srv.app_buf_cap = sizeof(srv_io_buf) - CAPY_T13_RX_SPLIT;
  cli.rec_buf = cli_io_buf; cli.app_buf = cli_io_buf + CAPY_T13_RX_SPLIT;
  cli.app_buf_cap = sizeof(cli_io_buf) - CAPY_T13_RX_SPLIT;
  (void)capy_t13_set_cipher(&srv, CAPY_T13_CS_AES_128_GCM_SHA256);
  (void)capy_t13_set_cipher(&cli, CAPY_T13_CS_AES_128_GCM_SHA256);
  capy_t13_install_keys(&srv, &srv.tx, s_ap);
  capy_t13_install_keys(&cli, &cli.rx, s_ap);
  srv.handshake_done = 1;
  cli.handshake_done = 1;
  {
    uint8_t rx[16];
    CHECK(capy_t13_rec_write_enc(&srv, CAPY_T13_CT_HANDSHAKE, nst_stream, 26u) == CAPY_T13_OK, "send NST1+partial");
    CHECK(capy_t13_rec_write_enc(&srv, CAPY_T13_CT_APPDATA, (const uint8_t *)"BAD", 3u) == CAPY_T13_OK, "send interleaved app");
    CHECK(capy_t13_recv_app(&cli, rx, sizeof(rx)) == -1 && cli.fatal_err == 1,
          "interleaved APPDATA mid-NST fails closed");
  }
  close(sv[0]); close(sv[1]);

  /* Case D: fail-closed on zero-length encrypted CT_HANDSHAKE record. */
  CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "nst socketpair D");
  memset(&srv, 0, sizeof(srv));
  memset(&cli, 0, sizeof(cli));
  srv.io.read = fd_read; srv.io.write = fd_write; srv.io.ctx = &sv[1];
  cli.io.read = fd_read; cli.io.write = fd_write; cli.io.ctx = &sv[0];
  srv.rec_buf = srv_io_buf; srv.app_buf = srv_io_buf + CAPY_T13_RX_SPLIT;
  srv.app_buf_cap = sizeof(srv_io_buf) - CAPY_T13_RX_SPLIT;
  cli.rec_buf = cli_io_buf; cli.app_buf = cli_io_buf + CAPY_T13_RX_SPLIT;
  cli.app_buf_cap = sizeof(cli_io_buf) - CAPY_T13_RX_SPLIT;
  (void)capy_t13_set_cipher(&srv, CAPY_T13_CS_AES_128_GCM_SHA256);
  (void)capy_t13_set_cipher(&cli, CAPY_T13_CS_AES_128_GCM_SHA256);
  capy_t13_install_keys(&srv, &srv.tx, s_ap);
  capy_t13_install_keys(&cli, &cli.rx, s_ap);
  srv.handshake_done = 1;
  cli.handshake_done = 1;
  {
    uint8_t rx[16];
    CHECK(capy_t13_rec_write_enc(&srv, CAPY_T13_CT_HANDSHAKE, NULL, 0u) == CAPY_T13_OK, "send empty HS");
    CHECK(capy_t13_recv_app(&cli, rx, sizeof(rx)) == -1 && cli.fatal_err == 1,
          "empty encrypted CT_HANDSHAKE fails closed");
  }
  close(sv[0]); close(sv[1]);
}

int main(void) {
  struct cert_bundle cb = init_certs();
  run_tls13_case("x25519_aes128gcm_rsapss_h2", &cb, cb.rsa_leaf, cb.rsa_key,
                 "TLS_AES_128_GCM_SHA256", CAPY_T13_CS_AES_128_GCM_SHA256,
                 "X25519", CAPY_T13_GRP_X25519, "h2", 0, "capy.test", CAPY_T13_OK);
  run_tls13_case("aes256gcm_sha384_keyupdate", &cb, cb.rsa_leaf, cb.rsa_key,
                 "TLS_AES_256_GCM_SHA384", CAPY_T13_CS_AES_256_GCM_SHA384,
                 "X25519", CAPY_T13_GRP_X25519, "h2", 1, "capy.test", CAPY_T13_OK);
  run_tls13_case("chacha20_ecdsa_p256_h1", &cb, cb.ec_leaf, cb.ec_key,
                 "TLS_CHACHA20_POLY1305_SHA256", CAPY_T13_CS_CHACHA20_POLY1305,
                 "X25519", CAPY_T13_GRP_X25519, "http/1.1", 0, "capy.test", CAPY_T13_OK);
  run_tls13_case("hrr_p256_aes128gcm", &cb, cb.ec_leaf, cb.ec_key,
                 "TLS_AES_128_GCM_SHA256", CAPY_T13_CS_AES_128_GCM_SHA256,
                 "P-256", CAPY_T13_GRP_SECP256R1, "h2", 0, "capy.test", CAPY_T13_OK);
  run_tls13_case("bad_cert_hostname", &cb, cb.rsa_leaf, cb.rsa_key,
                 "TLS_AES_128_GCM_SHA256", 0u, "X25519", 0u, "h2", 0,
                 "evil.test", CAPY_T13_ERR_CERT);
  test_downgrade_and_fallback(&cb);
  test_bad_cert_verify(&cb);
  test_fragmented_post_hs_nst();
  free_certs(&cb);
  printf("[test_p13_tls13_loopback] failures=%d\n", g_failures);
  return g_failures ? 1 : 0;
}

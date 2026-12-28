#include "capy_tls_internal.h"
#include "security/tls_hostname_policy.h"

static capy_tls_err_t g_capy_tls_last_error = CAPY_TLS_OK;
static capy_tls_state_t g_capy_tls_last_state = CAPY_TLS_STATE_INIT;
static struct capy_tls_security_info g_capy_tls_last_info;

static void capy_tls_zero_info(struct capy_tls_security_info *info) {
  if (!info) return;
  uint8_t *p = (uint8_t *)info;
  for (size_t i = 0; i < sizeof(*info); i++) p[i] = 0;
}

static void capy_tls_record(capy_tls_state_t state, capy_tls_err_t err) {
  g_capy_tls_last_state = state;
  g_capy_tls_last_error = err;
  if (err != CAPY_TLS_OK) capy_tls_zero_info(&g_capy_tls_last_info);
}

static int capy_tls_hostname_valid(const char *hostname) {
  return tls_hostname_policy_valid(hostname);
}

int capy_tls_init(void) {
  capy_tls_zero_info(&g_capy_tls_last_info);
  capy_tls_record(CAPY_TLS_STATE_INIT, CAPY_TLS_OK);
  return 0;
}

int capy_tls_is_supported(void) {
#ifdef CAPYOS_TLS_USERLAND_HANDSHAKE
  return 1;
#else
  return 0;
#endif
}

static int capy_tls_alpn_valid(const char *s) {
  size_t len = 0u;
  if (!s || s[0] == '\0') return 0;
  while (s[len]) {
    unsigned char ch = (unsigned char)s[len];
    if (ch < 0x21u || ch > 0x7Eu) return 0;
    if (++len >= CAPY_TLS_ALPN_MAX_LEN) return 0;
  }
  return 1;
}

static int capy_tls_set_alpn(struct capy_tls_context *ctx,
                             const char *const *alpn_protocols,
                             size_t alpn_count) {
  size_t i, j;
  if (!ctx) return 0;
  if (!alpn_protocols && alpn_count == 0u) {
    static const char k_default_h1[] = "http/1.1";
    for (j = 0u; k_default_h1[j]; ++j) ctx->alpn_names[0][j] = k_default_h1[j];
    ctx->alpn_names[0][j] = '\0';
    ctx->alpn_ptrs[0] = ctx->alpn_names[0];
    ctx->alpn_count = 1u;
    return 1;
  }
  if (!alpn_protocols || alpn_count == 0u || alpn_count > CAPY_TLS_ALPN_MAX_LIST)
    return 0;
  for (i = 0u; i < alpn_count; ++i) {
    if (!capy_tls_alpn_valid(alpn_protocols[i])) return 0;
    for (j = 0u; alpn_protocols[i][j]; ++j)
      ctx->alpn_names[i][j] = alpn_protocols[i][j];
    ctx->alpn_names[i][j] = '\0';
    ctx->alpn_ptrs[i] = ctx->alpn_names[i];
  }
  ctx->alpn_count = alpn_count;
  return 1;
}

struct capy_tls_context *capy_tls_connect_tcp_alpn(
    int socket_fd,
    const char *hostname,
    const struct capy_tls_config *config,
    const char *const *alpn_protocols,
    size_t alpn_count) {
  struct capy_tls_effective_config effective;
  struct capy_tls_context *prepared;
  capy_tls_err_t backend_err;
  capy_tls_zero_info(&g_capy_tls_last_info);
  if (socket_fd < 0 || !capy_tls_hostname_valid(hostname) ||
      !capy_tls_config_resolve(config, &effective)) {
    capy_tls_record(CAPY_TLS_STATE_ERROR, CAPY_TLS_EINVAL);
    return 0;
  }
  prepared = capy_tls_context_acquire();
  if (!prepared) {
    capy_tls_record(CAPY_TLS_STATE_ERROR, CAPY_TLS_ESTATE);
    return 0;
  }
  if (!capy_tls_context_prepare(prepared, socket_fd, hostname,
                                &effective) ||
      !capy_tls_set_alpn(prepared, alpn_protocols, alpn_count)) {
    capy_tls_context_release(prepared);
    capy_tls_record(CAPY_TLS_STATE_ERROR, CAPY_TLS_EINVAL);
    return 0;
  }
  backend_err = capy_tls_backend_connect(prepared);
#ifdef CAPYOS_TLS_USERLAND_HANDSHAKE
  if (backend_err == CAPY_TLS_OK) {
    /* Handshake established: hand the live context (with its BearSSL
     * engine) back to the caller, who owns it until capy_tls_free. */
    (void)capy_tls_get_security_info(prepared, &g_capy_tls_last_info);
    capy_tls_record(CAPY_TLS_STATE_INIT, CAPY_TLS_OK);
    return prepared;
  }
  capy_tls_context_release(prepared);
  capy_tls_record(CAPY_TLS_STATE_ERROR, backend_err);
  return 0;
#else
  capy_tls_context_release(prepared);
  if (backend_err != CAPY_TLS_EUNSUPPORTED) {
    capy_tls_record(CAPY_TLS_STATE_ERROR, backend_err);
    return 0;
  }
  capy_tls_record(CAPY_TLS_STATE_UNSUPPORTED, CAPY_TLS_EUNSUPPORTED);
  return 0;
#endif
}

struct capy_tls_context *capy_tls_connect_tcp(
    int socket_fd,
    const char *hostname,
    const struct capy_tls_config *config) {
  return capy_tls_connect_tcp_alpn(socket_fd, hostname, config, 0, 0u);
}

int capy_tls_send(struct capy_tls_context *ctx, const void *data, size_t len) {
  if (!ctx || (!data && len > 0)) {
    capy_tls_record(CAPY_TLS_STATE_ERROR, CAPY_TLS_EINVAL);
    return -1;
  }
#ifdef CAPYOS_TLS_USERLAND_HANDSHAKE
  if (!ctx->bearssl_connected) {
    capy_tls_record(CAPY_TLS_STATE_ERROR, CAPY_TLS_ESTATE);
    return -1;
  }
  if (len == 0) return 0;
  if (ctx->tls13_active) {
    int n = capy_t13_send_app(&ctx->tls13, data, len);
    if (n < 0) {
      capy_tls_record(CAPY_TLS_STATE_ERROR, CAPY_TLS_ESTATE);
      return -1;
    }
    capy_tls_record(CAPY_TLS_STATE_INIT, CAPY_TLS_OK);
    return n;
  }
  if (br_sslio_write_all(&ctx->bearssl_io, data, len) < 0 ||
      br_sslio_flush(&ctx->bearssl_io) < 0) {
    capy_tls_record(CAPY_TLS_STATE_ERROR, CAPY_TLS_ESTATE);
    return -1;
  }
  capy_tls_record(CAPY_TLS_STATE_INIT, CAPY_TLS_OK);
  return (int)len;
#else
  capy_tls_record(CAPY_TLS_STATE_UNSUPPORTED, CAPY_TLS_EUNSUPPORTED);
  return -1;
#endif
}

int capy_tls_recv(struct capy_tls_context *ctx, void *buf, size_t len) {
  if (!ctx || !buf || len == 0) {
    capy_tls_record(CAPY_TLS_STATE_ERROR, CAPY_TLS_EINVAL);
    return -1;
  }
#ifdef CAPYOS_TLS_USERLAND_HANDSHAKE
  {
    int r;
    unsigned engine_state;
    if (!ctx->bearssl_connected) {
      capy_tls_record(CAPY_TLS_STATE_ERROR, CAPY_TLS_ESTATE);
      return -1;
    }
    if (ctx->tls13_active) {
      r = capy_t13_recv_app(&ctx->tls13, buf, len);
      if (r > 0) {
        capy_tls_record(CAPY_TLS_STATE_INIT, CAPY_TLS_OK);
        return r;
      }
      if (r == 0) {
        capy_tls_record(CAPY_TLS_STATE_CLOSED, CAPY_TLS_OK);
        return 0;
      }
      capy_tls_record(CAPY_TLS_STATE_ERROR, CAPY_TLS_ESTATE);
      return -1;
    }
    r = br_sslio_read(&ctx->bearssl_io, buf, len);
    if (r >= 0) {
      capy_tls_record(CAPY_TLS_STATE_INIT, CAPY_TLS_OK);
      return r;
    }
    /* A clean peer close (CLOSED with no error) is EOF, not a failure. */
    engine_state = br_ssl_engine_current_state(&ctx->bearssl_client.eng);
    if ((engine_state & BR_SSL_CLOSED) != 0 &&
        br_ssl_engine_last_error(&ctx->bearssl_client.eng) == BR_ERR_OK) {
      capy_tls_record(CAPY_TLS_STATE_CLOSED, CAPY_TLS_OK);
      return 0;
    }
    capy_tls_record(CAPY_TLS_STATE_ERROR, CAPY_TLS_ESTATE);
    return -1;
  }
#else
  capy_tls_record(CAPY_TLS_STATE_UNSUPPORTED, CAPY_TLS_EUNSUPPORTED);
  return -1;
#endif
}

int capy_tls_close(struct capy_tls_context *ctx) {
  if (!ctx) {
    capy_tls_record(CAPY_TLS_STATE_ERROR, CAPY_TLS_EINVAL);
    return -1;
  }
#ifdef CAPYOS_TLS_USERLAND_HANDSHAKE
  if (ctx->bearssl_connected) {
    if (ctx->tls13_active) {
      (void)capy_t13_close(&ctx->tls13);
      ctx->tls13_active = 0;
    } else {
      (void)br_sslio_close(&ctx->bearssl_io);
    }
    ctx->bearssl_connected = 0;
  }
  capy_tls_record(CAPY_TLS_STATE_CLOSED, CAPY_TLS_OK);
  return 0;
#else
  capy_tls_record(CAPY_TLS_STATE_UNSUPPORTED, CAPY_TLS_EUNSUPPORTED);
  return -1;
#endif
}

void capy_tls_free(struct capy_tls_context *ctx) {
  capy_tls_context_release(ctx);
}

capy_tls_err_t capy_tls_last_error(void) {
  return g_capy_tls_last_error;
}

capy_tls_state_t capy_tls_last_state(void) {
  return g_capy_tls_last_state;
}

const char *capy_tls_error_name(capy_tls_err_t err) {
  switch (err) {
    case CAPY_TLS_OK: return "ok";
    case CAPY_TLS_EINVAL: return "invalid-argument";
    case CAPY_TLS_EUNSUPPORTED: return "unsupported";
    case CAPY_TLS_ESTATE: return "bad-state";
    default: return "unknown";
  }
}

const char *capy_tls_state_name(capy_tls_state_t state) {
  switch (state) {
    case CAPY_TLS_STATE_INIT: return "init";
    case CAPY_TLS_STATE_UNSUPPORTED: return "unsupported";
    case CAPY_TLS_STATE_CLOSED: return "closed";
    case CAPY_TLS_STATE_ERROR: return "error";
    default: return "unknown";
  }
}

int capy_tls_get_security_info(
    struct capy_tls_context *ctx,
    struct capy_tls_security_info *info) {
  if (!ctx || !info) {
    capy_tls_record(CAPY_TLS_STATE_ERROR, CAPY_TLS_EINVAL);
    return -1;
  }
  capy_tls_zero_info(info);
#ifdef CAPYOS_TLS_USERLAND_HANDSHAKE
  if (!ctx->bearssl_connected) {
    capy_tls_record(CAPY_TLS_STATE_ERROR, CAPY_TLS_ESTATE);
    return -1;
  }
  info->protocol_version = ctx->backend.negotiated_version;
  info->cipher_suite = ctx->backend.negotiated_cipher;
  info->trust_anchor_count = ctx->backend.trust_anchor_count;
  info->peer_verified = ctx->config.verify_peer ? 1 : 0;
  info->hostname_validated = 1;
  info->custom_anchor_loaded = ctx->config.ca_cert_len > 0u ? 1 : 0;
  info->session_resumed = ctx->backend.session_resumed ? 1 : 0;
  {
    const char *alpn = ctx->tls13_active
                           ? ctx->tls13.alpn
                           : br_ssl_engine_get_selected_protocol(&ctx->bearssl_client.eng);
    if (alpn) {
      size_t i = 0u;
      while (i + 1u < CAPY_TLS_ALPN_MAX_LEN && alpn[i] != '\0') {
        info->alpn[i] = alpn[i];
        ++i;
      }
      info->alpn[i] = '\0';
    }
  }
  g_capy_tls_last_info = *info;
  return 0;
#else
  capy_tls_record(CAPY_TLS_STATE_UNSUPPORTED, CAPY_TLS_EUNSUPPORTED);
  return -1;
#endif
}

int capy_tls_get_last_security_info(struct capy_tls_security_info *info) {
  if (!info) {
    capy_tls_record(CAPY_TLS_STATE_ERROR, CAPY_TLS_EINVAL);
    return -1;
  }
  *info = g_capy_tls_last_info;
  return 0;
}

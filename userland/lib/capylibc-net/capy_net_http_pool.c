/*
 * userland/lib/capylibc-net/capy_net_http_pool.c
 *
 * P13b-1 (Etapa 16B): Bounded HTTP/1.1 Keep-Alive connection pool.
 * Reuses idle TCP/TLS sockets keyed by (scheme, host, port) with strict
 * RFC 9112 persistence validation over the raw header block so framing or
 * Connection: close headers beyond the stored-header cap are never missed.
 */
#include "capy_net_http_pool.h"

#include "capylibc-tls/capy_tls.h"
#include "capylibc/capylibc.h"

#define HTTP_POOL_MAX_CONNS      8u
#define HTTP_POOL_MAX_PER_ORIGIN 4u
#define HTTP_POOL_IDLE_MS        10000u
#define HTTP_POOL_HOST_CAP       256u

extern void capy_http_h2_release_conn(struct capy_tls_context *tls)
    __attribute__((weak));

struct http_pool_slot {
  uint8_t used;
  uint8_t is_https;
  uint16_t port;
  uint64_t last_used_ms;
  uint64_t seq;
  char host[HTTP_POOL_HOST_CAP];
  struct capy_http_client_conn conn;
};

static struct http_pool_slot g_pool[HTTP_POOL_MAX_CONNS];
static uint64_t g_pool_seq = 1u;

static char hp_lower(char c) {
  return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static int hp_eq_ci_range(const char *s, size_t len, const char *lit) {
  size_t i = 0u;
  if (!s || !lit) return 0;
  while (i < len && lit[i]) {
    if (hp_lower(s[i]) != hp_lower(lit[i])) return 0;
    i++;
  }
  return i == len && lit[i] == '\0';
}

static int hp_copy_host(char *dst, size_t cap, const char *src) {
  size_t i = 0u;
  if (!dst || !src || src[0] == '\0') return 0;
  while (src[i]) {
    if (i + 1u >= cap) return 0;
    dst[i] = hp_lower(src[i]);
    i++;
  }
  dst[i] = '\0';
  return 1;
}

static int hp_host_eq(const char *a, const char *b) {
  size_t i = 0u;
  while (a[i] && b[i]) {
    if (hp_lower(a[i]) != hp_lower(b[i])) return 0;
    i++;
  }
  return a[i] == '\0' && b[i] == '\0';
}

void capy_http_conn_close(struct capy_http_client_conn *conn) {
  if (!conn) return;
  if (conn->tls) {
    if (capy_http_h2_release_conn) capy_http_h2_release_conn(conn->tls);
    (void)capy_tls_close(conn->tls);
    capy_tls_free(conn->tls);
    conn->tls = NULL;
  }
  conn->is_h2 = 0u;
  if (conn->fd >= 0) {
    (void)capy_close(conn->fd);
    conn->fd = -1;
  }
}

size_t capy_http_pool_count(void) {
  size_t i, n = 0u;
  for (i = 0u; i < HTTP_POOL_MAX_CONNS; ++i) {
    if (g_pool[i].used) n++;
  }
  return n;
}

void capy_http_pool_close_all(void) {
  size_t i;
  for (i = 0u; i < HTTP_POOL_MAX_CONNS; ++i) {
    if (g_pool[i].used) {
      capy_http_conn_close(&g_pool[i].conn);
      g_pool[i].used = 0u;
      g_pool[i].host[0] = '\0';
    }
  }
}

int capy_http_pool_take(int is_https, const char *host, uint16_t port,
                        uint64_t now_ms, struct capy_http_client_conn *out) {
  size_t i;
  int best = -1;
  if (!host || !host[0] || port == 0u || !out) return 0;
  out->fd = -1;
  out->tls = NULL;
  out->is_h2 = 0u;

  /* Expire stale entries first and pick the most recently used match. */
  for (i = 0u; i < HTTP_POOL_MAX_CONNS; ++i) {
    if (!g_pool[i].used) continue;
    if (now_ms > 0u && g_pool[i].last_used_ms > 0u &&
        now_ms >= g_pool[i].last_used_ms &&
        (now_ms - g_pool[i].last_used_ms) >= HTTP_POOL_IDLE_MS) {
      capy_http_conn_close(&g_pool[i].conn);
      g_pool[i].used = 0u;
      continue;
    }
    if ((int)g_pool[i].is_https == (is_https ? 1 : 0) &&
        g_pool[i].port == port && hp_host_eq(g_pool[i].host, host)) {
      if (best < 0 || g_pool[i].seq > g_pool[best].seq) best = (int)i;
    }
  }
  if (best < 0) return 0;
  *out = g_pool[best].conn;
  g_pool[best].used = 0u;
  g_pool[best].conn.fd = -1;
  g_pool[best].conn.tls = NULL;
  g_pool[best].conn.is_h2 = 0u;
  g_pool[best].host[0] = '\0';
  return (out->fd >= 0) ? 1 : 0;
}

void capy_http_pool_put(int is_https, const char *host, uint16_t port,
                        uint64_t now_ms, struct capy_http_client_conn *conn) {
  size_t i;
  size_t victim = 0u;
  size_t origin_victim = 0u;
  size_t origin_count = 0u;
  int have_origin_victim = 0;
  int free_idx = -1;
  char norm[HTTP_POOL_HOST_CAP];
  if (!conn || conn->fd < 0) return;
  if (port == 0u || !hp_copy_host(norm, sizeof(norm), host)) {
    capy_http_conn_close(conn);
    return;
  }
  for (i = 0u; i < HTTP_POOL_MAX_CONNS; ++i) {
    if (!g_pool[i].used) {
      if (free_idx < 0) free_idx = (int)i;
      continue;
    }
    if ((int)g_pool[i].is_https == (is_https ? 1 : 0) &&
        g_pool[i].port == port && hp_host_eq(g_pool[i].host, norm)) {
      origin_count++;
      if (!have_origin_victim || g_pool[i].seq < g_pool[origin_victim].seq) {
        origin_victim = i;
        have_origin_victim = 1;
      }
    }
    if (g_pool[i].seq < g_pool[victim].seq) victim = i;
  }
  if (origin_count >= HTTP_POOL_MAX_PER_ORIGIN && have_origin_victim) {
    capy_http_conn_close(&g_pool[origin_victim].conn);
    free_idx = (int)origin_victim;
  } else if (free_idx < 0) {
    capy_http_conn_close(&g_pool[victim].conn);
    free_idx = (int)victim;
  }
  g_pool[free_idx].used = 1u;
  g_pool[free_idx].is_https = is_https ? 1u : 0u;
  g_pool[free_idx].port = port;
  g_pool[free_idx].last_used_ms = now_ms;
  g_pool[free_idx].seq = g_pool_seq++;
  (void)hp_copy_host(g_pool[free_idx].host, sizeof(g_pool[free_idx].host), norm);
  g_pool[free_idx].conn = *conn;
  conn->fd = -1;
  conn->tls = NULL;
  conn->is_h2 = 0u;
}

static int hp_header_has_token(const char *val, size_t len, const char *tok) {
  size_t i = 0u;
  while (i < len) {
    size_t start, end;
    while (i < len && (val[i] == ' ' || val[i] == '\t' || val[i] == ',')) i++;
    start = i;
    while (i < len && val[i] != ',') i++;
    end = i;
    while (end > start && (val[end - 1u] == ' ' || val[end - 1u] == '\t')) end--;
    if (end > start && hp_eq_ci_range(val + start, end - start, tok)) return 1;
  }
  return 0;
}

int capy_http_response_keep_alive(const char *head_buf, size_t status_end,
                                  size_t header_end, int chunked,
                                  int cl_known) {
  int is_http11 = 0;
  int seen_close = 0;
  int seen_ka = 0;
  size_t i;

  if (!head_buf || header_end < status_end) return 0;
  /* Self-delimiting response framing is mandatory for connection reuse. */
  if (!chunked && !cl_known) return 0;
  if (status_end >= 8u && hp_eq_ci_range(head_buf, 8u, "HTTP/1.1")) {
    is_http11 = 1;
  } else if (!(status_end >= 8u && hp_eq_ci_range(head_buf, 8u, "HTTP/1.0"))) {
    return 0;
  }

  i = status_end;
  while (i < header_end) {
    size_t ls = i, le, colon;
    while (i < header_end && head_buf[i] != '\n') i++;
    if (i >= header_end) break;
    le = i++;
    if (le > ls && head_buf[le - 1u] == '\r') le--;
    if (le == ls) break;
    colon = ls;
    while (colon < le && head_buf[colon] != ':') colon++;
    if (colon >= le) continue;
    if (hp_eq_ci_range(head_buf + ls, colon - ls, "Connection")) {
      const char *v = head_buf + colon + 1u;
      size_t vlen = le - (colon + 1u);
      if (hp_header_has_token(v, vlen, "close")) seen_close = 1;
      if (hp_header_has_token(v, vlen, "keep-alive")) seen_ka = 1;
    }
  }
  if (seen_close) return 0;
  return is_http11 ? 1 : seen_ka;
}

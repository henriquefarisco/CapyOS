#include "capy_tls_internal.h"

#ifdef CAPYOS_TLS_USERLAND_HANDSHAKE
#include "capylibc/capylibc.h"
#endif

struct capy_tls_session_entry {
  char hostname[CAPY_TLS_HOSTNAME_BUFFER_LEN];
  int verify_peer;
  uint64_t anchor_hash;
  uint64_t stored_sec;
  uint64_t last_used_seq;
  int valid;
  struct capy_tls_session_record record;
#ifdef CAPYOS_TLS_USERLAND_HANDSHAKE
  br_ssl_session_parameters bearssl_params;
#endif
};

static struct capy_tls_session_entry g_tls_sessions[CAPY_TLS_SESSION_CACHE_SLOTS];
static struct capy_tls_session_cache_stats g_tls_cache_stats;
static uint64_t g_tls_lru_seq = 0ULL;
static uint64_t (*g_tls_test_clock)(void) = 0;

void capy_tls_secure_zero(void *ptr, size_t len) {
  volatile uint8_t *p = (volatile uint8_t *)ptr;
  if (!p) return;
  for (size_t i = 0u; i < len; ++i) {
    p[i] = 0u;
  }
}

uint64_t capy_tls_fnv1a64(const void *data, size_t len) {
  const uint8_t *p = (const uint8_t *)data;
  uint64_t h = 14695981039346656037ULL;
  if (!p || len == 0u) return 0ULL;
  for (size_t i = 0u; i < len; ++i) {
    h ^= (uint64_t)p[i];
    h *= 1099511628211ULL;
  }
  return h;
}

static uint64_t capy_tls_now_sec(void) {
  if (g_tls_test_clock) {
    return g_tls_test_clock();
  }
#ifdef CAPYOS_TLS_USERLAND_HANDSHAKE
  long t = capy_clock_realtime();
  return t > 0 ? (uint64_t)t : 0ULL;
#else
  return 1ULL;
#endif
}

static int capy_tls_host_eq(const char *a, const char *b) {
  size_t i = 0u;
  if (!a || !b) return 0;
  while (a[i] != '\0' && b[i] != '\0') {
    if (a[i] != b[i]) return 0;
    ++i;
  }
  return a[i] == b[i] ? 1 : 0;
}

static void capy_tls_copy_bounded(char *dst, size_t cap, const char *src) {
  size_t i = 0u;
  if (!dst || cap == 0u) return;
  if (!src) {
    dst[0] = '\0';
    return;
  }
  while (i + 1u < cap && src[i] != '\0') {
    dst[i] = src[i];
    ++i;
  }
  dst[i] = '\0';
}

static void capy_tls_clear_entry(struct capy_tls_session_entry *e) {
  if (!e) return;
  capy_tls_secure_zero(&e->record, sizeof(e->record));
#ifdef CAPYOS_TLS_USERLAND_HANDSHAKE
  capy_tls_secure_zero(&e->bearssl_params, sizeof(e->bearssl_params));
#endif
  capy_tls_secure_zero(e->hostname, sizeof(e->hostname));
  e->verify_peer = 0;
  e->anchor_hash = 0ULL;
  e->stored_sec = 0ULL;
  e->last_used_seq = 0ULL;
  e->valid = 0;
}

static int capy_tls_entry_expired(const struct capy_tls_session_entry *e,
                                  uint64_t now_sec) {
  if (!e || !e->valid) return 0;
  if (now_sec < e->stored_sec) return 1;
  return (now_sec - e->stored_sec) > CAPY_TLS_SESSION_TTL_SEC ? 1 : 0;
}

void capy_tls_session_cache_set_clock_for_test(uint64_t (*clock_fn)(void)) {
  g_tls_test_clock = clock_fn;
}

void capy_tls_session_cache_clear(void) {
  for (uint32_t i = 0u; i < CAPY_TLS_SESSION_CACHE_SLOTS; ++i) {
    capy_tls_clear_entry(&g_tls_sessions[i]);
  }
  capy_tls_secure_zero(&g_tls_cache_stats, sizeof(g_tls_cache_stats));
  g_tls_lru_seq = 0ULL;
}

int capy_tls_session_cache_lookup(const char *hostname, int verify_peer,
                                  uint64_t anchor_hash,
                                  struct capy_tls_session_record *out_rec,
                                  void *out_bearssl_params) {
  uint64_t now = capy_tls_now_sec();
  if (!hostname || hostname[0] == '\0') {
    g_tls_cache_stats.misses++;
    return 0;
  }
  for (uint32_t i = 0u; i < CAPY_TLS_SESSION_CACHE_SLOTS; ++i) {
    struct capy_tls_session_entry *e = &g_tls_sessions[i];
    if (!e->valid) continue;
    if (capy_tls_entry_expired(e, now)) {
      capy_tls_clear_entry(e);
      g_tls_cache_stats.expirations++;
      continue;
    }
    if (e->verify_peer == verify_peer &&
        e->anchor_hash == anchor_hash &&
        capy_tls_host_eq(e->hostname, hostname)) {
      e->last_used_seq = ++g_tls_lru_seq;
      if (out_rec) *out_rec = e->record;
#ifdef CAPYOS_TLS_USERLAND_HANDSHAKE
      if (out_bearssl_params) {
        *(br_ssl_session_parameters *)out_bearssl_params = e->bearssl_params;
      }
#else
      (void)out_bearssl_params;
#endif
      g_tls_cache_stats.hits++;
      return 1;
    }
  }
  g_tls_cache_stats.misses++;
  return 0;
}

void capy_tls_session_cache_store(const char *hostname, int verify_peer,
                                  uint64_t anchor_hash,
                                  const struct capy_tls_session_record *rec,
                                  const void *bearssl_params) {
  uint64_t now = capy_tls_now_sec();
  uint32_t target = 0u;
  uint64_t oldest_seq = UINT64_MAX;
  int found_free = 0;

  if (!hostname || hostname[0] == '\0' || (!rec && !bearssl_params)) {
    return;
  }

  for (uint32_t i = 0u; i < CAPY_TLS_SESSION_CACHE_SLOTS; ++i) {
    struct capy_tls_session_entry *e = &g_tls_sessions[i];
    if (e->valid && capy_tls_entry_expired(e, now)) {
      capy_tls_clear_entry(e);
      g_tls_cache_stats.expirations++;
    }
    if (e->valid && e->verify_peer == verify_peer &&
        e->anchor_hash == anchor_hash &&
        capy_tls_host_eq(e->hostname, hostname)) {
      target = i;
      found_free = 1;
      break;
    }
    if (!e->valid && !found_free) {
      target = i;
      found_free = 1;
    } else if (e->valid && !found_free && e->last_used_seq < oldest_seq) {
      oldest_seq = e->last_used_seq;
      target = i;
    }
  }

  struct capy_tls_session_entry *dst = &g_tls_sessions[target];
  if (!found_free && dst->valid) {
    capy_tls_clear_entry(dst);
    g_tls_cache_stats.evictions++;
  } else {
    capy_tls_clear_entry(dst);
  }

  capy_tls_copy_bounded(dst->hostname, sizeof(dst->hostname), hostname);
  dst->verify_peer = verify_peer;
  dst->anchor_hash = anchor_hash;
  dst->stored_sec = now;
  dst->last_used_seq = ++g_tls_lru_seq;
  dst->valid = 1;
  if (rec) {
    dst->record = *rec;
  }
#ifdef CAPYOS_TLS_USERLAND_HANDSHAKE
  if (bearssl_params) {
    dst->bearssl_params = *(const br_ssl_session_parameters *)bearssl_params;
  }
#else
  (void)bearssl_params;
#endif
  g_tls_cache_stats.stores++;
}

void capy_tls_session_cache_stats(struct capy_tls_session_cache_stats *out) {
  uint64_t now = capy_tls_now_sec();
  uint32_t active = 0u;
  if (!out) return;
  for (uint32_t i = 0u; i < CAPY_TLS_SESSION_CACHE_SLOTS; ++i) {
    if (g_tls_sessions[i].valid) {
      if (capy_tls_entry_expired(&g_tls_sessions[i], now)) {
        capy_tls_clear_entry(&g_tls_sessions[i]);
        g_tls_cache_stats.expirations++;
      } else {
        active++;
      }
    }
  }
  *out = g_tls_cache_stats;
  out->capacity = CAPY_TLS_SESSION_CACHE_SLOTS;
  out->active_entries = active;
}

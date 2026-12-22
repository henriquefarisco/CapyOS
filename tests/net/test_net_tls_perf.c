#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "capy_tls_internal.h"
#include "capylibc-tls/capy_tls.h"
#include "kernel/spinlock.h"
#include "net/tcp.h"

void *kalloc(size_t size) { return calloc(1u, size); }
void kfree(void *ptr) { free(ptr); }
void spin_lock(struct spinlock *lock) { if (lock) lock->locked = 1; }
void spin_unlock(struct spinlock *lock) { if (lock) lock->locked = 0; }
void spin_lock_irqsave(struct spinlock *lock, uint64_t *flags) {
  if (flags) *flags = 0;
  spin_lock(lock);
}
void spin_unlock_irqrestore(struct spinlock *lock, uint64_t flags) {
  (void)flags;
  spin_unlock(lock);
}
int spin_trylock(struct spinlock *lock) { (void)lock; return 1; }
void csprng_fill(void *buf, size_t len) {
  uint8_t *p = (uint8_t *)buf;
  for (size_t i = 0u; i < len; ++i) p[i] = (uint8_t)(i + 1u);
}
void csprng_get_bytes(void *buf, size_t len) { csprng_fill(buf, len); }
int net_stack_send_ipv4(uint8_t protocol, uint32_t dst_ip,
                        const uint8_t *payload, size_t payload_len) {
  (void)protocol;
  (void)dst_ip;
  (void)payload;
  (void)payload_len;
  return 0;
}

static uint64_t g_fake_sec = 1000ULL;
static uint64_t fake_clock(void) { return g_fake_sec; }

int main(void) {
  /* 1. TCP dynamic WSCALE computation. */
  assert(tcp_compute_wscale_for_buf(32768u) == 0u);
  assert(tcp_compute_wscale_for_buf(65535u) == 0u);
  assert(tcp_compute_wscale_for_buf(65536u) == 1u);
  assert(tcp_compute_wscale_for_buf(512u * 1024u) == 4u);
  assert(tcp_compute_wscale_for_buf(1024u * 1024u) == 5u);
  assert(tcp_compute_wscale_for_buf(0xFFFFFFFFu) <= 14u);

  /* 2. TCP snd_wnd pacing helper. */
  assert(tcp_effective_send_chunk(4096u, 0u, 1460u, 5000u) == 1460u);
  assert(tcp_effective_send_chunk(4096u, 3500u, 1460u, 5000u) == 596u);
  assert(tcp_effective_send_chunk(4096u, 4096u, 1460u, 5000u) == 0u);
  assert(tcp_effective_send_chunk(0u, 0u, 1460u, 2000u) == 1460u);
  assert(tcp_effective_send_chunk(0u, 100u, 1460u, 2000u) == 0u);

  /* 3. BearSSL session cache: store, hit, isolation, LRU eviction, 300s TTL. */
  capy_tls_session_cache_set_clock_for_test(fake_clock);
  capy_tls_session_cache_clear();

  struct capy_tls_session_record rec, out;
  memset(&rec, 0, sizeof(rec));
  rec.session_id_len = 8u;
  memcpy(rec.session_id, "SESS0001", 8u);
  rec.version = 0x0303u;
  rec.cipher_suite = 0xC02Fu;

  capy_tls_session_cache_store("alpha.example", 1, 0x1111ULL, &rec, NULL);
  memset(&out, 0, sizeof(out));
  assert(capy_tls_session_cache_lookup("alpha.example", 1, 0x1111ULL, &out, NULL) == 1);
  assert(memcmp(out.session_id, "SESS0001", 8u) == 0);
  /* Verify peer / anchor hash isolation prevents cross-policy session reuse. */
  assert(capy_tls_session_cache_lookup("alpha.example", 0, 0x1111ULL, &out, NULL) == 0);
  assert(capy_tls_session_cache_lookup("alpha.example", 1, 0x2222ULL, &out, NULL) == 0);

  /* Fill beyond 8 slots -> LRU eviction must evict oldest unused host. */
  char host[32];
  for (int i = 0; i < 9; ++i) {
    snprintf(host, sizeof(host), "host%d.example", i);
    rec.session_id[7] = (uint8_t)('A' + i);
    g_fake_sec += 1ULL;
    capy_tls_session_cache_store(host, 1, 0x1111ULL, &rec, NULL);
  }
  struct capy_tls_session_cache_stats st;
  capy_tls_session_cache_stats(&st);
  assert(st.capacity == CAPY_TLS_SESSION_CACHE_SLOTS);
  assert(st.active_entries == CAPY_TLS_SESSION_CACHE_SLOTS);
  assert(st.evictions >= 2u);
  assert(capy_tls_session_cache_lookup("alpha.example", 1, 0x1111ULL, &out, NULL) == 0);

  /* Advance past 300s TTL -> all remaining entries expire. */
  g_fake_sec += CAPY_TLS_SESSION_TTL_SEC + 10ULL;
  assert(capy_tls_session_cache_lookup("host8.example", 1, 0x1111ULL, &out, NULL) == 0);
  capy_tls_session_cache_stats(&st);
  assert(st.active_entries == 0u);
  assert(st.expirations >= 1u);

  capy_tls_session_cache_clear();
  capy_tls_session_cache_stats(&st);
  assert(st.hits == 0u && st.stores == 0u && st.active_entries == 0u);

  puts("[ok] test_net_tls_perf");
  return 0;
}

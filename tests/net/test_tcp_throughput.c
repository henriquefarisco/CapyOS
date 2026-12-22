#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kernel/spinlock.h"
#include "net/stack.h"
#include "net/tcp.h"

static int g_failures = 0;
#define CHECK(cond, msg)                                                      \
  do {                                                                        \
    if (!(cond)) {                                                            \
      fprintf(stderr, "FAIL: %s (%s:%d)\n", (msg), __FILE__, __LINE__);       \
      ++g_failures;                                                           \
    }                                                                         \
  } while (0)

struct captured_tx {
  uint8_t data[1600];
  size_t len;
};

static struct captured_tx g_tx[64];
static uint32_t g_tx_count = 0;

void *kalloc(size_t size) { return calloc(1, size); }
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

void csprng_get_bytes(void *buf, size_t len) {
  uint8_t *p = (uint8_t *)buf;
  for (size_t i = 0; i < len; ++i) p[i] = (uint8_t)(0x10u + i);
}

int net_stack_send_ipv4(uint8_t protocol, uint32_t dst_ip,
                        const uint8_t *payload, size_t len) {
  (void)protocol;
  (void)dst_ip;
  if (g_tx_count < 64u && len <= sizeof(g_tx[0].data)) {
    memcpy(g_tx[g_tx_count].data, payload, len);
    g_tx[g_tx_count].len = len;
    g_tx_count++;
  }
  return 0;
}

static uint16_t be16(const uint8_t *p) {
  return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}
static uint32_t be32(const uint8_t *p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
         ((uint32_t)p[2] << 8) | p[3];
}

static uint16_t ref_tcp_checksum(uint32_t src_ip, uint32_t dst_ip,
                                 const uint8_t *tcp_data, size_t tcp_len) {
  uint32_t sum = 0;
  sum += (src_ip >> 16) & 0xFFFFu;
  sum += src_ip & 0xFFFFu;
  sum += (dst_ip >> 16) & 0xFFFFu;
  sum += dst_ip & 0xFFFFu;
  sum += 6u;
  sum += (uint16_t)tcp_len;
  for (size_t i = 0; i + 1 < tcp_len; i += 2) {
    sum += ((uint32_t)tcp_data[i] << 8) | tcp_data[i + 1];
  }
  if (tcp_len & 1u) sum += (uint32_t)tcp_data[tcp_len - 1] << 8;
  while (sum >> 16) sum = (sum & 0xFFFFu) + (sum >> 16);
  return (uint16_t)~sum;
}

static size_t build_peer_seg(uint8_t *out, uint32_t src_ip, uint32_t dst_ip,
                             uint16_t sport, uint16_t dport, uint32_t seq,
                             uint32_t ack, uint8_t flags, uint16_t win,
                             const uint8_t *opts, size_t opt_len,
                             const uint8_t *payload, size_t pay_len) {
  size_t hdr_len = 20u + opt_len;
  memset(out, 0, hdr_len);
  out[0] = (uint8_t)(sport >> 8); out[1] = (uint8_t)sport;
  out[2] = (uint8_t)(dport >> 8); out[3] = (uint8_t)dport;
  out[4] = (uint8_t)(seq >> 24); out[5] = (uint8_t)(seq >> 16);
  out[6] = (uint8_t)(seq >> 8);  out[7] = (uint8_t)seq;
  out[8] = (uint8_t)(ack >> 24); out[9] = (uint8_t)(ack >> 16);
  out[10] = (uint8_t)(ack >> 8); out[11] = (uint8_t)ack;
  out[12] = (uint8_t)((hdr_len / 4u) << 4);
  out[13] = flags;
  out[14] = (uint8_t)(win >> 8); out[15] = (uint8_t)win;
  if (opt_len) memcpy(out + 20u, opts, opt_len);
  if (pay_len) memcpy(out + hdr_len, payload, pay_len);
  uint16_t csum = ref_tcp_checksum(src_ip, dst_ip, out, hdr_len + pay_len);
  out[16] = (uint8_t)(csum >> 8);
  out[17] = (uint8_t)csum;
  return hdr_len + pay_len;
}

int main(void) {
  const uint32_t local_ip = 0x0A00020Fu;
  const uint32_t peer_ip = 0x01020304u;
  uint8_t pkt[1600];

  tcp_init();
  g_tx_count = 0;
  int cid = tcp_open(local_ip, 50000u, peer_ip, 443u, 0);
  CHECK(cid >= 0, "tcp_open succeeds");
  CHECK(g_tx_count == 1u && g_tx[0].len == 28u, "SYN emits 28B header with MSS+WSCALE");
  CHECK(g_tx[0].data[20] == 2u && g_tx[0].data[25] == 3u && g_tx[0].data[27] == TCP_RCV_WSCALE_DEFAULT,
        "SYN carries WSCALE=4");
  CHECK(be16(g_tx[0].data + 14u) == 65535u, "SYN raw window is unscaled");

  uint32_t iss = be32(g_tx[0].data + 4u);
  uint8_t synack_opts[8] = {2, 4, 0x05, 0xB4, 1, 3, 3, 7};
  size_t slen = build_peer_seg(pkt, peer_ip, local_ip, 443u, 50000u,
                               1000u, iss + 1u, TCP_FLAG_SYN | TCP_FLAG_ACK,
                               4096u, synack_opts, sizeof(synack_opts), NULL, 0);
  tcp_receive_segment(peer_ip, local_ip, pkt, slen);
  CHECK(tcp_connection_state(cid) == TCP_STATE_ESTABLISHED, "handshake enters ESTABLISHED");
  CHECK(g_tx_count == 2u && be16(g_tx[1].data + 14u) == (TCP_RECV_BUF_DEFAULT >> 4),
        "post-SYN ACK advertises 512KiB>>4 scaled window");

  /* Verify 64-bit checksum matches reference across odd/even lengths + delayed ACK batching. */
  g_tx_count = 0;
  uint32_t peer_seq = 1001u;
  uint8_t pay[513];
  for (int i = 0; i < 513; ++i) pay[i] = (uint8_t)(i * 7 + 3);
  for (int seg = 0; seg < 3; ++seg) {
    size_t l = build_peer_seg(pkt, peer_ip, local_ip, 443u, 50000u,
                              peer_seq, iss + 1u, TCP_FLAG_ACK, 4096u, NULL, 0,
                              pay, 513u);
    tcp_receive_segment(peer_ip, local_ip, pkt, l);
    peer_seq += 513u;
  }
  CHECK(g_tx_count == 0u, "first 3 in-order segments batch delayed ACK");
  tcp_flush_acks();
  CHECK(g_tx_count == 1u && be32(g_tx[0].data + 8u) == peer_seq,
        "tcp_flush_acks emits single ACK covering all 3 segments");
  uint8_t batch_drain[1600];
  int drained = tcp_recv(cid, batch_drain, sizeof(batch_drain));
  CHECK(drained == 1539 && memcmp(batch_drain, pay, 513u) == 0 &&
            memcmp(batch_drain + 513u, pay, 513u) == 0 &&
            memcmp(batch_drain + 1026u, pay, 513u) == 0,
        "batched segments yield exact payload across 64-bit checksum");

  /* Verify out-of-order burst + overlap duplicate + OOO FIN reassembly across wrap. */
  uint8_t big_out[1460];
  memset(big_out, 0x5A, sizeof(big_out));
  for (uint32_t iter = 0; iter < 900u; ++iter) {
    /* Receive 1000B out-of-order after missing 500B hole, plus OOO FIN. */
    uint8_t chunk[1500];
    for (size_t k = 0; k < 1500u; ++k) chunk[k] = (uint8_t)((iter + k) & 0xFFu);
    size_t l2 = build_peer_seg(pkt, peer_ip, local_ip, 443u, 50000u,
                               peer_seq + 500u, iss + 1u, TCP_FLAG_ACK, 4096u,
                               NULL, 0, chunk + 500u, 700u);
    tcp_receive_segment(peer_ip, local_ip, pkt, l2);
    size_t l1 = build_peer_seg(pkt, peer_ip, local_ip, 443u, 50000u,
                               peer_seq, iss + 1u, TCP_FLAG_ACK, 4096u,
                               NULL, 0, chunk, 700u); /* overlaps 200B */
    tcp_receive_segment(peer_ip, local_ip, pkt, l1);
    CHECK(tcp_available(cid) >= 1200u, "gap-fill + overlapping OOO merges contiguous span");
    uint8_t got[1200];
    int r = tcp_recv(cid, got, sizeof(got));
    CHECK(r == 1200 && memcmp(got, chunk, 1200u) == 0,
          "ring wrap read delivers exact reassembled bytes");
    peer_seq += 1200u;
  }
  CHECK(tcp_is_healthy_idle(cid) == 1, "drained connection reports healthy idle");

  /* Out-of-order FIN followed by final missing chunk cleanly transitions to CLOSE_WAIT. */
  uint8_t fin_tail[16];
  for (int i = 0; i < 16; ++i) fin_tail[i] = (uint8_t)(0xC0 + i);
  size_t lf = build_peer_seg(pkt, peer_ip, local_ip, 443u, 50000u,
                             peer_seq + 8u, iss + 1u, TCP_FLAG_ACK | TCP_FLAG_FIN,
                             4096u, NULL, 0, fin_tail + 8, 8u);
  tcp_receive_segment(peer_ip, local_ip, pkt, lf);
  CHECK(tcp_connection_state(cid) == TCP_STATE_ESTABLISHED, "OOO FIN waits for gap");
  size_t lg = build_peer_seg(pkt, peer_ip, local_ip, 443u, 50000u,
                             peer_seq, iss + 1u, TCP_FLAG_ACK,
                             4096u, NULL, 0, fin_tail, 8u);
  tcp_receive_segment(peer_ip, local_ip, pkt, lg);
  CHECK(tcp_connection_state(cid) == TCP_STATE_CLOSE_WAIT, "gap fill completes OOO FIN");
  uint8_t tail_out[32];
  CHECK(tcp_recv(cid, tail_out, sizeof(tail_out)) == 16 &&
        memcmp(tail_out, fin_tail, 16u) == 0, "OOO FIN payload preserved verbatim");
  CHECK(tcp_is_healthy_idle(cid) == 0, "CLOSE_WAIT connection rejected from idle pool");

  tcp_close(cid);

  /* P12b-1: listener spawns independent child slots without mutating listener. */
  {
    int lid = tcp_listen(local_ip, 8080u, 9);
    uint32_t c1_ip = 0x0A000231u, c2_ip = 0x0A000232u, rip = 0u, rip2 = 0u;
    uint16_t rport = 0u;
    int ch1, ch2, c1_cid;
    uint32_t iss1, iss2;
    size_t lsyn, lack, ldata;
    uint8_t hello[5] = {'h', 'e', 'l', 'l', 'o'}, rx[8];
    g_tx_count = 0u;
    CHECK(lid >= 0 && tcp_connection_state(lid) == TCP_STATE_LISTEN, "tcp_listen enters LISTEN");
    CHECK(tcp_accept_ready(lid) == 0 && tcp_accept(lid, &rip, &rport) < 0, "empty listen queue");
    lsyn = build_peer_seg(pkt, c1_ip, local_ip, 41001u, 8080u, 1000u, 0u,
                          TCP_FLAG_SYN, 4096u, NULL, 0, NULL, 0);
    tcp_receive_segment(c1_ip, local_ip, pkt, lsyn);
    CHECK(tcp_connection_state(lid) == TCP_STATE_LISTEN, "listener remains LISTEN after SYN 1");
    CHECK(g_tx_count == 1u && (g_tx[0].data[13] & (TCP_FLAG_SYN | TCP_FLAG_ACK)) == (TCP_FLAG_SYN | TCP_FLAG_ACK), "SYN-ACK 1 sent");
    iss1 = be32(g_tx[0].data + 4);
    lsyn = build_peer_seg(pkt, c2_ip, local_ip, 41002u, 8080u, 2000u, 0u,
                          TCP_FLAG_SYN, 4096u, NULL, 0, NULL, 0);
    tcp_receive_segment(c2_ip, local_ip, pkt, lsyn);
    CHECK(g_tx_count == 2u, "SYN-ACK 2 sent");
    iss2 = be32(g_tx[1].data + 4);
    lack = build_peer_seg(pkt, c1_ip, local_ip, 41001u, 8080u, 1001u, iss1 + 1u,
                          TCP_FLAG_ACK, 4096u, NULL, 0, NULL, 0);
    tcp_receive_segment(c1_ip, local_ip, pkt, lack);
    lack = build_peer_seg(pkt, c2_ip, local_ip, 41002u, 8080u, 2001u, iss2 + 1u,
                          TCP_FLAG_ACK, 4096u, NULL, 0, NULL, 0);
    tcp_receive_segment(c2_ip, local_ip, pkt, lack);
    CHECK(tcp_accept_ready(lid) == 1, "listener reports accept ready");
    ch1 = tcp_accept(lid, &rip, &rport);
    CHECK(ch1 >= 0 && ch1 != lid, "accepted child 1 distinct from listener");
    ch2 = tcp_accept(lid, &rip2, &rport);
    CHECK(ch2 >= 0 && ch2 != lid && ch2 != ch1, "accepted child 2 distinct from listener and child 1");
    CHECK((rip == c1_ip && rip2 == c2_ip) || (rip == c2_ip && rip2 == c1_ip), "both peers accepted");
    CHECK(tcp_accept_ready(lid) == 0, "accept queue drained");
    ldata = build_peer_seg(pkt, c1_ip, local_ip, 41001u, 8080u, 1001u, iss1 + 1u,
                           TCP_FLAG_ACK, 4096u, NULL, 0, hello, 5u);
    tcp_receive_segment(c1_ip, local_ip, pkt, ldata);
    c1_cid = (rip == c1_ip) ? ch1 : ch2;
    CHECK(tcp_recv(c1_cid, rx, sizeof(rx)) == 5 && memcmp(rx, hello, 5u) == 0,
          "accepted child receives exact client payload");
    tcp_close(ch1);
    tcp_close(ch2);
    tcp_close(lid);
  }

  /* P12b-2a: 32 concurrent TCP connections against one listener. */
  {
    int lid = tcp_listen(local_ip, 9090u, 10);
    int ch[32];
    uint32_t iss[32];
    uint32_t ip_map[32];
    CHECK(lid >= 0, "32x listener opened");
    for (uint32_t k = 0u; k < 32u; ++k) {
      uint32_t cip = 0x0A000301u + k;
      uint16_t cp = (uint16_t)(42000u + k);
      size_t ls, la;
      g_tx_count = 0u;
      ls = build_peer_seg(pkt, cip, local_ip, cp, 9090u, 5000u + k * 10u, 0u,
                          TCP_FLAG_SYN, 4096u, NULL, 0, NULL, 0);
      tcp_receive_segment(cip, local_ip, pkt, ls);
      CHECK(g_tx_count == 1u &&
                (g_tx[0].data[13] & (TCP_FLAG_SYN | TCP_FLAG_ACK)) ==
                    (TCP_FLAG_SYN | TCP_FLAG_ACK),
            "32x SYN-ACK emitted");
      iss[k] = be32(g_tx[0].data + 4);
      la = build_peer_seg(pkt, cip, local_ip, cp, 9090u, 5001u + k * 10u,
                          iss[k] + 1u, TCP_FLAG_ACK, 4096u, NULL, 0, NULL, 0);
      tcp_receive_segment(cip, local_ip, pkt, la);
    }
    for (uint32_t k = 0u; k < 32u; ++k) {
      uint32_t rip = 0u;
      uint16_t rp = 0u;
      ch[k] = tcp_accept(lid, &rip, &rp);
      ip_map[k] = rip;
      CHECK(ch[k] >= 0 && ch[k] != lid, "32x child accepted");
    }
    CHECK(tcp_accept_ready(lid) == 0, "32x accept queue empty");
    for (uint32_t k = 0u; k < 32u; ++k) {
      uint32_t cip = 0x0A000301u + k;
      uint16_t cp = (uint16_t)(42000u + k);
      uint8_t msg[8], rx[16];
      size_t ld;
      int target = -1;
      for (int b = 0; b < 8; ++b) msg[b] = (uint8_t)(0x41u + ((k + (uint32_t)b) % 26u));
      ld = build_peer_seg(pkt, cip, local_ip, cp, 9090u, 5001u + k * 10u,
                          iss[k] + 1u, TCP_FLAG_ACK, 4096u, NULL, 0, msg, 8u);
      tcp_receive_segment(cip, local_ip, pkt, ld);
      for (uint32_t j = 0u; j < 32u; ++j) {
        if (ip_map[j] == cip) { target = ch[j]; break; }
      }
      CHECK(target >= 0 && tcp_recv(target, rx, sizeof(rx)) == 8 &&
                memcmp(rx, msg, 8u) == 0,
            "32x payload isolated per connection");
    }
    CHECK(tcp_send_window_ack(-1) == -1, "window ack rejects negative conn id");
    CHECK(tcp_send_window_ack(ch[0]) == 0, "window ack succeeds on established conn");
    for (uint32_t k = 0u; k < 32u; ++k) tcp_close(ch[k]);
    CHECK(tcp_connection_state(ch[0]) == TCP_STATE_FIN_WAIT_1, "closed conn enters FIN_WAIT_1");
    for (int t = 0; t < 31; ++t) tcp_timer_tick();
    CHECK(tcp_connection_state(ch[0]) == TCP_STATE_CLOSED, "stale FIN_WAIT_1 reaped by tcp_timer_tick");
    tcp_close(lid);
  }
  if (g_failures == 0) printf("[PASS] test_tcp_throughput\n");
  return g_failures;
}

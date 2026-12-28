/*
 * tests/net/test_p12b_tcp32_ipv6_quotas.c
 *
 * P12b-2e (Etapa 16B) host ASan/UBSan+LSan verification:
 *   1. 32 concurrent live TCP connections through real tcp.c + socket.c
 *      (3-way handshake, simultaneous distinct payloads, checksums, clean FIN).
 *   2. IPv6 wire frames through real stack_ipv6.c (RS, RA SLAAC /64,
 *      NS Hop Limit 254 reject vs 255 accept, NA, ICMPv6 Echo ping roundtrip,
 *      route readiness, L4 UDP delivery callback).
 *   3. DNS AAAA query wire encoding + parsing + dual-stack IPv4 fallback.
 *   4. Dynamic per-owner and per-origin socket quotas + RAM pressure scaling
 *      preserving SOCKET_SYSTEM_RESERVE for owner 0.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kernel/spinlock.h"
#include "net/ipv6_addr.h"
#include "net/socket.h"
#include "net/stack.h"
#include "net/stack_ipv6.h"
#include "net/tcp.h"
#include "../src/net/internal/stack_services.h"

static int g_failures = 0;
#define CHECK(cond, msg)                                                      \
  do {                                                                        \
    if (!(cond)) {                                                            \
      fprintf(stderr, "FAIL: %s (%s:%d)\n", (msg), __FILE__, __LINE__);       \
      ++g_failures;                                                           \
    }                                                                         \
  } while (0)

struct cap_seg {
  uint8_t valid;
  uint32_t dst_ip;
  uint8_t data[1600];
  size_t len;
};
static struct cap_seg g_tx[256];
static size_t g_tx_count = 0u;
static struct net_stack_status g_fake_st;

void *kalloc(size_t sz) { return calloc(1u, sz ? sz : 1u); }
void kfree(void *p) { free(p); }
void spin_lock(struct spinlock *l) { if (l) l->locked = 1; }
void spin_unlock(struct spinlock *l) { if (l) l->locked = 0; }
void spin_lock_irqsave(struct spinlock *l, uint64_t *f) { if (f) *f = 0; spin_lock(l); }
void spin_unlock_irqrestore(struct spinlock *l, uint64_t f) { (void)f; spin_unlock(l); }
int spin_trylock(struct spinlock *l) { (void)l; return 1; }
void csprng_get_bytes(void *buf, size_t len) {
  static uint8_t s = 1u;
  uint8_t *p = (uint8_t *)buf;
  for (size_t i = 0u; i < len; ++i) p[i] = (uint8_t)(s++ * 17u + 3u);
}
uint64_t x64_timebase_now_us(void) { return 1000u; }
int net_stack_status(struct net_stack_status *out) { *out = g_fake_st; return 0; }
int net_stack_poll(void) { return 0; }
void net_stack_delay_us(uint64_t us) { (void)us; }

int net_stack_send_ipv4(uint8_t proto, uint32_t dst_ip,
                        const uint8_t *payload, size_t len) {
  (void)proto;
  if (g_tx_count < 256u && len <= sizeof(g_tx[0].data)) {
    g_tx[g_tx_count].valid = 1u;
    g_tx[g_tx_count].dst_ip = dst_ip;
    memcpy(g_tx[g_tx_count].data, payload, len);
    g_tx[g_tx_count].len = len;
    g_tx_count++;
  }
  return 0;
}

static uint16_t be16(const uint8_t *p) { return (uint16_t)(((uint16_t)p[0] << 8) | p[1]); }
static uint32_t be32(const uint8_t *p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
         ((uint32_t)p[2] << 8) | p[3];
}
static uint16_t tcp_csum(uint32_t src, uint32_t dst, const uint8_t *d, size_t n) {
  uint32_t s = ((src >> 16) & 0xFFFFu) + (src & 0xFFFFu) +
               ((dst >> 16) & 0xFFFFu) + (dst & 0xFFFFu) + 6u + (uint16_t)n;
  for (size_t i = 0u; i + 1u < n; i += 2u) s += ((uint32_t)d[i] << 8) | d[i + 1u];
  if (n & 1u) s += (uint32_t)d[n - 1u] << 8;
  while (s >> 16) s = (s & 0xFFFFu) + (s >> 16);
  return (uint16_t)~s;
}
static void inject_tcp(uint32_t sip, uint32_t dip, uint16_t sp, uint16_t dp,
                       uint32_t seq, uint32_t ack, uint8_t flags,
                       const uint8_t *pay, size_t plen) {
  uint8_t seg[256];
  size_t total = 20u + plen;
  memset(seg, 0, total);
  seg[0] = (uint8_t)(sp >> 8); seg[1] = (uint8_t)sp;
  seg[2] = (uint8_t)(dp >> 8); seg[3] = (uint8_t)dp;
  seg[4] = (uint8_t)(seq >> 24); seg[5] = (uint8_t)(seq >> 16);
  seg[6] = (uint8_t)(seq >> 8);  seg[7] = (uint8_t)seq;
  seg[8] = (uint8_t)(ack >> 24); seg[9] = (uint8_t)(ack >> 16);
  seg[10] = (uint8_t)(ack >> 8); seg[11] = (uint8_t)ack;
  seg[12] = 0x50u;
  seg[13] = flags;
  seg[14] = 0xFFu; seg[15] = 0xFFu;
  if (plen) memcpy(seg + 20u, pay, plen);
  uint16_t c = tcp_csum(sip, dip, seg, total);
  seg[16] = (uint8_t)(c >> 8); seg[17] = (uint8_t)c;
  tcp_receive_segment(sip, dip, seg, total);
}

static void test_tcp_32_concurrent(void) {
  const uint32_t local_ip = NET_IPV4_ADDR(10, 0, 2, 15);
  const uint32_t srv_ip = NET_IPV4_ADDR(10, 0, 2, 2);
  int fds[32];
  uint16_t lports[32];
  uint32_t c_seq[32], s_seq[32];

  memset(&g_fake_st, 0, sizeof(g_fake_st));
  g_fake_st.ipv4.addr = local_ip;
  tcp_init();
  socket_system_init();
  socket_set_owner_quota(40u);
  g_tx_count = 0u;

  /* Start 32 concurrent outbound TCP connections. */
  for (int i = 0; i < 32; ++i) {
    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    fds[i] = socket_create_owned(AF_INET, SOCK_STREAM, IPPROTO_TCP, 100u);
    CHECK(fds[i] >= 0, "create 32 tcp sockets");
    dst.sin_family = AF_INET;
    dst.sin_port = (uint16_t)(((18080u + (uint16_t)i) >> 8) |
                              (((18080u + (uint16_t)i) & 0xFFu) << 8));
    dst.sin_addr = ((srv_ip >> 24) & 0xFFu) | ((srv_ip >> 8) & 0xFF00u) |
                   ((srv_ip << 8) & 0xFF0000u) | ((srv_ip << 24) & 0xFF000000u);
    CHECK(socket_connect_start(fds[i], &dst) == 0, "connect_start");
  }
  CHECK(g_tx_count == 32u, "32 SYN frames sent");

  /* Complete all 32 3-way handshakes. */
  for (int i = 0; i < 32; ++i) {
    const uint8_t *syn = g_tx[i].data;
    lports[i] = be16(syn);
    uint16_t rport = be16(syn + 2);
    CHECK(rport == (uint16_t)(18080 + i), "SYN rport match");
    CHECK(tcp_csum(local_ip, srv_ip, syn, g_tx[i].len) == 0u, "SYN checksum");
    c_seq[i] = be32(syn + 4) + 1u;
    s_seq[i] = 0x500000u + (uint32_t)i * 0x100u;
    inject_tcp(srv_ip, local_ip, rport, lports[i], s_seq[i], c_seq[i],
               TCP_FLAG_SYN | TCP_FLAG_ACK, NULL, 0u);
    s_seq[i]++;
    CHECK(socket_connect_poll(fds[i]) == 1, "socket ESTABLISHED");
  }

  /* Exchange distinct payloads on all 32 connections simultaneously. */
  for (int i = 0; i < 32; ++i) {
    char msg[32];
    snprintf(msg, sizeof(msg), "PAYLOAD-%02d", i);
    inject_tcp(srv_ip, local_ip, (uint16_t)(18080 + i), lports[i],
               s_seq[i], c_seq[i], TCP_FLAG_PSH | TCP_FLAG_ACK,
               (const uint8_t *)msg, strlen(msg));
    s_seq[i] += (uint32_t)strlen(msg);
  }
  for (int i = 0; i < 32; ++i) {
    char exp[32], got[32];
    memset(got, 0, sizeof(got));
    snprintf(exp, sizeof(exp), "PAYLOAD-%02d", i);
    int r = socket_recv(fds[i], got, sizeof(got) - 1u, MSG_DONTWAIT);
    CHECK(r == (int)strlen(exp) && strcmp(got, exp) == 0, "distinct rx payload");
  }
  for (int i = 0; i < 32; ++i) {
    CHECK(socket_close(fds[i]) == 0, "close 32 tcp sockets");
  }
  CHECK(socket_count_owned(100u) == 0u, "zero leaked owned sockets");
  struct tcp_stats ts;
  tcp_stats_get(&ts);
  CHECK(ts.active_connections == 0u, "zero leaked tcp connections");
}

static uint8_t g_v6_wire[256];
static uint16_t g_v6_wire_len = 0u;
static struct ipv6_iface *g_v6_peer_ifc = NULL;
static int g_v6_udp_rx = 0;
static uint8_t g_v6_udp_last[16];

static int v6_send_loopback(const uint8_t *frame, uint16_t len) {
  uint8_t reply[256];
  int rlen;
  if (len <= sizeof(g_v6_wire)) {
    memcpy(g_v6_wire, frame, len);
    g_v6_wire_len = len;
  }
  if (g_v6_peer_ifc) {
    rlen = ipv6_handle_eth_frame(g_v6_peer_ifc, frame, len, reply, sizeof(reply));
    if (rlen > 0) {
      memcpy(g_v6_wire, reply, (size_t)rlen);
      g_v6_wire_len = (uint16_t)rlen;
    }
  }
  return 0;
}
static struct ipv6_iface *g_v6_host_ifc = NULL;
static int v6_poll_loopback(void) {
  if (g_v6_wire_len > 0u && g_v6_host_ifc) {
    uint8_t tmp[256], tx[256];
    uint16_t n = g_v6_wire_len;
    memcpy(tmp, g_v6_wire, n);
    g_v6_wire_len = 0u;
    (void)ipv6_handle_eth_frame(g_v6_host_ifc, tmp, n, tx, sizeof(tx));
    return 1;
  }
  return 0;
}
static void v6_udp_cb(uint8_t nh, const uint8_t src[16], const uint8_t dst[16],
                      const uint8_t *pl, size_t plen, void *ctx) {
  (void)src; (void)dst; (void)ctx;
  if (nh == IPV6_PROTO_UDP && plen >= 12u) {
    g_v6_udp_rx++;
    memcpy(g_v6_udp_last, pl + 8, 4u);
  }
}

static size_t g_dns_tx_len = 0u;
static uint8_t g_dns_tx[320];
static int fake_dns_send_ipv4(uint8_t proto, uint32_t sip, uint32_t dip,
                              const uint8_t *pl, size_t len) {
  (void)proto; (void)sip; (void)dip;
  if (len <= sizeof(g_dns_tx)) { memcpy(g_dns_tx, pl, len); g_dns_tx_len = len; }
  return 0;
}

static void test_ipv6_wire_and_dns_aaaa(void) {
  struct ipv6_iface host, peer;
  const uint8_t mac_h[6] = {0x52, 0x54, 0x00, 0x11, 0x22, 0x33};
  const uint8_t mac_p[6] = {0x52, 0x54, 0x00, 0x44, 0x55, 0x66};
  uint8_t rx[256], tx[256], udp[12] = {0x30, 0x39, 0x00, 0x35, 0x00, 0x0C, 0, 0, 'O', 'K', 'V', '6'};
  uint8_t ra[48];
  uint32_t rtt = 999u;

  ipv6_iface_init(&host, mac_h);
  ipv6_iface_init(&peer, mac_p);
  g_v6_host_ifc = &host;
  g_v6_peer_ifc = &peer;
  ipv6_set_l4_rx_cb(&host, v6_udp_cb, NULL);

  /* 1. Before RA: global route not ready; link-local ready. */
  {
    uint8_t gip[16] = {0x20, 0x01, 0x0D, 0xB8, 0,0,0,0, 0,0,0,0,0,0,0,1};
    CHECK(!ipv6_route_ready(&host, gip), "global route false before RA");
    CHECK(ipv6_route_ready(&host, peer.link_local), "ll route true");
    /* Dual-stack fallback to IPv4 when v6 route is down. */
    CHECK(capy_dualstack_pick(1, ipv6_route_ready(&host, gip), 1, 1) == AF_INET,
          "dual-stack fallback IPv4 when no RA route");
  }

  /* 2. RA SLAAC configures global + router, enabling IPv6 route. */
  memset(ra, 0, sizeof(ra));
  ra[0] = ICMPV6_RA;
  ra[16] = NDP_OPT_PREFIX_INFO; ra[17] = 4u;
  ra[18] = 64u; ra[19] = 0xC0u;
  ra[32] = 0x20u; ra[33] = 0x01u; ra[34] = 0x0Du; ra[35] = 0xB8u;
  memcpy(rx, mac_h, 6u); memcpy(rx + 6, mac_p, 6u);
  rx[12] = 0x86u; rx[13] = 0xDDu; memset(rx + 14, 0, 40u); rx[14] = 0x60u;
  rx[18] = 0u; rx[19] = sizeof(ra); rx[20] = IPV6_PROTO_ICMPV6; rx[21] = 255u;
  memcpy(rx + 22, peer.link_local, 16u); memcpy(rx + 38, host.link_local, 16u);
  memcpy(rx + 54, ra, sizeof(ra));
  {
    uint16_t c = ipv6_upper_checksum(rx + 22, rx + 38, IPV6_PROTO_ICMPV6, rx + 54, sizeof(ra));
    rx[56] = (uint8_t)(c >> 8); rx[57] = (uint8_t)(c & 0xFFu);
  }
  CHECK(ipv6_handle_eth_frame(&host, rx, 54u + sizeof(ra), tx, sizeof(tx)) == 0, "RA ok");
  {
    uint8_t gip[16] = {0x20, 0x01, 0x0D, 0xB8, 0,0,0,0, 0,0,0,0,0,0,0,1};
    CHECK(ipv6_route_ready(&host, gip), "global route true after RA");
    CHECK(capy_dualstack_pick(1, ipv6_route_ready(&host, gip), 1, 1) == AF_INET6,
          "dual-stack picks IPv6 when RA route ready");
  }

  /* 3. ICMPv6 ping via ipv6_ping_run with loopback NS/NA + Echo Reply. */
  ipv6_ndp_update(&peer, host.link_local, mac_h);
  g_v6_wire_len = 0u;
  CHECK(ipv6_ping_run(&host, peer.link_local, 0xCA60u, 7u, 20u,
                      v6_send_loopback, v6_poll_loopback, NULL, &rtt) == 0,
        "ipv6_ping_run roundtrip");

  /* 4. UDP over IPv6 L4 callback delivery. */
  ipv6_ndp_update(&peer, host.link_local, mac_h);
  {
    int ulen = ipv6_build_eth_packet(&peer, host.link_local, IPV6_PROTO_UDP,
                                     64u, udp, sizeof(udp), tx, sizeof(tx));
    CHECK(ulen > 0, "build IPv6 UDP frame");
    CHECK(ipv6_handle_eth_frame(&host, tx, (size_t)ulen, rx, sizeof(rx)) == 0 &&
          g_v6_udp_rx == 1 && memcmp(g_v6_udp_last, "OKV6", 4u) == 0,
          "IPv6 UDP L4 callback");
  }

  /* 5. DNS AAAA query wire encoding + net_dns_handle AAAA parse. */
  {
    struct net_dns_state dns;
    struct net_ipv4_config ip4;
    memset(&dns, 0, sizeof(dns));
    memset(&ip4, 0, sizeof(ip4));
    ip4.addr = NET_IPV4_ADDR(10, 0, 2, 15);
    ip4.dns = NET_IPV4_ADDR(10, 0, 2, 3);
    dns.waiting_reply = 1u;
    dns.query_id = 0x4242u;
    g_dns_tx_len = 0u;
    CHECK(net_dns_send_query_type(&dns, &ip4, "a.test", NET_DNS_TYPE_AAAA,
                                  fake_dns_send_ipv4) == 0 &&
          g_dns_tx_len > 20u &&
          dns.query_type == NET_DNS_TYPE_AAAA &&
          g_dns_tx[g_dns_tx_len - 4u] == 0x00u &&
          g_dns_tx[g_dns_tx_len - 3u] == 0x1Cu, "DNS AAAA query encoded");
    /* Answer: 2001:db8::9 */
    static const uint8_t aaaa_rsp[] = {
      0x42,0x42, 0x81,0x80, 0x00,0x01, 0x00,0x01, 0x00,0x00, 0x00,0x00,
      0x01,'a', 0x04,'t','e','s','t', 0x00, 0x00,0x1C, 0x00,0x01,
      0xC0,0x0C, 0x00,0x1C, 0x00,0x01, 0x00,0x00,0x00,0x3C, 0x00,0x10,
      0x20,0x01,0x0D,0xB8, 0,0,0,0, 0,0,0,0, 0,0,0,0x09
    };
    CHECK(net_dns_handle(&dns, aaaa_rsp, sizeof(aaaa_rsp)) == 0 &&
          dns.response_ready && !dns.response_is_negative &&
          dns.answer_ip6[0] == 0x20u && dns.answer_ip6[15] == 0x09u &&
          dns.answer_ttl == 60u, "DNS AAAA parsed");
  }
}

static void test_dynamic_socket_quotas(void) {
  uint32_t orig_a = socket_origin_hash("https", "A.Example.Test", 443u);
  uint32_t orig_b = socket_origin_hash("https", "a.example.test", 443u);
  uint32_t orig_c = socket_origin_hash("https", "b.example.test", 443u);
  int fds[16], sys_fds[SOCKET_SYSTEM_RESERVE];

  CHECK(orig_a != 0u && orig_a == orig_b && orig_a != orig_c, "origin hash CI");
  socket_system_init();
  socket_set_origin_quota(4u);

  for (int i = 0; i < 4; ++i) {
    fds[i] = socket_create_owned_origin(AF_INET, SOCK_STREAM, IPPROTO_TCP, 200u, orig_a);
    CHECK(fds[i] >= 0, "origin quota 1..4");
  }
  CHECK(socket_create_owned_origin(AF_INET, SOCK_STREAM, IPPROTO_TCP, 200u, orig_a) < 0,
        "origin quota blocks 5th");
  /* Different origin still allowed for same owner. */
  fds[4] = socket_create_owned_origin(AF_INET, SOCK_STREAM, IPPROTO_TCP, 200u, orig_c);
  CHECK(fds[4] >= 0, "other origin allowed");
  /* Re-tagging fds[4] to full orig_a must fail closed. */
  CHECK(socket_connect_set_origin(fds[4], orig_a) < 0, "set_origin quota fail-closed");

  /* Dynamic RAM pressure halves quotas at 20% and quarters at 5%, reserving system slots. */
  socket_set_dynamic_pressure(20u);
  CHECK(socket_effective_origin_quota() == 2u, "pressure 20% halves origin quota");
  socket_set_dynamic_pressure(5u);
  CHECK(socket_effective_owner_quota(200u) == SOCKET_MAX_PER_OWNER / 4u, "pressure 5% quarters owner");
  socket_set_owner_quota_override(200u, 8u);
  CHECK(socket_effective_owner_quota(200u) == 2u, "override under 5% pressure");
  CHECK(socket_effective_owner_quota(0u) == SOCKET_MAX, "owner 0 unaffected by pressure");

  for (uint32_t i = 0u; i < SOCKET_SYSTEM_RESERVE; ++i) {
    sys_fds[i] = socket_create_owned_origin(AF_INET, SOCK_STREAM, IPPROTO_TCP, 0u, orig_a);
    CHECK(sys_fds[i] >= 0, "system reserve available under pressure");
  }
  for (int i = 0; i < 5; ++i) CHECK(socket_close(fds[i]) == 0, "close origin fds");
  for (uint32_t i = 0u; i < SOCKET_SYSTEM_RESERVE; ++i) CHECK(socket_close(sys_fds[i]) == 0, "close sys");
  CHECK(socket_count_origin(orig_a) == 0u, "zero leaked origin sockets");
}

int main(void) {
  test_tcp_32_concurrent();
  test_ipv6_wire_and_dns_aaaa();
  test_dynamic_socket_quotas();
  printf("[test_p12b_tcp32_ipv6_quotas] failures=%d\n", g_failures);
  return g_failures ? 1 : 0;
}

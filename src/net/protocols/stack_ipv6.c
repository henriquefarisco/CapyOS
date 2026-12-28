/*
 * src/net/protocols/stack_ipv6.c
 *
 * P12b-2b (Etapa 16B): RFC 4291 / 4443 / 4861 / 4862 IPv6 + ICMPv6 + NDP.
 * Enforces strict Hop Limit == 255, Code == 0, and pseudo-header checksum
 * verification on all NDP frames before touching neighbor cache or SLAAC state.
 */
#include "net/stack_ipv6.h"

static void v6_zero(void *dst, size_t len) {
  uint8_t *p = (uint8_t *)dst;
  size_t i;
  for (i = 0u; i < len; ++i) p[i] = 0u;
}

static void v6_copy(uint8_t *dst, const uint8_t *src, size_t len) {
  size_t i;
  for (i = 0u; i < len; ++i) dst[i] = src[i];
}

static int v6_eq(const uint8_t *a, const uint8_t *b, size_t len) {
  size_t i;
  for (i = 0u; i < len; ++i) if (a[i] != b[i]) return 0;
  return 1;
}

static uint16_t v6_be16(const uint8_t *p) {
  return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static void v6_put_be16(uint8_t *p, uint16_t v) {
  p[0] = (uint8_t)(v >> 8);
  p[1] = (uint8_t)(v & 0xFFu);
}

static void v6_make_eui64(const uint8_t mac[6], uint8_t out[8]) {
  out[0] = (uint8_t)(mac[0] ^ 0x02u);
  out[1] = mac[1];
  out[2] = mac[2];
  out[3] = 0xFFu;
  out[4] = 0xFEu;
  out[5] = mac[3];
  out[6] = mac[4];
  out[7] = mac[5];
}

void ipv6_make_link_local(const uint8_t mac[6], uint8_t out_ip[16]) {
  v6_zero(out_ip, 16u);
  out_ip[0] = 0xFEu;
  out_ip[1] = 0x80u;
  v6_make_eui64(mac, out_ip + 8);
}

void ipv6_make_slaac_addr(const uint8_t prefix64[8], const uint8_t mac[6],
                          uint8_t out_ip[16]) {
  v6_copy(out_ip, prefix64, 8u);
  v6_make_eui64(mac, out_ip + 8);
}

void ipv6_make_solicited_node_mcast(const uint8_t target[16],
                                    uint8_t out_mcast[16]) {
  v6_zero(out_mcast, 16u);
  out_mcast[0] = 0xFFu;
  out_mcast[1] = 0x02u;
  out_mcast[11] = 0x01u;
  out_mcast[12] = 0xFFu;
  out_mcast[13] = target[13];
  out_mcast[14] = target[14];
  out_mcast[15] = target[15];
}

void ipv6_mcast_mac(const uint8_t ip[16], uint8_t out_mac[6]) {
  out_mac[0] = 0x33u;
  out_mac[1] = 0x33u;
  out_mac[2] = ip[12];
  out_mac[3] = ip[13];
  out_mac[4] = ip[14];
  out_mac[5] = ip[15];
}

void ipv6_iface_init(struct ipv6_iface *ifc, const uint8_t mac[6]) {
  if (!ifc || !mac) return;
  v6_zero(ifc, sizeof(*ifc));
  v6_copy(ifc->mac, mac, 6u);
  ipv6_make_link_local(mac, ifc->link_local);
  ifc->next_seq = 1u;
}

static uint32_t v6_csum_add(uint32_t sum, const uint8_t *buf, size_t len) {
  size_t i = 0u;
  while (i + 1u < len) {
    sum += ((uint32_t)buf[i] << 8) | buf[i + 1u];
    i += 2u;
  }
  if (i < len) sum += ((uint32_t)buf[i] << 8);
  return sum;
}

uint16_t ipv6_upper_checksum(const uint8_t src[16], const uint8_t dst[16],
                             uint8_t next_hdr, const uint8_t *payload,
                             size_t payload_len) {
  uint32_t sum = 0u;
  uint8_t ph[8];
  sum = v6_csum_add(sum, src, 16u);
  sum = v6_csum_add(sum, dst, 16u);
  ph[0] = (uint8_t)((payload_len >> 24) & 0xFFu);
  ph[1] = (uint8_t)((payload_len >> 16) & 0xFFu);
  ph[2] = (uint8_t)((payload_len >> 8) & 0xFFu);
  ph[3] = (uint8_t)(payload_len & 0xFFu);
  ph[4] = 0u;
  ph[5] = 0u;
  ph[6] = 0u;
  ph[7] = next_hdr;
  sum = v6_csum_add(sum, ph, 8u);
  sum = v6_csum_add(sum, payload, payload_len);
  while (sum >> 16) sum = (sum & 0xFFFFu) + (sum >> 16);
  return (uint16_t)(~sum & 0xFFFFu);
}

const uint8_t *ipv6_ndp_lookup(const struct ipv6_iface *ifc,
                               const uint8_t ip[16]) {
  size_t i;
  if (!ifc || !ip) return NULL;
  for (i = 0u; i < IPV6_NDP_CACHE_MAX; ++i) {
    if (ifc->cache[i].valid && v6_eq(ifc->cache[i].ip, ip, 16u)) {
      return ifc->cache[i].mac;
    }
  }
  return NULL;
}

void ipv6_ndp_update(struct ipv6_iface *ifc, const uint8_t ip[16],
                     const uint8_t mac[6]) {
  size_t i, victim = 0u;
  if (!ifc || !ip || !mac) return;
  if (ip[0] == 0xFFu) return; /* never cache multicast addresses */
  for (i = 0u; i < IPV6_NDP_CACHE_MAX; ++i) {
    if (ifc->cache[i].valid && v6_eq(ifc->cache[i].ip, ip, 16u)) {
      v6_copy(ifc->cache[i].mac, mac, 6u);
      ifc->cache[i].seq = ifc->next_seq++;
      return;
    }
  }
  for (i = 0u; i < IPV6_NDP_CACHE_MAX; ++i) {
    if (!ifc->cache[i].valid) { victim = i; break; }
    if (ifc->cache[i].seq < ifc->cache[victim].seq) victim = i;
  }
  ifc->cache[victim].valid = 1u;
  v6_copy(ifc->cache[victim].ip, ip, 16u);
  v6_copy(ifc->cache[victim].mac, mac, 6u);
  ifc->cache[victim].seq = ifc->next_seq++;
}

static int v6_addr_is_ours(const struct ipv6_iface *ifc, const uint8_t ip[16]) {
  if (v6_eq(ip, ifc->link_local, 16u)) return 1;
  if (ifc->has_global && v6_eq(ip, ifc->global, 16u)) return 1;
  return 0;
}

static int v6_addr_is_unspec(const uint8_t ip[16]) {
  size_t i;
  for (i = 0u; i < 16u; ++i) if (ip[i] != 0u) return 0;
  return 1;
}

static int v6_build_icmpv6_reply(const struct ipv6_iface *ifc,
                                 const uint8_t dst_mac[6],
                                 const uint8_t src_ip[16],
                                 const uint8_t dst_ip[16],
                                 const uint8_t *icmp, size_t icmp_len,
                                 uint8_t *tx_out, size_t tx_cap) {
  size_t total = IPV6_ETH_HDR_LEN + IPV6_HDR_LEN + icmp_len;
  uint16_t csum;
  if (!tx_out || tx_cap < total) return -1;
  v6_copy(tx_out, dst_mac, 6u);
  v6_copy(tx_out + 6, ifc->mac, 6u);
  v6_put_be16(tx_out + 12, ETHERTYPE_IPV6);
  v6_zero(tx_out + 14, IPV6_HDR_LEN);
  tx_out[14] = 0x60u;
  v6_put_be16(tx_out + 18, (uint16_t)icmp_len);
  tx_out[20] = IPV6_PROTO_ICMPV6;
  tx_out[21] = 255u;
  v6_copy(tx_out + 22, src_ip, 16u);
  v6_copy(tx_out + 38, dst_ip, 16u);
  v6_copy(tx_out + 54, icmp, icmp_len);
  tx_out[56] = 0u;
  tx_out[57] = 0u;
  csum = ipv6_upper_checksum(src_ip, dst_ip, IPV6_PROTO_ICMPV6,
                             tx_out + 54, icmp_len);
  v6_put_be16(tx_out + 56, csum);
  return (int)total;
}

int ipv6_handle_eth_frame(struct ipv6_iface *ifc,
                          const uint8_t *frame, size_t frame_len,
                          uint8_t *tx_out, size_t tx_cap) {
  const uint8_t *eth_src, *v6, *src_ip, *dst_ip, *payload;
  uint16_t plen;
  uint8_t next_hdr, hop_limit, type, code;
  if (!ifc || !frame || frame_len < IPV6_ETH_HDR_LEN + IPV6_HDR_LEN) return -1;
  if (v6_be16(frame + 12) != ETHERTYPE_IPV6) return -1;
  eth_src = frame + 6;
  v6 = frame + IPV6_ETH_HDR_LEN;
  if ((v6[0] >> 4) != 6u) return -1;
  plen = v6_be16(v6 + 4);
  if ((size_t)plen > frame_len - (IPV6_ETH_HDR_LEN + IPV6_HDR_LEN)) return -1;
  next_hdr = v6[6];
  hop_limit = v6[7];
  src_ip = v6 + 8;
  dst_ip = v6 + 24;
  payload = v6 + IPV6_HDR_LEN;

  if (next_hdr != IPV6_PROTO_ICMPV6) {
    if (ifc->l4_rx &&
        (next_hdr == IPV6_PROTO_UDP || next_hdr == IPV6_PROTO_TCP) &&
        (v6_addr_is_ours(ifc, dst_ip) || dst_ip[0] == 0xFFu)) {
      if (ipv6_upper_checksum(src_ip, dst_ip, next_hdr, payload, plen) != 0u)
        return -1;
      ifc->l4_rx(next_hdr, src_ip, dst_ip, payload, plen, ifc->l4_rx_ctx);
    }
    return 0;
  }
  if (plen < 8u) return 0;
  if (ipv6_upper_checksum(src_ip, dst_ip, IPV6_PROTO_ICMPV6, payload, plen) != 0u)
    return -1;

  type = payload[0];
  code = payload[1];

  if (type == ICMPV6_ECHO_REPLY && code == 0u) {
    if (ifc->echo_waiting && v6_addr_is_ours(ifc, dst_ip)) {
      uint16_t rid = v6_be16(payload + 4);
      uint16_t rseq = v6_be16(payload + 6);
      if (rid == ifc->echo_id && rseq == ifc->echo_seq) {
        ifc->echo_reply_ready = 1u;
        ifc->echo_waiting = 0u;
        v6_copy(ifc->echo_reply_src, src_ip, 16u);
      }
    }
    return 0;
  }

  if (type == ICMPV6_ECHO_REQ && code == 0u) {
    uint8_t reply_buf[1500];
    if (!v6_addr_is_ours(ifc, dst_ip) || plen > sizeof(reply_buf)) return 0;
    v6_copy(reply_buf, payload, plen);
    reply_buf[0] = ICMPV6_ECHO_REPLY;
    reply_buf[1] = 0u;
    return v6_build_icmpv6_reply(ifc, eth_src, dst_ip, src_ip, reply_buf, plen,
                                 tx_out, tx_cap);
  }

  /* RFC 4861 §7.1.1/§7.1.2/§6.1.2: NDP MUST arrive with Hop Limit == 255 and Code == 0. */
  if (type == ICMPV6_NS || type == ICMPV6_NA || type == ICMPV6_RA) {
    if (hop_limit != 255u || code != 0u) return -1;
  }

  if (type == ICMPV6_NS && plen >= 24u) {
    const uint8_t *target = payload + 8;
    uint8_t na[32];
    size_t off = 24u;
    if (!v6_addr_is_ours(ifc, target)) return 0;
    if (!v6_addr_is_unspec(src_ip)) {
      while (off + 2u <= plen) {
        uint8_t otype = payload[off];
        size_t olen = (size_t)payload[off + 1u] * 8u;
        if (olen == 0u || off + olen > plen) return -1;
        if (otype == NDP_OPT_SRC_LLA && olen >= 8u) {
          ipv6_ndp_update(ifc, src_ip, payload + off + 2u);
        }
        off += olen;
      }
    }
    v6_zero(na, sizeof(na));
    na[0] = ICMPV6_NA;
    na[4] = v6_addr_is_unspec(src_ip) ? 0x20u : 0x60u; /* Solicited + Override */
    v6_copy(na + 8, target, 16u);
    na[24] = NDP_OPT_TGT_LLA;
    na[25] = 1u; /* 8 bytes */
    v6_copy(na + 26, ifc->mac, 6u);
    if (v6_addr_is_unspec(src_ip)) {
      static const uint8_t all_nodes[16] = {0xFF, 0x02, 0,0,0,0,0,0, 0,0,0,0,0,0,0,1};
      uint8_t mmac[6];
      ipv6_mcast_mac(all_nodes, mmac);
      return v6_build_icmpv6_reply(ifc, mmac, target, all_nodes, na, sizeof(na),
                                   tx_out, tx_cap);
    }
    return v6_build_icmpv6_reply(ifc, eth_src, target, src_ip, na, sizeof(na),
                                 tx_out, tx_cap);
  }

  if (type == ICMPV6_NA && plen >= 24u) {
    const uint8_t *target = payload + 8;
    size_t off = 24u;
    while (off + 2u <= plen) {
      uint8_t otype = payload[off];
      size_t olen = (size_t)payload[off + 1u] * 8u;
      if (olen == 0u || off + olen > plen) return -1;
      if (otype == NDP_OPT_TGT_LLA && olen >= 8u) {
        ipv6_ndp_update(ifc, target, payload + off + 2u);
      }
      off += olen;
    }
    return 0;
  }

  if (type == ICMPV6_RA && plen >= 16u) {
    size_t off = 16u;
    v6_copy(ifc->router_ip, src_ip, 16u);
    v6_copy(ifc->router_mac, eth_src, 6u);
    ifc->has_router = 1u;
    while (off + 2u <= plen) {
      uint8_t otype = payload[off];
      size_t olen = (size_t)payload[off + 1u] * 8u;
      if (olen == 0u || off + olen > plen) return -1;
      if (otype == NDP_OPT_SRC_LLA && olen >= 8u) {
        v6_copy(ifc->router_mac, payload + off + 2u, 6u);
        ipv6_ndp_update(ifc, src_ip, payload + off + 2u);
      } else if (otype == NDP_OPT_PREFIX_INFO && olen >= 32u) {
        uint8_t plen_bits = payload[off + 2u];
        uint8_t pflags = payload[off + 3u];
        if (plen_bits == 64u && (pflags & 0x40u) != 0u) { /* A=autonomous SLAAC */
          ipv6_make_slaac_addr(payload + off + 16u, ifc->mac, ifc->global);
          ifc->has_global = 1u;
        }
      }
      off += olen;
    }
    return 0;
  }
  return 0;
}

static int v6_is_link_local(const uint8_t ip[16]) {
  return ip[0] == 0xFEu && (ip[1] & 0xC0u) == 0x80u;
}

int ipv6_build_ns(const struct ipv6_iface *ifc, const uint8_t target_ip[16],
                  uint8_t *tx_out, size_t tx_cap) {
  uint8_t snm[16], mmac[6], ns[32];
  if (!ifc || !target_ip || !tx_out) return -1;
  ipv6_make_solicited_node_mcast(target_ip, snm);
  ipv6_mcast_mac(snm, mmac);
  v6_zero(ns, sizeof(ns));
  ns[0] = ICMPV6_NS;
  v6_copy(ns + 8, target_ip, 16u);
  ns[24] = NDP_OPT_SRC_LLA;
  ns[25] = 1u;
  v6_copy(ns + 26, ifc->mac, 6u);
  return v6_build_icmpv6_reply(ifc, mmac, ifc->link_local, snm, ns, sizeof(ns),
                               tx_out, tx_cap);
}

int ipv6_build_rs(const struct ipv6_iface *ifc, uint8_t *tx_out, size_t tx_cap) {
  static const uint8_t all_routers[16] = {0xFF, 0x02, 0,0,0,0,0,0, 0,0,0,0,0,0,0,2};
  uint8_t mmac[6], rs[16];
  if (!ifc || !tx_out) return -1;
  ipv6_mcast_mac(all_routers, mmac);
  v6_zero(rs, sizeof(rs));
  rs[0] = 133u; /* ICMPv6 Router Solicitation */
  rs[8] = NDP_OPT_SRC_LLA;
  rs[9] = 1u;
  v6_copy(rs + 10, ifc->mac, 6u);
  return v6_build_icmpv6_reply(ifc, mmac, ifc->link_local, all_routers,
                               rs, sizeof(rs), tx_out, tx_cap);
}

int ipv6_route_ready(const struct ipv6_iface *ifc, const uint8_t dst_ip[16]) {
  if (!ifc || !dst_ip) return 0;
  if (v6_is_link_local(dst_ip) || dst_ip[0] == 0xFFu) return 1;
  return (ifc->has_global && ifc->has_router) ? 1 : 0;
}

uint32_t ipv6_ndp_count(const struct ipv6_iface *ifc) {
  uint32_t n = 0u;
  if (!ifc) return 0u;
  for (size_t i = 0u; i < IPV6_NDP_CACHE_MAX; ++i) {
    if (ifc->cache[i].valid) n++;
  }
  return n;
}

void ipv6_set_l4_rx_cb(struct ipv6_iface *ifc, ipv6_l4_rx_fn cb, void *ctx) {
  if (!ifc) return;
  ifc->l4_rx = cb;
  ifc->l4_rx_ctx = ctx;
}

int ipv6_build_echo_req(const struct ipv6_iface *ifc, const uint8_t dst_ip[16],
                        uint16_t id, uint16_t seq, const uint8_t *data,
                        size_t data_len, uint8_t *tx_out, size_t tx_cap) {
  uint8_t icmp[128];
  if (!ifc || !dst_ip || !tx_out || data_len > sizeof(icmp) - 8u) return -1;
  if (data_len > 0u && !data) return -1;
  v6_zero(icmp, 8u);
  icmp[0] = ICMPV6_ECHO_REQ;
  v6_put_be16(icmp + 4, id);
  v6_put_be16(icmp + 6, seq);
  if (data_len > 0u) v6_copy(icmp + 8, data, data_len);
  return ipv6_build_eth_packet(ifc, dst_ip, IPV6_PROTO_ICMPV6, 64u, icmp,
                               8u + data_len, tx_out, tx_cap);
}

int ipv6_ping_run(struct ipv6_iface *ifc, const uint8_t dst_ip[16],
                  uint16_t id, uint16_t seq, uint32_t timeout_ms,
                  int (*send_fn)(const uint8_t *frame, uint16_t len),
                  int (*poll_fn)(void), void (*delay_fn)(void),
                  uint32_t *rtt_ms) {
  static uint8_t tx[256];
  int n;
  if (!ifc || !dst_ip || timeout_ms == 0u || !send_fn) return -1;
  ifc->echo_waiting = 1u;
  ifc->echo_reply_ready = 0u;
  ifc->echo_id = id;
  ifc->echo_seq = seq;
  n = ipv6_build_echo_req(ifc, dst_ip, id, seq, (const uint8_t *)"CAPY6", 5u,
                          tx, sizeof(tx));
  if (n == 0) {
    int nslen = ipv6_build_ns(ifc, dst_ip, tx, sizeof(tx));
    if (nslen > 0) (void)send_fn(tx, (uint16_t)nslen);
    for (uint32_t w = 0u; w < 200u && w < timeout_ms; ++w) {
      if (poll_fn) (void)poll_fn();
      n = ipv6_build_echo_req(ifc, dst_ip, id, seq, (const uint8_t *)"CAPY6",
                              5u, tx, sizeof(tx));
      if (n > 0) break;
      if (delay_fn) delay_fn();
    }
  }
  if (n <= 0 || send_fn(tx, (uint16_t)n) != 0) {
    ifc->echo_waiting = 0u;
    return -1;
  }
  for (uint32_t elapsed = 0u; elapsed <= timeout_ms; ++elapsed) {
    if (poll_fn) (void)poll_fn();
    if (ifc->echo_reply_ready) {
      ifc->echo_reply_ready = 0u;
      if (rtt_ms) *rtt_ms = elapsed;
      return 0;
    }
    if (delay_fn) delay_fn();
  }
  ifc->echo_waiting = 0u;
  return -1;
}

int ipv6_build_eth_packet(const struct ipv6_iface *ifc,
                          const uint8_t dst_ip[16], uint8_t next_hdr,
                          uint8_t hop_limit, const uint8_t *payload,
                          size_t payload_len, uint8_t *tx_out, size_t tx_cap) {
  const uint8_t *src_ip, *dst_mac;
  uint8_t mmac[6];
  size_t total = IPV6_ETH_HDR_LEN + IPV6_HDR_LEN + payload_len;
  uint16_t csum;
  if (!ifc || !dst_ip || !tx_out || (payload_len > 0u && !payload)) return -1;
  if (payload_len > 1446u || tx_cap < total) return -1;
  if (dst_ip[0] == 0xFFu) {
    ipv6_mcast_mac(dst_ip, mmac);
    dst_mac = mmac;
  } else {
    dst_mac = ipv6_ndp_lookup(ifc, dst_ip);
    if (!dst_mac) {
      if (!v6_is_link_local(dst_ip) && ifc->has_router)
        dst_mac = ifc->router_mac;
      else
        return 0; /* unresolved neighbor: caller should emit ipv6_build_ns */
    }
  }
  src_ip = (!v6_is_link_local(dst_ip) && ifc->has_global)
               ? ifc->global
               : ifc->link_local;
  v6_copy(tx_out, dst_mac, 6u);
  v6_copy(tx_out + 6, ifc->mac, 6u);
  v6_put_be16(tx_out + 12, ETHERTYPE_IPV6);
  v6_zero(tx_out + 14, IPV6_HDR_LEN);
  tx_out[14] = 0x60u;
  v6_put_be16(tx_out + 18, (uint16_t)payload_len);
  tx_out[20] = next_hdr;
  tx_out[21] = hop_limit ? hop_limit : 64u;
  v6_copy(tx_out + 22, src_ip, 16u);
  v6_copy(tx_out + 38, dst_ip, 16u);
  if (payload_len > 0u) v6_copy(tx_out + 54, payload, payload_len);

  if (next_hdr == IPV6_PROTO_UDP && payload_len >= 8u) {
    tx_out[60] = 0u;
    tx_out[61] = 0u;
    csum = ipv6_upper_checksum(src_ip, dst_ip, next_hdr, tx_out + 54, payload_len);
    if (csum == 0u) csum = 0xFFFFu; /* RFC 8200 §8.1 */
    v6_put_be16(tx_out + 60, csum);
  } else if (next_hdr == IPV6_PROTO_TCP && payload_len >= 20u) {
    tx_out[70] = 0u;
    tx_out[71] = 0u;
    csum = ipv6_upper_checksum(src_ip, dst_ip, next_hdr, tx_out + 54, payload_len);
    v6_put_be16(tx_out + 70, csum);
  } else if (next_hdr == IPV6_PROTO_ICMPV6 && payload_len >= 4u) {
    tx_out[56] = 0u;
    tx_out[57] = 0u;
    csum = ipv6_upper_checksum(src_ip, dst_ip, next_hdr, tx_out + 54, payload_len);
    v6_put_be16(tx_out + 56, csum);
  }
  return (int)total;
}

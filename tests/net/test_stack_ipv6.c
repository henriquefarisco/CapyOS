/*
 * tests/net/test_stack_ipv6.c — P12b-2b host ASan/UBSan test for IPv6 (0x86DD),
 * ICMPv6 Echo, NDP NS/NA (incl. RFC 4861 Hop Limit != 255 rejection), cache
 * eviction, and SLAAC /64 derivation from Router Advertisement.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "net/stack_ipv6.h"

static size_t build_eth_icmpv6(uint8_t *out, const uint8_t dst_mac[6],
                               const uint8_t src_mac[6],
                               const uint8_t src_ip[16],
                               const uint8_t dst_ip[16],
                               uint8_t hop_limit,
                               const uint8_t *icmp, size_t icmp_len) {
  uint16_t csum;
  memcpy(out, dst_mac, 6u);
  memcpy(out + 6, src_mac, 6u);
  out[12] = 0x86u; out[13] = 0xDDu;
  memset(out + 14, 0, 40u);
  out[14] = 0x60u;
  out[18] = (uint8_t)(icmp_len >> 8);
  out[19] = (uint8_t)(icmp_len & 0xFFu);
  out[20] = IPV6_PROTO_ICMPV6;
  out[21] = hop_limit;
  memcpy(out + 22, src_ip, 16u);
  memcpy(out + 38, dst_ip, 16u);
  memcpy(out + 54, icmp, icmp_len);
  out[56] = 0u; out[57] = 0u;
  csum = ipv6_upper_checksum(src_ip, dst_ip, IPV6_PROTO_ICMPV6,
                             out + 54, icmp_len);
  out[56] = (uint8_t)(csum >> 8);
  out[57] = (uint8_t)(csum & 0xFFu);
  return 54u + icmp_len;
}

int main(void) {
  int f = 0;
  struct ipv6_iface ifc;
  const uint8_t my_mac[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x56};
  const uint8_t peer_mac[6] = {0xAA, 0xBB, 0xCC, 0x01, 0x02, 0x03};
  uint8_t peer_ip[16], mcast[16], rx[256], tx[256], icmp[64];
  size_t flen;
  int rlen;

  ipv6_iface_init(&ifc, my_mac);
  /* RFC 4291 EUI-64 link-local check: 52:54:00:12:34:56 -> fe80::5054:ff:fe12:3456 */
  if (ifc.link_local[0] != 0xFEu || ifc.link_local[1] != 0x80u ||
      ifc.link_local[8] != 0x50u || ifc.link_local[11] != 0xFFu ||
      ifc.link_local[12] != 0xFEu || ifc.link_local[15] != 0x56u) f++;

  ipv6_make_link_local(peer_mac, peer_ip);
  ipv6_make_solicited_node_mcast(ifc.link_local, mcast);
  if (mcast[0] != 0xFFu || mcast[1] != 0x02u || mcast[12] != 0xFFu ||
      mcast[15] != 0x56u) f++;

  /* 1. NDP NS with Hop Limit != 255 MUST be rejected (RFC 4861 security). */
  memset(icmp, 0, 32u);
  icmp[0] = ICMPV6_NS;
  memcpy(icmp + 8, ifc.link_local, 16u);
  icmp[24] = NDP_OPT_SRC_LLA; icmp[25] = 1u;
  memcpy(icmp + 26, peer_mac, 6u);
  flen = build_eth_icmpv6(rx, my_mac, peer_mac, peer_ip, mcast, 254u, icmp, 32u);
  if (ipv6_handle_eth_frame(&ifc, rx, flen, tx, sizeof(tx)) != -1) f++;
  if (ipv6_ndp_lookup(&ifc, peer_ip) != NULL) f++;

  /* 2. Valid NDP NS (hop_limit=255) caches peer and produces valid NA reply. */
  flen = build_eth_icmpv6(rx, my_mac, peer_mac, peer_ip, mcast, 255u, icmp, 32u);
  rlen = ipv6_handle_eth_frame(&ifc, rx, flen, tx, sizeof(tx));
  if (rlen != 86 || tx[54] != ICMPV6_NA || (tx[58] & 0x60u) != 0x60u ||
      ipv6_upper_checksum(tx + 22, tx + 38, IPV6_PROTO_ICMPV6, tx + 54, 32u) != 0u) f++;
  if (!ipv6_ndp_lookup(&ifc, peer_ip) ||
      memcmp(ipv6_ndp_lookup(&ifc, peer_ip), peer_mac, 6u) != 0) f++;

  /* 3. ICMPv6 Echo Request -> Echo Reply with valid checksum. */
  memset(icmp, 0, 12u);
  icmp[0] = ICMPV6_ECHO_REQ;
  icmp[4] = 0x12u; icmp[5] = 0x34u; icmp[8] = 'C'; icmp[9] = 'A'; icmp[10] = 'P'; icmp[11] = 'Y';
  flen = build_eth_icmpv6(rx, my_mac, peer_mac, peer_ip, ifc.link_local, 64u, icmp, 12u);
  rlen = ipv6_handle_eth_frame(&ifc, rx, flen, tx, sizeof(tx));
  if (rlen != 66 || tx[54] != ICMPV6_ECHO_REPLY || memcmp(tx + 62, "CAPY", 4u) != 0 ||
      ipv6_upper_checksum(tx + 22, tx + 38, IPV6_PROTO_ICMPV6, tx + 54, 12u) != 0u) f++;

  /* 4. Router Advertisement with /64 A=1 prefix configures SLAAC global addr. */
  memset(icmp, 0, 48u);
  icmp[0] = ICMPV6_RA;
  icmp[16] = NDP_OPT_PREFIX_INFO; icmp[17] = 4u; /* 32 bytes */
  icmp[18] = 64u; icmp[19] = 0xC0u; /* L=1, A=1 */
  icmp[32] = 0x20u; icmp[33] = 0x01u; icmp[34] = 0x0Du; icmp[35] = 0xB8u;
  flen = build_eth_icmpv6(rx, my_mac, peer_mac, peer_ip, ifc.link_local, 255u, icmp, 48u);
  if (ipv6_handle_eth_frame(&ifc, rx, flen, tx, sizeof(tx)) != 0 ||
      !ifc.has_global || !ifc.has_router ||
      ifc.global[0] != 0x20u || ifc.global[1] != 0x01u || ifc.global[15] != 0x56u) f++;

  /* 5. Cache stays bounded at IPV6_NDP_CACHE_MAX under neighbor flood. */
  for (uint8_t i = 0u; i < 32u; ++i) {
    uint8_t fip[16] = {0xFE, 0x80, 0,0,0,0,0,0, 0,0,0,0,0,0,0,(uint8_t)(i + 1u)};
    uint8_t fmac[6] = {2, 0, 0, 0, 0, i};
    ipv6_ndp_update(&ifc, fip, fmac);
  }
  {
    uint8_t old_ip[16] = {0xFE, 0x80, 0,0,0,0,0,0, 0,0,0,0,0,0,0,1};
    uint8_t new_ip[16] = {0xFE, 0x80, 0,0,0,0,0,0, 0,0,0,0,0,0,0,32};
    if (ipv6_ndp_lookup(&ifc, old_ip) != NULL) f++;
    if (ipv6_ndp_lookup(&ifc, new_ip) == NULL) f++;
  }

  /* 6. P12b-2c: NS/RS builders, unresolved neighbor signal, UDP/TCP IPv6 TX checksums. */
  {
    uint8_t unk_ip[16] = {0xFE, 0x80, 0,0,0,0,0,0, 0,0,0,0,0,0,0,0x99};
    uint8_t remote_ip[16] = {0x20, 0x01, 0x0D, 0xB8, 0,0,0,0, 0,0,0,0,0,0,0,1};
    uint8_t udp[12] = {0xD4, 0x31, 0x00, 0x35, 0x00, 0x0C, 0, 0, 'D', 'N', 'S', '6'};
    uint8_t tcp[20];
    int blen;
    memset(tcp, 0, sizeof(tcp));
    tcp[0] = 0xC0u; tcp[1] = 0x00u; tcp[2] = 0x01u; tcp[3] = 0xBBu; /* 49152 -> 443 */
    tcp[12] = 0x50u; tcp[13] = 0x02u; /* data offset 5, SYN */

    /* Unresolved link-local returns 0 (send NS first); NS/RS frames valid. */
    if (ipv6_build_eth_packet(&ifc, unk_ip, IPV6_PROTO_UDP, 64u, udp, sizeof(udp),
                              tx, sizeof(tx)) != 0) f++;
    blen = ipv6_build_ns(&ifc, unk_ip, tx, sizeof(tx));
    if (blen != 86 || tx[0] != 0x33u || tx[1] != 0x33u || tx[21] != 255u ||
        tx[54] != ICMPV6_NS ||
        ipv6_upper_checksum(tx + 22, tx + 38, IPV6_PROTO_ICMPV6, tx + 54, 32u) != 0u) f++;
    blen = ipv6_build_rs(&ifc, tx, sizeof(tx));
    if (blen != 70 || tx[54] != 133u || tx[21] != 255u ||
        ipv6_upper_checksum(tx + 22, tx + 38, IPV6_PROTO_ICMPV6, tx + 54, 16u) != 0u) f++;

    /* Global destination uses SLAAC global src + router MAC and valid UDP/TCP checksums. */
    blen = ipv6_build_eth_packet(&ifc, remote_ip, IPV6_PROTO_UDP, 64u, udp, sizeof(udp),
                                 tx, sizeof(tx));
    if (blen != 66 || memcmp(tx + 22, ifc.global, 16u) != 0 ||
        memcmp(tx, ifc.router_mac, 6u) != 0 ||
        ipv6_upper_checksum(tx + 22, tx + 38, IPV6_PROTO_UDP, tx + 54, sizeof(udp)) != 0u) f++;
    blen = ipv6_build_eth_packet(&ifc, remote_ip, IPV6_PROTO_TCP, 64u, tcp, sizeof(tcp),
                                 tx, sizeof(tx));
    if (blen != 74 || tx[20] != IPV6_PROTO_TCP ||
        ipv6_upper_checksum(tx + 22, tx + 38, IPV6_PROTO_TCP, tx + 54, sizeof(tcp)) != 0u) f++;

    /* Oversized payload (> MTU 1500) rejected fail-closed. */
    if (ipv6_build_eth_packet(&ifc, remote_ip, IPV6_PROTO_UDP, 64u, udp, 1447u,
                              tx, sizeof(tx)) != -1) f++;
  }

  printf("[test_stack_ipv6] failures=%d\n", f);
  return f ? 1 : 0;
}

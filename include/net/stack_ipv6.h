/*
 * include/net/stack_ipv6.h
 *
 * P12b-2b (Etapa 16B): Freestanding IPv6 (0x86DD), ICMPv6 Echo, NDP (RFC 4861),
 * and SLAAC /64 prefix derivation (RFC 4862). Zero heap allocation.
 */
#ifndef NET_STACK_IPV6_H
#define NET_STACK_IPV6_H

#include <stddef.h>
#include <stdint.h>

#define ETHERTYPE_IPV6          0x86DDu
#define IPV6_HDR_LEN            40u
#define IPV6_ETH_HDR_LEN        14u
#define IPV6_PROTO_ICMPV6       58u
#define IPV6_PROTO_TCP          6u
#define IPV6_PROTO_UDP          17u

#define ICMPV6_ECHO_REQ         128u
#define ICMPV6_ECHO_REPLY       129u
#define ICMPV6_RA               134u
#define ICMPV6_NS               135u
#define ICMPV6_NA               136u

#define NDP_OPT_SRC_LLA         1u
#define NDP_OPT_TGT_LLA         2u
#define NDP_OPT_PREFIX_INFO     3u

#define IPV6_NDP_CACHE_MAX      16u

struct ipv6_ndp_entry {
  uint8_t valid;
  uint8_t ip[16];
  uint8_t mac[6];
  uint32_t seq;
};

typedef void (*ipv6_l4_rx_fn)(uint8_t next_hdr, const uint8_t src_ip[16],
                              const uint8_t dst_ip[16],
                              const uint8_t *payload, size_t payload_len,
                              void *ctx);

struct ipv6_iface {
  uint8_t mac[6];
  uint8_t link_local[16];
  uint8_t global[16];
  uint8_t has_global;
  uint8_t router_ip[16];
  uint8_t router_mac[6];
  uint8_t has_router;
  uint8_t echo_waiting;
  uint8_t echo_reply_ready;
  uint16_t echo_id;
  uint16_t echo_seq;
  uint8_t echo_reply_src[16];
  uint32_t next_seq;
  ipv6_l4_rx_fn l4_rx;
  void *l4_rx_ctx;
  struct ipv6_ndp_entry cache[IPV6_NDP_CACHE_MAX];
};

void ipv6_iface_init(struct ipv6_iface *ifc, const uint8_t mac[6]);
void ipv6_make_link_local(const uint8_t mac[6], uint8_t out_ip[16]);
void ipv6_make_slaac_addr(const uint8_t prefix64[8], const uint8_t mac[6],
                          uint8_t out_ip[16]);
void ipv6_make_solicited_node_mcast(const uint8_t target[16],
                                    uint8_t out_mcast[16]);
void ipv6_mcast_mac(const uint8_t ip[16], uint8_t out_mac[6]);

uint16_t ipv6_upper_checksum(const uint8_t src[16], const uint8_t dst[16],
                             uint8_t next_hdr, const uint8_t *payload,
                             size_t payload_len);

const uint8_t *ipv6_ndp_lookup(const struct ipv6_iface *ifc,
                               const uint8_t ip[16]);
void ipv6_ndp_update(struct ipv6_iface *ifc, const uint8_t ip[16],
                     const uint8_t mac[6]);

/* Build Neighbor Solicitation (135), Router Solicitation (133), or
 * ICMPv6 Echo Request (128) Ethernet frame. */
int ipv6_build_ns(const struct ipv6_iface *ifc, const uint8_t target_ip[16],
                  uint8_t *tx_out, size_t tx_cap);
int ipv6_build_rs(const struct ipv6_iface *ifc, uint8_t *tx_out, size_t tx_cap);
int ipv6_build_echo_req(const struct ipv6_iface *ifc, const uint8_t dst_ip[16],
                        uint16_t id, uint16_t seq, const uint8_t *data,
                        size_t data_len, uint8_t *tx_out, size_t tx_cap);
int ipv6_route_ready(const struct ipv6_iface *ifc, const uint8_t dst_ip[16]);
uint32_t ipv6_ndp_count(const struct ipv6_iface *ifc);
void ipv6_set_l4_rx_cb(struct ipv6_iface *ifc, ipv6_l4_rx_fn cb, void *ctx);
int ipv6_ping_run(struct ipv6_iface *ifc, const uint8_t dst_ip[16],
                  uint16_t id, uint16_t seq, uint32_t timeout_ms,
                  int (*send_fn)(const uint8_t *frame, uint16_t len),
                  int (*poll_fn)(void), void (*delay_fn)(void),
                  uint32_t *rtt_ms);

/* Build outbound IPv6 Ethernet frame (MTU 1500) for TCP/UDP/ICMPv6,
 * automatically computing RFC 8200 pseudo-header checksums.
 * Returns frame length (> 0), 0 if neighbor MAC is unresolved (send NS first),
 * or -1 on invalid args / oversized payload. */
int ipv6_build_eth_packet(const struct ipv6_iface *ifc,
                          const uint8_t dst_ip[16], uint8_t next_hdr,
                          uint8_t hop_limit, const uint8_t *payload,
                          size_t payload_len, uint8_t *tx_out, size_t tx_cap);

/* Handle an incoming Ethernet frame carrying EtherType 0x86DD.
 * If a reply frame (Echo Reply or NDP NA) should be transmitted, writes it
 * into `tx_out` and returns its byte length (> 0). Returns 0 if consumed with
 * no reply, or -1 if malformed / rejected (e.g. Hop Limit != 255 for NDP). */
int ipv6_handle_eth_frame(struct ipv6_iface *ifc,
                          const uint8_t *frame, size_t frame_len,
                          uint8_t *tx_out, size_t tx_cap);

#endif /* NET_STACK_IPV6_H */

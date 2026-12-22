#ifndef NET_IPV6_ADDR_H
#define NET_IPV6_ADDR_H

#include <stddef.h>
#include <stdint.h>

#define AF_INET6 10
#define NET_DNS_TYPE_AAAA 0x001Cu

struct capy_in6_addr {
  uint8_t s6_addr[16];
};

/* Strict RFC 4291 / RFC 5952 IPv6 literal parser (supports `::` compression
 * and embedded dotted IPv4 like `::ffff:192.0.2.1`). Returns 0 on success. */
int capy_inet_pton6(const char *str, struct capy_in6_addr *out);

/* Canonical lowercase formatter into `out` (cap >= 46 recommended). */
int capy_inet_ntop6(const struct capy_in6_addr *addr, char *out, size_t cap);

/* Parses a bracketed IPv6 URL host authority such as `[::1]` or `[2001:db8::1]:8443`.
 * Writes port=0 when omitted. Returns 0 on success, -1 on invalid syntax. */
int capy_parse_ipv6_url_host(const char *authority,
                             struct capy_in6_addr *out_addr,
                             uint16_t *out_port);

/* Parses the first IN AAAA (16-byte) answer from a DNS response packet. */
int net_dns_parse_first_aaaa(const uint8_t *msg, size_t len,
                             uint16_t expected_id,
                             struct capy_in6_addr *out_addr,
                             uint32_t *out_ttl);

/* Dual-stack family selection with automatic fallback when a route is down.
 * Returns AF_INET6, AF_INET, or 0 if neither family is usable. */
int capy_dualstack_pick(int has_v6, int v6_route_ok,
                        int has_v4, int v4_route_ok);

#endif /* NET_IPV6_ADDR_H */

#include "../internal/stack_services.h"

#include "net/dhcp_options.h"
#include "net/dns.h"
#include "net/ipv6_addr.h"

#include <stddef.h>
#include <stdint.h>

#define NET_DHCP_MAGIC 0x63825363u
#define NET_DHCP_OPTION_SUBNET_MASK 1u
#define NET_DHCP_OPTION_ROUTER 3u
#define NET_DHCP_OPTION_DNS 6u
#define NET_DHCP_OPTION_REQUESTED_IP 50u
#define NET_DHCP_OPTION_MESSAGE_TYPE 53u
#define NET_DHCP_OPTION_SERVER_ID 54u
#define NET_DHCP_OPTION_PARAM_REQ_LIST 55u
#define NET_DHCP_OPTION_END 255u
#define NET_DHCP_MIN_MESSAGE_SIZE 300u

struct net_udp_hdr {
  uint16_t src_port;
  uint16_t dst_port;
  uint16_t len;
  uint16_t checksum;
} __attribute__((packed));

struct net_bootp_hdr {
  uint8_t op;
  uint8_t htype;
  uint8_t hlen;
  uint8_t hops;
  uint32_t xid;
  uint16_t secs;
  uint16_t flags;
  uint32_t ciaddr;
  uint32_t yiaddr;
  uint32_t siaddr;
  uint32_t giaddr;
  uint8_t chaddr[16];
  uint8_t sname[64];
  uint8_t file[128];
  uint32_t magic;
} __attribute__((packed));

static void services_mem_zero(void *ptr, size_t len) {
  uint8_t *p = (uint8_t *)ptr;
  if (!p) {
    return;
  }
  for (size_t i = 0; i < len; ++i) {
    p[i] = 0;
  }
}

static void services_mem_copy(void *dst, const void *src, size_t len) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  if (!d || !s) {
    return;
  }
  for (size_t i = 0; i < len; ++i) {
    d[i] = s[i];
  }
}

static int services_mem_equal(const void *a, const void *b, size_t len) {
  const uint8_t *left = (const uint8_t *)a;
  const uint8_t *right = (const uint8_t *)b;
  if (!left || !right) {
    return 0;
  }
  for (size_t i = 0; i < len; ++i) {
    if (left[i] != right[i]) {
      return 0;
    }
  }
  return 1;
}

static uint16_t services_htons16(uint16_t v) {
  return (uint16_t)((v << 8) | (v >> 8));
}

static uint32_t services_htonl32(uint32_t v) {
  return ((v & 0x000000FFu) << 24) | ((v & 0x0000FF00u) << 8) |
         ((v & 0x00FF0000u) >> 8) | ((v & 0xFF000000u) >> 24);
}

static uint32_t services_ntohl32(uint32_t v) { return services_htonl32(v); }

static uint16_t read_be16(const uint8_t *ptr) {
  return (uint16_t)(((uint16_t)ptr[0] << 8) | ptr[1]);
}

static uint16_t compute_udp_ipv4_checksum(uint32_t src_ip_host,
                                          uint32_t dst_ip_host,
                                          const uint8_t *udp_pkt,
                                          size_t udp_len) {
  uint32_t sum = 0u;
  sum += (src_ip_host >> 16) & 0xFFFFu;
  sum += src_ip_host & 0xFFFFu;
  sum += (dst_ip_host >> 16) & 0xFFFFu;
  sum += dst_ip_host & 0xFFFFu;
  sum += 17u; /* IPPROTO_UDP */
  sum += (uint32_t)(udp_len & 0xFFFFu);

  for (size_t i = 0; i + 1u < udp_len; i += 2u) {
    sum += (uint32_t)(((uint16_t)udp_pkt[i] << 8) | udp_pkt[i + 1u]);
  }
  if ((udp_len & 1u) != 0u) {
    sum += (uint32_t)((uint16_t)udp_pkt[udp_len - 1u] << 8);
  }
  while ((sum >> 16) != 0u) {
    sum = (sum & 0xFFFFu) + (sum >> 16);
  }
  {
    uint16_t csum = (uint16_t)(~sum);
    return (csum == 0u) ? 0xFFFFu : csum;
  }
}

void net_dhcp_reset(struct net_dhcp_state *state) {
  services_mem_zero(state, sizeof(*state));
}

void net_dns_reset(struct net_dns_state *state) {
  services_mem_zero(state, sizeof(*state));
}

/* dhcp_parse_options() was extracted to src/net/core/dhcp_options.c (declared
 * in include/net/dhcp_options.h) so the untrusted-input parser is host-testable
 * in isolation (tests/net/test_net_dhcp_options.c). Behaviour is unchanged. */

int net_dhcp_handle(struct net_dhcp_state *state, struct net_stack_stats *stats,
                    const struct net_ipv4_config *ipv4,
                    const uint8_t *payload, size_t len) {
  const struct net_bootp_hdr *bootp = NULL;
  uint8_t msg_type = 0;
  uint32_t server_id = 0;
  uint32_t subnet_mask = 0;
  uint32_t router = 0;
  uint32_t dns = 0;

  if (!state || !stats || !ipv4 || !payload) {
    return -1;
  }
  if (len < sizeof(struct net_bootp_hdr)) {
    stats->frames_drop++;
    return -1;
  }

  bootp = (const struct net_bootp_hdr *)payload;
  if (bootp->op != 2u || bootp->htype != 1u || bootp->hlen != 6u ||
      services_ntohl32(bootp->xid) != state->xid ||
      services_ntohl32(bootp->magic) != NET_DHCP_MAGIC ||
      !services_mem_equal(bootp->chaddr, ipv4->mac, 6)) {
    return 0;
  }

  dhcp_parse_options(payload + sizeof(struct net_bootp_hdr),
                     len - sizeof(struct net_bootp_hdr), &msg_type, &server_id,
                     &subnet_mask, &router, &dns);

  if (msg_type == NET_DHCP_MSG_OFFER && state->waiting_offer) {
    state->offer_ready = 1;
    state->offered_ip = services_ntohl32(bootp->yiaddr);
    state->server_id = server_id ? server_id : services_ntohl32(bootp->siaddr);
    state->subnet_mask = subnet_mask;
    state->router = router;
    state->dns = dns;
  } else if (msg_type == NET_DHCP_MSG_ACK && state->waiting_ack) {
    state->ack_ready = 1;
    state->ack_ip = services_ntohl32(bootp->yiaddr);
    if (server_id) {
      state->server_id = server_id;
    } else if (!state->server_id) {
      state->server_id = services_ntohl32(bootp->siaddr);
    }
    if (subnet_mask) {
      state->subnet_mask = subnet_mask;
    }
    if (router) {
      state->router = router;
    }
    if (dns) {
      state->dns = dns;
    }
  } else if (msg_type == NET_DHCP_MSG_NAK && state->waiting_ack) {
    state->nak_received = 1;
  }

  return 0;
}

int net_dhcp_send_message(struct net_dhcp_state *state,
                          const struct net_ipv4_config *ipv4, uint8_t msg_type,
                          uint32_t requested_ip, uint32_t server_id,
                          net_service_send_ipv4_fn send_ipv4) {
  uint8_t udp_payload[sizeof(struct net_udp_hdr) + NET_DHCP_MIN_MESSAGE_SIZE];
  struct net_udp_hdr *udp = (struct net_udp_hdr *)udp_payload;
  struct net_bootp_hdr *bootp =
      (struct net_bootp_hdr *)(udp_payload + sizeof(struct net_udp_hdr));
  uint8_t *options = udp_payload + sizeof(struct net_udp_hdr) +
                     sizeof(struct net_bootp_hdr);
  size_t opt_len = 0;

  if (!state || !ipv4 || !send_ipv4) {
    return -1;
  }

  services_mem_zero(udp_payload, sizeof(udp_payload));
  bootp->op = 1u;
  bootp->htype = 1u;
  bootp->hlen = 6u;
  bootp->xid = services_htonl32(state->xid);
  bootp->flags = services_htons16(0x8000u);
  services_mem_copy(bootp->chaddr, ipv4->mac, 6);
  bootp->magic = services_htonl32(NET_DHCP_MAGIC);

  options[opt_len++] = NET_DHCP_OPTION_MESSAGE_TYPE;
  options[opt_len++] = 1u;
  options[opt_len++] = msg_type;
  if (msg_type == NET_DHCP_MSG_REQUEST) {
    uint32_t requested_ip_be = services_htonl32(requested_ip);
    uint32_t server_id_be = services_htonl32(server_id);
    options[opt_len++] = NET_DHCP_OPTION_REQUESTED_IP;
    options[opt_len++] = 4u;
    services_mem_copy(&options[opt_len], &requested_ip_be, 4u);
    opt_len += 4u;
    options[opt_len++] = NET_DHCP_OPTION_SERVER_ID;
    options[opt_len++] = 4u;
    services_mem_copy(&options[opt_len], &server_id_be, 4u);
    opt_len += 4u;
  }
  options[opt_len++] = NET_DHCP_OPTION_PARAM_REQ_LIST;
  options[opt_len++] = 3u;
  options[opt_len++] = NET_DHCP_OPTION_SUBNET_MASK;
  options[opt_len++] = NET_DHCP_OPTION_ROUTER;
  options[opt_len++] = NET_DHCP_OPTION_DNS;

  /* RFC 1542 section 2.1 permits receivers and relays to reject BOOTP/DHCP
   * messages whose UDP data field is shorter than 300 octets. RFC 2132
   * section 3.2 defines END as the end of valid option information and says
   * all subsequent octets should be PAD. Some older ISC-derived servers used
   * by desktop hypervisors enforce that canonical order. */
  options[opt_len++] = NET_DHCP_OPTION_END;
  while (sizeof(struct net_bootp_hdr) + opt_len < NET_DHCP_MIN_MESSAGE_SIZE) {
    options[opt_len++] = 0u;
  }

  udp->src_port = services_htons16(NET_DHCP_CLIENT_PORT);
  udp->dst_port = services_htons16(NET_DHCP_SERVER_PORT);
  udp->len = services_htons16(
      (uint16_t)(sizeof(struct net_udp_hdr) + NET_DHCP_MIN_MESSAGE_SIZE));
  udp->checksum = 0;
  udp->checksum = services_htons16(compute_udp_ipv4_checksum(
      0u, NET_IPV4_ADDR(255, 255, 255, 255), udp_payload,
      sizeof(struct net_udp_hdr) + NET_DHCP_MIN_MESSAGE_SIZE));

  return send_ipv4(NET_L4_PROTO_UDP, 0u,
                   NET_IPV4_ADDR(255, 255, 255, 255), udp_payload,
                   sizeof(struct net_udp_hdr) + NET_DHCP_MIN_MESSAGE_SIZE);
}

int net_dns_send_query_type(struct net_dns_state *state,
                            const struct net_ipv4_config *ipv4,
                            const char *hostname, uint16_t qtype,
                            net_service_send_ipv4_fn send_ipv4) {
  uint8_t udp_payload[sizeof(struct net_udp_hdr) + 300u];
  struct net_udp_hdr *udp = (struct net_udp_hdr *)udp_payload;
  uint8_t *dns_msg = udp_payload + sizeof(struct net_udp_hdr);
  size_t dns_len = 0;
  size_t name_len = 0;

  if (!state || !ipv4 || !hostname || !send_ipv4 || ipv4->dns == 0u ||
      (qtype != 0x0001u && qtype != NET_DNS_TYPE_AAAA)) {
    return -1;
  }
  state->query_type = qtype;

  services_mem_zero(udp_payload, sizeof(udp_payload));
  dns_msg[0] = (uint8_t)((state->query_id >> 8) & 0xFFu);
  dns_msg[1] = (uint8_t)(state->query_id & 0xFFu);
  dns_msg[2] = 0x01u;
  dns_msg[3] = 0x00u;
  dns_msg[4] = 0x00u;
  dns_msg[5] = 0x01u;

  if (net_dns_encode_name(hostname, dns_msg + 12u,
                          sizeof(udp_payload) -
                              sizeof(struct net_udp_hdr) - 16u,
                          &name_len) != 0) {
    return -1;
  }
  dns_len = 12u + name_len;
  dns_msg[dns_len++] = (uint8_t)((qtype >> 8) & 0xFFu);
  dns_msg[dns_len++] = (uint8_t)(qtype & 0xFFu);
  dns_msg[dns_len++] = 0x00u;
  dns_msg[dns_len++] = 0x01u;

  udp->src_port = services_htons16(NET_DNS_CLIENT_PORT);
  udp->dst_port = services_htons16(NET_DNS_SERVER_PORT);
  udp->len = services_htons16((uint16_t)(sizeof(struct net_udp_hdr) + dns_len));
  udp->checksum = 0;
  udp->checksum = services_htons16(compute_udp_ipv4_checksum(
      ipv4->addr, ipv4->dns, udp_payload,
      sizeof(struct net_udp_hdr) + dns_len));
  return send_ipv4(NET_L4_PROTO_UDP, ipv4->addr, ipv4->dns, udp_payload,
                   sizeof(struct net_udp_hdr) + dns_len);
}

int net_dns_send_query(struct net_dns_state *state,
                       const struct net_ipv4_config *ipv4,
                       const char *hostname,
                       net_service_send_ipv4_fn send_ipv4) {
  return net_dns_send_query_type(state, ipv4, hostname, 0x0001u, send_ipv4);
}

int net_dns_handle(struct net_dns_state *state, const uint8_t *payload,
                   size_t len) {
  if (!state || !payload || !state->waiting_reply || len < 12u) {
    return 0;
  }
  if (read_be16(payload) != state->query_id) {
    return 0;
  }
  if (state->query_type == NET_DNS_TYPE_AAAA) {
    struct capy_in6_addr a6;
    if (net_dns_parse_first_aaaa(payload, len, state->query_id,
                                 &a6, &state->answer_ttl) == 0) {
      services_mem_copy(state->answer_ip6, a6.s6_addr, 16u);
      state->response_ready = 1;
      return 0;
    }
  } else if (net_dns_parse_first_a(payload, len, state->query_id,
                                   &state->answer_ip, &state->answer_ttl) == 0) {
    state->response_ready = 1;
    return 0;
  }
  if (net_dns_parse_negative_ttl(payload, len, state->query_id,
                                 &state->answer_negative_ttl) == 0) {
    state->response_is_negative = 1;
    state->response_ready = 1;
  } else {
    state->response_failed = 1;
  }
  return 0;
}

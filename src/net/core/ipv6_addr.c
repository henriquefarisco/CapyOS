/* P12 (Etapa 16B): freestanding RFC 4291 IPv6 literal parsing/formatting,
 * bracketed URL authority parser, DNS AAAA parser, and dual-stack selector.
 * Full wire NDP/SLAAC/IPv6-over-Ethernet RX/TX lands in a dedicated follow-up. */
#include "net/ipv6_addr.h"

#include <stddef.h>
#include <stdint.h>

#define DNS_HDR_LEN 12u
#define DNS_FLAG_QR 0x8000u
#define DNS_RCODE_MASK 0x000Fu
#define DNS_CLASS_IN 0x0001u

static uint16_t read_be16(const uint8_t *p) {
  return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t read_be32(const uint8_t *p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
         ((uint32_t)p[2] << 8) | p[3];
}

static int hex_val(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
  if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
  return -1;
}

static int parse_ipv4_tail(const char *s, uint8_t out[4]) {
  size_t pos = 0u;
  for (int oct = 0; oct < 4; ++oct) {
    uint32_t v = 0u;
    int digits = 0;
    while (s[pos] >= '0' && s[pos] <= '9') {
      v = v * 10u + (uint32_t)(s[pos] - '0');
      if (v > 255u) return -1;
      digits++;
      pos++;
    }
    if (digits == 0) return -1;
    out[oct] = (uint8_t)v;
    if (oct < 3) {
      if (s[pos] != '.') return -1;
      pos++;
    }
  }
  return s[pos] == '\0' ? 0 : -1;
}

int capy_inet_pton6(const char *str, struct capy_in6_addr *out) {
  uint16_t head[8];
  uint16_t tail[8];
  int head_n = 0;
  int tail_n = 0;
  int seen_dc = 0;
  const char *p = str;
  if (!str || !out || !str[0]) return -1;

  for (int i = 0; i < 8; ++i) {
    head[i] = 0u;
    tail[i] = 0u;
  }

  if (p[0] == ':') {
    if (p[1] != ':') return -1;
    seen_dc = 1;
    p += 2;
  }

  while (*p != '\0') {
    const char *seg = p;
    uint32_t val = 0u;
    int digits = 0;
    int has_dot = 0;
    for (const char *q = seg; *q && *q != ':'; ++q) {
      if (*q == '.') { has_dot = 1; break; }
    }
    if (has_dot) {
      uint8_t v4[4];
      if (parse_ipv4_tail(seg, v4) != 0) return -1;
      uint16_t hi = (uint16_t)(((uint16_t)v4[0] << 8) | v4[1]);
      uint16_t lo = (uint16_t)(((uint16_t)v4[2] << 8) | v4[3]);
      if (seen_dc) {
        if (tail_n + 2 > 8) return -1;
        tail[tail_n++] = hi;
        tail[tail_n++] = lo;
      } else {
        if (head_n + 2 > 8) return -1;
        head[head_n++] = hi;
        head[head_n++] = lo;
      }
      break;
    }
    while (*p && *p != ':') {
      int hv = hex_val(*p);
      if (hv < 0 || digits >= 4) return -1;
      val = (val << 4) | (uint32_t)hv;
      digits++;
      p++;
    }
    if (digits == 0) return -1;
    if (seen_dc) {
      if (tail_n >= 8) return -1;
      tail[tail_n++] = (uint16_t)val;
    } else {
      if (head_n >= 8) return -1;
      head[head_n++] = (uint16_t)val;
    }
    if (*p == ':') {
      p++;
      if (*p == ':') {
        if (seen_dc) return -1;
        seen_dc = 1;
        p++;
        if (*p == ':') return -1;
      } else if (*p == '\0') {
        return -1;
      }
    }
  }

  if (seen_dc) {
    if (head_n + tail_n >= 8) return -1;
    int zeros = 8 - head_n - tail_n;
    for (int i = 0; i < head_n; ++i) {
      out->s6_addr[i * 2] = (uint8_t)(head[i] >> 8);
      out->s6_addr[i * 2 + 1] = (uint8_t)(head[i] & 0xFFu);
    }
    for (int i = 0; i < zeros; ++i) {
      int idx = (head_n + i) * 2;
      out->s6_addr[idx] = 0u;
      out->s6_addr[idx + 1] = 0u;
    }
    for (int i = 0; i < tail_n; ++i) {
      int idx = (head_n + zeros + i) * 2;
      out->s6_addr[idx] = (uint8_t)(tail[i] >> 8);
      out->s6_addr[idx + 1] = (uint8_t)(tail[i] & 0xFFu);
    }
  } else {
    if (head_n != 8) return -1;
    for (int i = 0; i < 8; ++i) {
      out->s6_addr[i * 2] = (uint8_t)(head[i] >> 8);
      out->s6_addr[i * 2 + 1] = (uint8_t)(head[i] & 0xFFu);
    }
  }
  return 0;
}

int capy_inet_ntop6(const struct capy_in6_addr *addr, char *out, size_t cap) {
  static const char hex[] = "0123456789abcdef";
  uint16_t words[8];
  int best_start = -1, best_len = 0;
  int cur_start = -1, cur_len = 0;
  size_t pos = 0u;
  if (!addr || !out || cap < 3u) return -1;

  for (int i = 0; i < 8; ++i) {
    words[i] = read_be16(&addr->s6_addr[i * 2]);
    if (words[i] == 0u) {
      if (cur_start < 0) { cur_start = i; cur_len = 1; }
      else cur_len++;
      if (cur_len > best_len) { best_start = cur_start; best_len = cur_len; }
    } else {
      cur_start = -1;
      cur_len = 0;
    }
  }
  if (best_len < 2) { best_start = -1; best_len = 0; }

  for (int i = 0; i < 8; ) {
    if (i == best_start) {
      if (pos + 2u >= cap) return -1;
      out[pos++] = ':';
      out[pos++] = ':';
      i += best_len;
      continue;
    }
    if (i > 0 && !(best_start >= 0 && i == best_start + best_len)) {
      if (pos + 1u >= cap) return -1;
      out[pos++] = ':';
    }
    uint16_t w = words[i++];
    char tmp[4];
    int n = 0;
    if (w == 0u) {
      tmp[n++] = '0';
    } else {
      int shift = 12;
      int started = 0;
      while (shift >= 0) {
        int nib = (int)((w >> shift) & 0xFu);
        if (nib || started || shift == 0) {
          tmp[n++] = hex[nib];
          started = 1;
        }
        shift -= 4;
      }
    }
    if (pos + (size_t)n >= cap) return -1;
    for (int k = 0; k < n; ++k) out[pos++] = tmp[k];
  }
  out[pos] = '\0';
  return (int)pos;
}

int capy_parse_ipv6_url_host(const char *authority,
                             struct capy_in6_addr *out_addr,
                             uint16_t *out_port) {
  char inner[64];
  size_t len = 0u;
  const char *p;
  if (!authority || !out_addr || !out_port || authority[0] != '[') return -1;
  p = authority + 1;
  while (*p && *p != ']') {
    if (len + 1u >= sizeof(inner)) return -1;
    inner[len++] = *p++;
  }
  if (*p != ']' || len == 0u) return -1;
  inner[len] = '\0';
  p++;
  if (capy_inet_pton6(inner, out_addr) != 0) return -1;
  if (*p == '\0') {
    *out_port = 0u;
    return 0;
  }
  if (*p != ':') return -1;
  p++;
  if (!*p) return -1;
  uint32_t port = 0u;
  while (*p) {
    if (*p < '0' || *p > '9') return -1;
    port = port * 10u + (uint32_t)(*p - '0');
    if (port > 65535u) return -1;
    p++;
  }
  if (port == 0u) return -1;
  *out_port = (uint16_t)port;
  return 0;
}

static int dns_skip_name(const uint8_t *msg, size_t len, size_t *off) {
  size_t pos = *off;
  uint32_t depth = 0u;
  while (pos < len) {
    uint8_t c = msg[pos];
    if (c == 0u) { *off = pos + 1u; return 0; }
    if ((c & 0xC0u) == 0xC0u) {
      if (pos + 1u >= len || depth++ > 8u) return -1;
      *off = pos + 2u;
      return 0;
    }
    if (c > 63u || pos + 1u + c > len) return -1;
    pos += (size_t)c + 1u;
  }
  return -1;
}

int net_dns_parse_first_aaaa(const uint8_t *msg, size_t len,
                             uint16_t expected_id,
                             struct capy_in6_addr *out_addr,
                             uint32_t *out_ttl) {
  size_t off = DNS_HDR_LEN;
  uint16_t flags, qd, an;
  if (!msg || len < DNS_HDR_LEN || !out_addr) return -1;
  if (read_be16(msg) != expected_id) return -1;
  flags = read_be16(msg + 2);
  if ((flags & DNS_FLAG_QR) == 0u || (flags & DNS_RCODE_MASK) != 0u) return -1;
  qd = read_be16(msg + 4);
  an = read_be16(msg + 6);
  for (uint16_t i = 0u; i < qd; ++i) {
    if (dns_skip_name(msg, len, &off) != 0 || off + 4u > len) return -1;
    off += 4u;
  }
  for (uint16_t i = 0u; i < an; ++i) {
    uint16_t rtype, rclass, rdlen;
    uint32_t ttl;
    if (dns_skip_name(msg, len, &off) != 0 || off + 10u > len) return -1;
    rtype = read_be16(msg + off);
    rclass = read_be16(msg + off + 2);
    ttl = read_be32(msg + off + 4);
    rdlen = read_be16(msg + off + 8);
    off += 10u;
    if (off + rdlen > len) return -1;
    if (rtype == NET_DNS_TYPE_AAAA && rclass == DNS_CLASS_IN && rdlen == 16u) {
      for (size_t b = 0u; b < 16u; ++b) out_addr->s6_addr[b] = msg[off + b];
      if (out_ttl) *out_ttl = ttl;
      return 0;
    }
    off += rdlen;
  }
  return -1;
}

int capy_dualstack_pick(int has_v6, int v6_route_ok,
                        int has_v4, int v4_route_ok) {
  if (has_v6 && v6_route_ok) return AF_INET6;
  if (has_v4 && v4_route_ok) return 2; /* AF_INET */
  return 0;
}

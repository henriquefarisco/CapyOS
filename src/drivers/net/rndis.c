#include "drivers/net/rndis.h"

struct rndis_msg_hdr {
  uint32_t type;
  uint32_t len;
} __attribute__((packed));

struct rndis_initialize_request_msg {
  uint32_t type;
  uint32_t len;
  uint32_t request_id;
  uint32_t major_version;
  uint32_t minor_version;
  uint32_t max_transfer_size;
} __attribute__((packed));

struct rndis_halt_request_msg {
  uint32_t type;
  uint32_t len;
  uint32_t request_id;
} __attribute__((packed));

struct rndis_query_request_msg {
  uint32_t type;
  uint32_t len;
  uint32_t request_id;
  uint32_t oid;
  uint32_t info_len;
  uint32_t info_offset;
  uint32_t reserved;
} __attribute__((packed));

struct rndis_set_request_msg {
  uint32_t type;
  uint32_t len;
  uint32_t request_id;
  uint32_t oid;
  uint32_t info_len;
  uint32_t info_offset;
  uint32_t reserved;
} __attribute__((packed));

struct rndis_initialize_complete_msg {
  uint32_t type;
  uint32_t len;
  uint32_t request_id;
  uint32_t status;
  uint32_t major_version;
  uint32_t minor_version;
  uint32_t device_flags;
  uint32_t medium;
  uint32_t max_packets_per_transfer;
  uint32_t max_transfer_size;
  uint32_t packet_alignment_factor;
  uint32_t af_list_offset;
  uint32_t af_list_size;
} __attribute__((packed));

struct rndis_query_complete_msg {
  uint32_t type;
  uint32_t len;
  uint32_t request_id;
  uint32_t status;
  uint32_t info_len;
  uint32_t info_offset;
} __attribute__((packed));

struct rndis_set_complete_msg {
  uint32_t type;
  uint32_t len;
  uint32_t request_id;
  uint32_t status;
} __attribute__((packed));

static void rndis_memcpy(void *dst, const void *src, size_t len) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  if (!d || !s) {
    return;
  }
  for (size_t i = 0; i < len; ++i) {
    d[i] = s[i];
  }
}

static size_t rndis_build_info_request(uint8_t *out, size_t cap, uint32_t type,
                                       uint32_t request_id, uint32_t oid,
                                       const void *payload,
                                       size_t payload_len) {
  struct rndis_query_request_msg *msg = (struct rndis_query_request_msg *)out;
  size_t total_len = sizeof(*msg) + payload_len;

  if (!out || cap < total_len) {
    return 0;
  }

  msg->type = type;
  msg->len = (uint32_t)total_len;
  msg->request_id = request_id;
  msg->oid = oid;
  msg->info_len = (uint32_t)payload_len;
  /* MS-RNDIS / Hyper-V vSwitch expects InformationBufferOffset = 20
   * (sizeof(rndis_query_request) - 8) even when payload_len == 0. */
  msg->info_offset = 20u;
  msg->reserved = 0u;
  if (payload_len) {
    rndis_memcpy(msg + 1, payload, payload_len);
  }
  return total_len;
}

size_t rndis_build_initialize_request(uint8_t *out, size_t cap,
                                      uint32_t request_id,
                                      uint32_t major_version,
                                      uint32_t minor_version,
                                      uint32_t max_transfer_size) {
  struct rndis_initialize_request_msg *msg =
      (struct rndis_initialize_request_msg *)out;

  if (!out || cap < sizeof(*msg)) {
    return 0;
  }

  msg->type = RNDIS_MSG_INITIALIZE;
  msg->len = (uint32_t)sizeof(*msg);
  msg->request_id = request_id;
  msg->major_version = major_version;
  msg->minor_version = minor_version;
  msg->max_transfer_size = max_transfer_size;
  return sizeof(*msg);
}

size_t rndis_build_halt_request(uint8_t *out, size_t cap, uint32_t request_id) {
  struct rndis_halt_request_msg *msg = (struct rndis_halt_request_msg *)out;

  if (!out || cap < sizeof(*msg)) {
    return 0;
  }

  msg->type = RNDIS_MSG_HALT;
  msg->len = (uint32_t)sizeof(*msg);
  msg->request_id = request_id;
  return sizeof(*msg);
}

size_t rndis_build_query_request(uint8_t *out, size_t cap, uint32_t request_id,
                                 uint32_t oid, const void *payload,
                                 size_t payload_len) {
  return rndis_build_info_request(out, cap, RNDIS_MSG_QUERY, request_id, oid,
                                  payload, payload_len);
}

size_t rndis_build_set_request(uint8_t *out, size_t cap, uint32_t request_id,
                               uint32_t oid, const void *payload,
                               size_t payload_len) {
  return rndis_build_info_request(out, cap, RNDIS_MSG_SET, request_id, oid,
                                  payload, payload_len);
}

int rndis_parse_initialize_complete(const uint8_t *buf, size_t len,
                                    struct rndis_initialize_complete *out) {
  const struct rndis_initialize_complete_msg *msg =
      (const struct rndis_initialize_complete_msg *)buf;

  if (!buf || !out || len < sizeof(*msg)) {
    return -1;
  }
  if (msg->type != RNDIS_MSG_INITIALIZE_COMPLETE ||
      msg->len < sizeof(*msg) || (size_t)msg->len > len) {
    return -2;
  }

  out->request_id = msg->request_id;
  out->status = msg->status;
  out->major_version = msg->major_version;
  out->minor_version = msg->minor_version;
  out->device_flags = msg->device_flags;
  out->medium = msg->medium;
  out->max_packets_per_transfer = msg->max_packets_per_transfer;
  out->max_transfer_size = msg->max_transfer_size;
  out->packet_alignment_factor = msg->packet_alignment_factor;
  out->af_list_offset = msg->af_list_offset;
  out->af_list_size = msg->af_list_size;
  return 0;
}

int rndis_parse_query_complete(const uint8_t *buf, size_t len,
                               uint32_t expected_request_id,
                               const uint8_t **out_payload,
                               size_t *out_payload_len) {
  const struct rndis_query_complete_msg *msg =
      (const struct rndis_query_complete_msg *)buf;
  size_t payload_offset = 0;

  if (!buf || !out_payload || !out_payload_len || len < sizeof(*msg)) {
    return -1;
  }
  if (msg->type != RNDIS_MSG_QUERY_COMPLETE || msg->len < sizeof(*msg) ||
      (size_t)msg->len > len || msg->request_id != expected_request_id ||
      msg->status != RNDIS_STATUS_SUCCESS) {
    return -2;
  }

  payload_offset = sizeof(uint32_t) * 2u + (size_t)msg->info_offset;
  if (msg->info_len == 0u) {
    *out_payload = NULL;
    *out_payload_len = 0u;
    return 0;
  }
  if (payload_offset > len || (size_t)msg->info_len > (len - payload_offset)) {
    return -3;
  }

  *out_payload = buf + payload_offset;
  *out_payload_len = (size_t)msg->info_len;
  return 0;
}

int rndis_parse_query_complete_u32(const uint8_t *buf, size_t len,
                                   uint32_t expected_request_id,
                                   uint32_t *out_value) {
  const uint8_t *payload = NULL;
  size_t payload_len = 0u;

  if (!out_value) {
    return -1;
  }
  if (rndis_parse_query_complete(buf, len, expected_request_id, &payload,
                                 &payload_len) != 0) {
    return -2;
  }
  if (!payload || payload_len < sizeof(uint32_t)) {
    return -3;
  }

  *out_value = ((uint32_t)payload[0]) | ((uint32_t)payload[1] << 8) |
               ((uint32_t)payload[2] << 16) | ((uint32_t)payload[3] << 24);
  return 0;
}

int rndis_parse_set_complete(const uint8_t *buf, size_t len,
                             uint32_t expected_request_id,
                             struct rndis_set_complete *out) {
  const struct rndis_set_complete_msg *msg =
      (const struct rndis_set_complete_msg *)buf;

  if (!buf || !out || len < sizeof(*msg)) {
    return -1;
  }
  if (msg->type != RNDIS_MSG_SET_COMPLETE || msg->len < sizeof(*msg) ||
      (size_t)msg->len > len || msg->request_id != expected_request_id) {
    return -2;
  }

  out->request_id = msg->request_id;
  out->status = msg->status;
  return 0;
}

struct rndis_data_packet_msg {
  uint32_t type;
  uint32_t len;
  uint32_t data_offset;
  uint32_t data_len;
  uint32_t oob_data_offset;
  uint32_t oob_data_len;
  uint32_t num_oob_data_elements;
  uint32_t per_pkt_info_offset;
  uint32_t per_pkt_info_len;
  uint32_t vc_handle;
  uint32_t reserved;
} __attribute__((packed));

struct rndis_keepalive_complete_msg {
  uint32_t type;
  uint32_t len;
  uint32_t request_id;
  uint32_t status;
} __attribute__((packed));

static void rndis_memzero(void *dst, size_t len) {
  uint8_t *d = (uint8_t *)dst;
  if (!d) {
    return;
  }
  for (size_t i = 0; i < len; ++i) {
    d[i] = 0u;
  }
}

size_t rndis_build_data_packet_header(uint8_t *out, size_t cap,
                                      size_t frame_len) {
  struct rndis_data_packet_msg *msg = (struct rndis_data_packet_msg *)out;
  size_t total_len = sizeof(*msg) + frame_len;

  if (!out || frame_len == 0u || total_len < frame_len || cap < total_len) {
    return 0u;
  }
  rndis_memzero(msg, sizeof(*msg));
  msg->type = RNDIS_MSG_PACKET;
  msg->len = (uint32_t)total_len;
  msg->data_offset = (uint32_t)(sizeof(*msg) - 8u);
  msg->data_len = (uint32_t)frame_len;
  return total_len;
}

size_t rndis_build_data_packet(uint8_t *out, size_t cap, const uint8_t *frame,
                               size_t frame_len) {
  struct rndis_data_packet_msg *msg = (struct rndis_data_packet_msg *)out;
  size_t total_len = rndis_build_data_packet_header(out, cap, frame_len);

  if (total_len == 0u || !frame) {
    return 0u;
  }
  rndis_memcpy(msg + 1, frame, frame_len);
  return total_len;
}

int rndis_parse_data_packet(const uint8_t *buf, size_t len,
                            const uint8_t **out_frame, size_t *out_frame_len,
                            size_t *out_msg_len) {
  const struct rndis_data_packet_msg *msg =
      (const struct rndis_data_packet_msg *)buf;
  size_t msg_len = 0u;
  size_t frame_offset = 0u;
  size_t frame_len = 0u;

  if (!buf || !out_frame || !out_frame_len || len < sizeof(*msg)) {
    return -1;
  }
  if (msg->type != RNDIS_MSG_PACKET) {
    return -2;
  }
  msg_len = (size_t)msg->len;
  if (msg_len < sizeof(*msg) || msg_len > len) {
    return -3;
  }
  frame_offset = 8u + (size_t)msg->data_offset;
  frame_len = (size_t)msg->data_len;
  if (msg->data_offset < (sizeof(*msg) - 8u) || frame_len == 0u ||
      frame_offset > msg_len || frame_len > (msg_len - frame_offset)) {
    return -4;
  }

  *out_frame = buf + frame_offset;
  *out_frame_len = frame_len;
  if (out_msg_len) {
    *out_msg_len = msg_len;
  }
  return 0;
}

static uint32_t rndis_get_le32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}

static uint32_t rndis_csum_accumulate(uint32_t sum, const uint8_t *data,
                                      size_t len) {
  while (len >= 2u) {
    sum += ((uint32_t)data[0] << 8) | (uint32_t)data[1];
    data += 2u;
    len -= 2u;
  }
  if (len != 0u) {
    sum += (uint32_t)data[0] << 8;
  }
  return sum;
}

static uint16_t rndis_csum_fold(uint32_t sum) {
  while ((sum >> 16) != 0u) {
    sum = (sum & 0xFFFFu) + (sum >> 16);
  }
  return (uint16_t)(~sum & 0xFFFFu);
}

static void rndis_repair_ipv4_checksums(uint8_t *frame, size_t frame_len,
                                        uint32_t csum_info) {
  uint8_t *ip = NULL;
  size_t ihl = 0u;
  size_t ip_total = 0u;
  uint8_t proto = 0u;

  if (!frame || frame_len < 34u || frame[12] != 0x08u || frame[13] != 0x00u) {
    return;
  }
  ip = frame + 14u;
  if ((ip[0] >> 4) != 4u) {
    return;
  }
  ihl = (size_t)(ip[0] & 0x0Fu) * 4u;
  ip_total = ((size_t)ip[2] << 8) | (size_t)ip[3];
  if (ihl < 20u || ip_total < ihl || (14u + ip_total) > frame_len) {
    return;
  }

  if ((csum_info & RNDIS_RX_CSUM_IP_FAILED) == 0u &&
      (csum_info & (RNDIS_RX_CSUM_IP_SUCCEEDED | RNDIS_RX_CSUM_LOOPBACK |
                    RNDIS_RX_CSUM_IP_VALUE_INVALID)) != 0u) {
    uint16_t ip_csum = 0u;
    ip[10] = 0u;
    ip[11] = 0u;
    ip_csum = rndis_csum_fold(rndis_csum_accumulate(0u, ip, ihl));
    ip[10] = (uint8_t)(ip_csum >> 8);
    ip[11] = (uint8_t)(ip_csum & 0xFFu);
  }

  /* Do not rewrite L4 checksums on IPv4 fragments. */
  if (((ip[6] & 0x3Fu) != 0u) || ip[7] != 0u) {
    return;
  }

  proto = ip[9];
  if (proto == 6u || proto == 17u) {
    uint8_t *l4 = ip + ihl;
    size_t l4_len = ip_total - ihl;
    uint8_t pseudo[12];
    int fix_tcp =
        (proto == 6u && l4_len >= 20u &&
         (csum_info & RNDIS_RX_CSUM_TCP_FAILED) == 0u &&
         (csum_info & (RNDIS_RX_CSUM_TCP_SUCCEEDED | RNDIS_RX_CSUM_LOOPBACK |
                       RNDIS_RX_CSUM_TCP_VALUE_INVALID)) != 0u);
    int fix_udp =
        (proto == 17u && l4_len >= 8u &&
         (csum_info & RNDIS_RX_CSUM_UDP_FAILED) == 0u &&
         (csum_info & (RNDIS_RX_CSUM_UDP_SUCCEEDED | RNDIS_RX_CSUM_LOOPBACK)) !=
             0u);

    if (!fix_tcp && !fix_udp) {
      return;
    }
    rndis_memcpy(pseudo + 0u, ip + 12u, 8u);
    pseudo[8] = 0u;
    pseudo[9] = proto;
    pseudo[10] = (uint8_t)((l4_len >> 8) & 0xFFu);
    pseudo[11] = (uint8_t)(l4_len & 0xFFu);

    if (fix_tcp) {
      uint16_t tcp_csum = 0u;
      uint32_t sum = 0u;
      l4[16] = 0u;
      l4[17] = 0u;
      sum = rndis_csum_accumulate(0u, pseudo, sizeof(pseudo));
      sum = rndis_csum_accumulate(sum, l4, l4_len);
      tcp_csum = rndis_csum_fold(sum);
      l4[16] = (uint8_t)(tcp_csum >> 8);
      l4[17] = (uint8_t)(tcp_csum & 0xFFu);
    } else {
      uint16_t udp_csum = 0u;
      uint32_t sum = 0u;
      l4[6] = 0u;
      l4[7] = 0u;
      sum = rndis_csum_accumulate(0u, pseudo, sizeof(pseudo));
      sum = rndis_csum_accumulate(sum, l4, l4_len);
      udp_csum = rndis_csum_fold(sum);
      if (udp_csum == 0u) {
        udp_csum = 0xFFFFu;
      }
      l4[6] = (uint8_t)(udp_csum >> 8);
      l4[7] = (uint8_t)(udp_csum & 0xFFu);
    }
  }
}

int rndis_extract_normalized_frame(const uint8_t *buf, size_t len,
                                   uint8_t *out_frame, size_t out_cap,
                                   size_t *out_frame_len,
                                   size_t *out_msg_len) {
  const struct rndis_data_packet_msg *msg =
      (const struct rndis_data_packet_msg *)buf;
  const uint8_t *raw_frame = NULL;
  size_t raw_len = 0u;
  size_t msg_len = 0u;
  size_t frame_len = 0u;
  int has_csum_ppi = 0;
  uint32_t csum_info = 0u;
  int rc = 0;

  if (!out_frame || !out_frame_len) {
    return -1;
  }
  rc = rndis_parse_data_packet(buf, len, &raw_frame, &raw_len, &msg_len);
  if (rc != 0) {
    return rc;
  }
  if (raw_len > out_cap) {
    return -5;
  }

  rndis_memcpy(out_frame, raw_frame, raw_len);
  frame_len = raw_len;

  /* Strip 802.1p priority-only tags (VLAN ID 0) emitted by Hyper-V vSwitch QoS
   * so the untagged IPv4/ARP stack sees the inner EtherType directly. */
  if (frame_len >= 18u && out_frame[12] == 0x81u && out_frame[13] == 0x00u) {
    uint16_t tci = (uint16_t)(((uint16_t)out_frame[14] << 8) | out_frame[15]);
    if ((tci & 0x0FFFu) == 0u) {
      for (size_t i = 12u; i + 4u < frame_len; ++i) {
        out_frame[i] = out_frame[i + 4u];
      }
      frame_len -= 4u;
    }
  }

  if (msg->per_pkt_info_offset != 0u && msg->per_pkt_info_len >= 12u) {
    size_t ppi_base = 8u + (size_t)msg->per_pkt_info_offset;
    size_t ppi_len = (size_t)msg->per_pkt_info_len;
    if (msg->per_pkt_info_offset >= (sizeof(*msg) - 8u) &&
        ppi_base <= msg_len && ppi_len <= (msg_len - ppi_base)) {
      const uint8_t *ppi = buf + ppi_base;
      size_t rem = ppi_len;
      while (rem >= 12u) {
        uint32_t entry_size = rndis_get_le32(ppi + 0u);
        uint32_t type_raw = rndis_get_le32(ppi + 4u);
        uint32_t val_off = rndis_get_le32(ppi + 8u);
        uint32_t internal = (type_raw >> 31) & 1u;
        uint32_t ppi_type = type_raw & 0x7FFFFFFFu;

        if (entry_size < 12u || entry_size > rem || val_off < 12u ||
            val_off > entry_size) {
          break;
        }
        if (internal == 0u && ppi_type == RNDIS_PPI_TCPIP_CHKSUM &&
            (entry_size - val_off) >= 4u) {
          csum_info = rndis_get_le32(ppi + val_off);
          has_csum_ppi = 1;
        }
        ppi += entry_size;
        rem -= entry_size;
      }
    }
  }

  if (has_csum_ppi) {
    rndis_repair_ipv4_checksums(out_frame, frame_len, csum_info);
  }

  *out_frame_len = frame_len;
  if (out_msg_len) {
    *out_msg_len = msg_len;
  }
  return 0;
}

size_t rndis_build_keepalive_complete(uint8_t *out, size_t cap,
                                      uint32_t request_id, uint32_t status) {
  struct rndis_keepalive_complete_msg *msg =
      (struct rndis_keepalive_complete_msg *)out;
  if (!out || cap < sizeof(*msg)) {
    return 0u;
  }
  msg->type = RNDIS_MSG_KEEPALIVE_COMPLETE;
  msg->len = (uint32_t)sizeof(*msg);
  msg->request_id = request_id;
  msg->status = status;
  return sizeof(*msg);
}

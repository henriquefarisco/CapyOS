#include "drivers/net/netvsp.h"

struct netvsp_message_header {
  uint32_t message_type;
  uint32_t message_len;
  uint32_t channel_type;
  uint32_t payload_len;
  uint32_t reserved;
} __attribute__((packed));

struct netvsp_init_message {
  uint32_t message_type;
  uint32_t message_len;
  uint32_t protocol_major;
  uint32_t protocol_minor;
} __attribute__((packed));

struct netvsp_init_complete_message {
  uint32_t message_type;
  uint32_t message_len;
  uint32_t status;
  uint32_t protocol_major;
  uint32_t protocol_minor;
} __attribute__((packed));

static void netvsp_memcpy(void *dst, const void *src, size_t len) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;

  if (!d || !s) {
    return;
  }
  for (size_t i = 0; i < len; ++i) {
    d[i] = s[i];
  }
}

size_t netvsp_build_init_message(uint8_t *out, size_t cap, uint32_t major,
                                 uint32_t minor) {
  struct netvsp_init_message *msg = (struct netvsp_init_message *)out;

  if (!out || cap < sizeof(*msg)) {
    return 0u;
  }

  msg->message_type = NETVSP_MSG_INIT;
  msg->message_len = (uint32_t)sizeof(*msg);
  msg->protocol_major = major;
  msg->protocol_minor = minor;
  return sizeof(*msg);
}

int netvsp_parse_init_complete(const uint8_t *buf, size_t len,
                               struct netvsp_init_complete *out) {
  const struct netvsp_init_complete_message *msg =
      (const struct netvsp_init_complete_message *)buf;

  if (!buf || !out || len < sizeof(*msg)) {
    return -1;
  }
  if (msg->message_type != NETVSP_MSG_INIT_COMPLETE ||
      msg->message_len < sizeof(*msg) || (size_t)msg->message_len > len) {
    return -2;
  }

  out->status = msg->status;
  out->protocol_major = msg->protocol_major;
  out->protocol_minor = msg->protocol_minor;
  return 0;
}

size_t netvsp_build_rndis_control_message(uint8_t *out, size_t cap,
                                          const uint8_t *payload,
                                          size_t payload_len) {
  struct netvsp_message_header *msg = (struct netvsp_message_header *)out;
  size_t total_len = sizeof(*msg) + payload_len;

  if (!out || !payload || cap < total_len) {
    return 0u;
  }

  msg->message_type = NETVSP_MSG_SEND_RNDIS_CONTROL;
  msg->message_len = (uint32_t)total_len;
  msg->channel_type = NETVSP_CHANNEL_TYPE_CONTROL;
  msg->payload_len = (uint32_t)payload_len;
  msg->reserved = 0u;
  netvsp_memcpy(out + sizeof(*msg), payload, payload_len);
  return total_len;
}

int netvsp_parse_rndis_control_message(const uint8_t *buf, size_t len,
                                       struct netvsp_transport_info *info,
                                       const uint8_t **out_payload,
                                       size_t *out_payload_len) {
  const struct netvsp_message_header *msg =
      (const struct netvsp_message_header *)buf;
  size_t payload_offset = sizeof(*msg);

  if (!buf || !info || !out_payload || !out_payload_len ||
      len < sizeof(*msg)) {
    return -1;
  }
  if (msg->message_type != NETVSP_MSG_SEND_RNDIS_CONTROL ||
      msg->message_len < sizeof(*msg) || (size_t)msg->message_len > len) {
    return -2;
  }
  if (msg->channel_type != NETVSP_CHANNEL_TYPE_CONTROL) {
    return -3;
  }
  if ((size_t)msg->payload_len > ((size_t)msg->message_len - payload_offset)) {
    return -4;
  }

  info->message_type = msg->message_type;
  info->channel_type = msg->channel_type;
  info->payload_len = msg->payload_len;

  if (msg->payload_len == 0u) {
    *out_payload = NULL;
    *out_payload_len = 0u;
    return 0;
  }

  *out_payload = buf + payload_offset;
  *out_payload_len = msg->payload_len;
  return 0;
}

static void netvsp_memzero(void *dst, size_t len) {
  uint8_t *d = (uint8_t *)dst;
  if (!d) {
    return;
  }
  for (size_t i = 0; i < len; ++i) {
    d[i] = 0u;
  }
}

static void netvsp_put_le16(uint8_t *dst, uint16_t v) {
  dst[0] = (uint8_t)(v & 0xFFu);
  dst[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void netvsp_put_le32(uint8_t *dst, uint32_t v) {
  dst[0] = (uint8_t)(v & 0xFFu);
  dst[1] = (uint8_t)((v >> 8) & 0xFFu);
  dst[2] = (uint8_t)((v >> 16) & 0xFFu);
  dst[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void netvsp_put_le64(uint8_t *dst, uint64_t v) {
  for (uint32_t i = 0; i < 8u; ++i) {
    dst[i] = (uint8_t)((v >> (i * 8u)) & 0xFFu);
  }
}

static uint32_t netvsp_get_le32(const uint8_t *src) {
  return ((uint32_t)src[0]) | ((uint32_t)src[1] << 8) |
         ((uint32_t)src[2] << 16) | ((uint32_t)src[3] << 24);
}

size_t netvsp_wire_build_init(uint8_t *out, size_t cap,
                              uint32_t protocol_version) {
  if (!out || cap < NETVSP_WIRE_MSG_SIZE) {
    return 0u;
  }
  netvsp_memzero(out, NETVSP_WIRE_MSG_SIZE);
  netvsp_put_le32(out + 0u, NETVSP_WIRE_MSG_INIT);
  netvsp_put_le32(out + 4u, protocol_version);
  netvsp_put_le32(out + 8u, protocol_version);
  return NETVSP_WIRE_MSG_SIZE;
}

int netvsp_wire_parse_init_complete(const uint8_t *buf, size_t len,
                                    struct netvsp_wire_init_complete *out) {
  if (!buf || !out || len < 16u) {
    return -1;
  }
  if (netvsp_get_le32(buf + 0u) != NETVSP_WIRE_MSG_INIT_COMPLETE) {
    return -2;
  }
  out->negotiated_protocol_ver = netvsp_get_le32(buf + 4u);
  out->max_mdl_chain_len = netvsp_get_le32(buf + 8u);
  out->status = netvsp_get_le32(buf + 12u);
  return 0;
}

size_t netvsp_wire_build_ndis_config(uint8_t *out, size_t cap, uint32_t mtu,
                                     uint64_t capabilities) {
  if (!out || cap < NETVSP_WIRE_MSG_SIZE) {
    return 0u;
  }
  netvsp_memzero(out, NETVSP_WIRE_MSG_SIZE);
  netvsp_put_le32(out + 0u, NETVSP_WIRE_MSG2_SEND_NDIS_CONFIG);
  netvsp_put_le32(out + 4u, mtu);
  netvsp_put_le32(out + 8u, 0u);
  netvsp_put_le64(out + 12u, capabilities);
  return NETVSP_WIRE_MSG_SIZE;
}

size_t netvsp_wire_build_ndis_version(uint8_t *out, size_t cap,
                                      uint32_t ndis_major,
                                      uint32_t ndis_minor) {
  if (!out || cap < NETVSP_WIRE_MSG_SIZE) {
    return 0u;
  }
  netvsp_memzero(out, NETVSP_WIRE_MSG_SIZE);
  netvsp_put_le32(out + 0u, NETVSP_WIRE_MSG1_SEND_NDIS_VERSION);
  netvsp_put_le32(out + 4u, ndis_major);
  netvsp_put_le32(out + 8u, ndis_minor);
  return NETVSP_WIRE_MSG_SIZE;
}

size_t netvsp_wire_build_send_recv_buf(uint8_t *out, size_t cap,
                                       uint32_t gpadl_handle, uint16_t id) {
  if (!out || cap < NETVSP_WIRE_MSG_SIZE || gpadl_handle == 0u) {
    return 0u;
  }
  netvsp_memzero(out, NETVSP_WIRE_MSG_SIZE);
  netvsp_put_le32(out + 0u, NETVSP_WIRE_MSG1_SEND_RECV_BUF);
  netvsp_put_le32(out + 4u, gpadl_handle);
  netvsp_put_le16(out + 8u, id);
  return NETVSP_WIRE_MSG_SIZE;
}

int netvsp_wire_parse_send_recv_buf_complete(
    const uint8_t *buf, size_t len,
    struct netvsp_wire_recv_buf_complete *out) {
  if (!buf || !out || len < 12u) {
    return -1;
  }
  if (netvsp_get_le32(buf + 0u) != NETVSP_WIRE_MSG1_SEND_RECV_BUF_COMPLETE) {
    return -2;
  }
  netvsp_memzero(out, sizeof(*out));
  out->status = netvsp_get_le32(buf + 4u);
  out->num_sections = netvsp_get_le32(buf + 8u);
  if (out->num_sections >= 1u && len >= 28u) {
    out->first_offset = netvsp_get_le32(buf + 12u);
    out->first_sub_alloc_size = netvsp_get_le32(buf + 16u);
    out->first_num_sub_allocs = netvsp_get_le32(buf + 20u);
    out->first_end_offset = netvsp_get_le32(buf + 24u);
  }
  return 0;
}

size_t netvsp_wire_build_send_rndis_pkt(uint8_t *out, size_t cap,
                                        uint32_t channel_type,
                                        uint32_t send_buf_section_index,
                                        uint32_t send_buf_section_size) {
  if (!out || cap < NETVSP_WIRE_MSG_SIZE) {
    return 0u;
  }
  netvsp_memzero(out, NETVSP_WIRE_MSG_SIZE);
  netvsp_put_le32(out + 0u, NETVSP_WIRE_MSG1_SEND_RNDIS_PKT);
  netvsp_put_le32(out + 4u, channel_type);
  netvsp_put_le32(out + 8u, send_buf_section_index);
  netvsp_put_le32(out + 12u, send_buf_section_size);
  return NETVSP_WIRE_MSG_SIZE;
}

size_t netvsp_wire_build_send_rndis_pkt_complete(uint8_t *out, size_t cap,
                                                 uint32_t status) {
  if (!out || cap < NETVSP_WIRE_MSG_SIZE) {
    return 0u;
  }
  netvsp_memzero(out, NETVSP_WIRE_MSG_SIZE);
  netvsp_put_le32(out + 0u, NETVSP_WIRE_MSG1_SEND_RNDIS_PKT_COMPLETE);
  netvsp_put_le32(out + 4u, status);
  return NETVSP_WIRE_MSG_SIZE;
}

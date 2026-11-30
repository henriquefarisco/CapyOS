#ifndef DRIVERS_NET_NETVSP_H
#define DRIVERS_NET_NETVSP_H

#include <stddef.h>
#include <stdint.h>

#define NETVSP_MSG_INIT 0x00000001u
#define NETVSP_MSG_INIT_COMPLETE 0x80000001u
#define NETVSP_MSG_SEND_RNDIS_CONTROL 0x00010001u
#define NETVSP_CHANNEL_TYPE_CONTROL 0x00000000u
#define NETVSP_STATUS_SUCCESS 0x00000000u

/* Authentic Hyper-V NVSP wire framing (40-byte packed union messages) */
#define NETVSP_WIRE_MSG_SIZE 40u
#define NETVSP_WIRE_MSG_INIT 1u
#define NETVSP_WIRE_MSG_INIT_COMPLETE 2u
#define NETVSP_WIRE_MSG1_SEND_NDIS_VERSION 100u
#define NETVSP_WIRE_MSG1_SEND_RECV_BUF 101u
#define NETVSP_WIRE_MSG1_SEND_RECV_BUF_COMPLETE 102u
#define NETVSP_WIRE_MSG1_REVOKE_RECV_BUF 103u
#define NETVSP_WIRE_MSG1_SEND_SEND_BUF 104u
#define NETVSP_WIRE_MSG1_SEND_SEND_BUF_COMPLETE 105u
#define NETVSP_WIRE_MSG1_SEND_RNDIS_PKT 107u
#define NETVSP_WIRE_MSG1_SEND_RNDIS_PKT_COMPLETE 108u
#define NETVSP_WIRE_MSG2_SEND_NDIS_CONFIG 125u

#define NETVSP_WIRE_STATUS_NONE 0u
#define NETVSP_WIRE_STATUS_SUCCESS 1u

#define NETVSP_WIRE_CHAN_DATA 0u
#define NETVSP_WIRE_CHAN_CONTROL 1u
#define NETVSP_WIRE_INVALID_SECTION_INDEX 0xFFFFFFFFu
#define NETVSP_WIRE_RECV_BUF_ID 0xCAFEu

#define NETVSP_PROTO_V1 0x00000002u
#define NETVSP_PROTO_V2 0x00030002u
#define NETVSP_PROTO_V4 0x00040000u
#define NETVSP_PROTO_V5 0x00050000u
#define NETVSP_PROTO_V6 0x00060000u
#define NETVSP_PROTO_V61 0x00060001u

struct netvsp_wire_init_complete {
  uint32_t negotiated_protocol_ver;
  uint32_t max_mdl_chain_len;
  uint32_t status;
};

struct netvsp_wire_recv_buf_complete {
  uint32_t status;
  uint32_t num_sections;
  uint32_t first_offset;
  uint32_t first_sub_alloc_size;
  uint32_t first_num_sub_allocs;
  uint32_t first_end_offset;
};

struct netvsp_init_complete {
  uint32_t status;
  uint32_t protocol_major;
  uint32_t protocol_minor;
};

struct netvsp_transport_info {
  uint32_t message_type;
  uint32_t channel_type;
  uint32_t payload_len;
};

size_t netvsp_build_init_message(uint8_t *out, size_t cap, uint32_t major,
                                 uint32_t minor);
int netvsp_parse_init_complete(const uint8_t *buf, size_t len,
                               struct netvsp_init_complete *out);
size_t netvsp_build_rndis_control_message(uint8_t *out, size_t cap,
                                          const uint8_t *payload,
                                          size_t payload_len);
int netvsp_parse_rndis_control_message(const uint8_t *buf, size_t len,
                                       struct netvsp_transport_info *info,
                                       const uint8_t **out_payload,
                                       size_t *out_payload_len);

size_t netvsp_wire_build_init(uint8_t *out, size_t cap,
                              uint32_t protocol_version);
int netvsp_wire_parse_init_complete(const uint8_t *buf, size_t len,
                                    struct netvsp_wire_init_complete *out);
size_t netvsp_wire_build_ndis_config(uint8_t *out, size_t cap, uint32_t mtu,
                                     uint64_t capabilities);
size_t netvsp_wire_build_ndis_version(uint8_t *out, size_t cap,
                                      uint32_t ndis_major,
                                      uint32_t ndis_minor);
size_t netvsp_wire_build_send_recv_buf(uint8_t *out, size_t cap,
                                       uint32_t gpadl_handle, uint16_t id);
int netvsp_wire_parse_send_recv_buf_complete(
    const uint8_t *buf, size_t len,
    struct netvsp_wire_recv_buf_complete *out);
size_t netvsp_wire_build_send_rndis_pkt(uint8_t *out, size_t cap,
                                        uint32_t channel_type,
                                        uint32_t send_buf_section_index,
                                        uint32_t send_buf_section_size);
size_t netvsp_wire_build_send_rndis_pkt_complete(uint8_t *out, size_t cap,
                                                 uint32_t status);

#endif /* DRIVERS_NET_NETVSP_H */

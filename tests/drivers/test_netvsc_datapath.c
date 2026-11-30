#include <stdio.h>
#include <string.h>

#include "drivers/net/netvsc_backend.h"
#include "drivers/net/netvsc_vmbus.h"
#include "drivers/net/netvsp.h"
#include "drivers/net/rndis.h"

#define MOCK_RING_MAX_PKTS 64u

struct mock_vmbus_pkt {
  uint32_t len;
  uint8_t bytes[512];
};

struct mock_nvsc_bus {
  struct mock_vmbus_pkt rx_ring[MOCK_RING_MAX_PKTS];
  uint32_t rx_head;
  uint32_t rx_tail;
  uint32_t rx_count;
  uint32_t rx_gpadl;
  uint32_t rx_gpadl_size;
  uint32_t ndis_config_mtu;
  uint32_t ndis_ver_major;
  uint32_t ndis_ver_minor;
  uint32_t comp_acks;
  uint32_t keepalive_replies;
  uint32_t data_tx_count;
  uint32_t last_data_tx_frame_len;
  uint8_t last_data_tx_frame[1600];
  int defer_tx_completions;
  uint64_t deferred_trans_ids[64];
  uint32_t deferred_count;
};

static struct mock_nvsc_bus g_bus;

static uint16_t rd_le16(const uint8_t *p) {
  return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}
static uint32_t rd_le32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}
static uint64_t rd_le64(const uint8_t *p) {
  uint64_t v = 0u;
  for (uint32_t i = 0; i < 8u; ++i) v |= ((uint64_t)p[i]) << (i * 8u);
  return v;
}
static void wr_le16(uint8_t *p, uint16_t v) {
  p[0] = (uint8_t)(v & 0xFFu);
  p[1] = (uint8_t)((v >> 8) & 0xFFu);
}
static void wr_le32(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)(v & 0xFFu);
  p[1] = (uint8_t)((v >> 8) & 0xFFu);
  p[2] = (uint8_t)((v >> 16) & 0xFFu);
  p[3] = (uint8_t)((v >> 24) & 0xFFu);
}
static void wr_le64(uint8_t *p, uint64_t v) {
  for (uint32_t i = 0; i < 8u; ++i) p[i] = (uint8_t)((v >> (i * 8u)) & 0xFFu);
}

static void bus_push_pkt(const void *data, uint32_t len) {
  if (g_bus.rx_count >= MOCK_RING_MAX_PKTS || len > 512u) return;
  struct mock_vmbus_pkt *slot = &g_bus.rx_ring[g_bus.rx_tail];
  slot->len = len;
  memcpy(slot->bytes, data, len);
  g_bus.rx_tail = (g_bus.rx_tail + 1u) % MOCK_RING_MAX_PKTS;
  g_bus.rx_count++;
}

static void bus_push_comp(uint64_t trans_id, const uint8_t *payload,
                          uint32_t payload_len) {
  uint8_t pkt[128];
  uint32_t aligned = ((16u + payload_len) + 7u) & ~7u;
  memset(pkt, 0, aligned);
  wr_le16(pkt + 0u, 0x000Bu);
  wr_le16(pkt + 2u, 2u);
  wr_le16(pkt + 4u, (uint16_t)(aligned >> 3));
  wr_le64(pkt + 8u, trans_id);
  if (payload && payload_len) memcpy(pkt + 16u, payload, payload_len);
  bus_push_pkt(pkt, aligned);
}

static void bus_push_xfer_ranges(uint64_t host_trans_id, uint16_t flags,
                                 const uint32_t *offsets,
                                 const uint32_t *counts, uint32_t range_cnt) {
  uint8_t pkt[256];
  uint8_t nvsp[NETVSP_WIRE_MSG_SIZE];
  uint32_t hdr_len = 24u + range_cnt * 8u;
  uint32_t aligned_hdr = (hdr_len + 7u) & ~7u;
  uint32_t total = aligned_hdr + NETVSP_WIRE_MSG_SIZE;

  memset(pkt, 0, total);
  wr_le16(pkt + 0u, 0x0007u);
  wr_le16(pkt + 2u, (uint16_t)(aligned_hdr >> 3));
  wr_le16(pkt + 4u, (uint16_t)(total >> 3));
  wr_le16(pkt + 6u, flags);
  wr_le64(pkt + 8u, host_trans_id);
  wr_le16(pkt + 16u, NETVSP_WIRE_RECV_BUF_ID);
  wr_le32(pkt + 20u, range_cnt);
  for (uint32_t i = 0; i < range_cnt; ++i) {
    wr_le32(pkt + 24u + i * 8u, counts[i]);
    wr_le32(pkt + 28u + i * 8u, offsets[i]);
  }
  (void)netvsp_wire_build_send_rndis_pkt(nvsp, sizeof(nvsp),
                                         NETVSP_WIRE_CHAN_DATA,
                                         NETVSP_WIRE_INVALID_SECTION_INDEX, 0u);
  memcpy(pkt + aligned_hdr, nvsp, sizeof(nvsp));
  bus_push_pkt(pkt, total);
}

static int mock_bus_query_offer(struct vmbus_offer_info *out) {
  memset(out, 0, sizeof(*out));
  out->child_relid = 12u;
  out->connection_id = 34u;
  return 0;
}

static int mock_bus_open_channel(struct vmbus_channel_runtime *channel) {
  channel->initialized = 1u;
  channel->opened = 1u;
  return 0;
}

static int mock_bus_establish_gpadl(struct vmbus_channel_runtime *channel,
                                    const void *buffer, uint32_t buffer_size,
                                    uint32_t gpadl_handle) {
  (void)channel;
  if (!buffer || (((uintptr_t)buffer) & 0xFFFu) != 0u) return -1;
  g_bus.rx_gpadl = gpadl_handle;
  g_bus.rx_gpadl_size = buffer_size;
  return 0;
}

static int mock_bus_send_inband(struct vmbus_channel_runtime *channel,
                                const void *payload, uint32_t payload_len,
                                uint16_t flags, uint64_t trans_id) {
  const uint8_t *p = (const uint8_t *)payload;
  uint8_t reply[NETVSP_WIRE_MSG_SIZE];
  (void)channel;
  (void)flags;
  if (!p || payload_len < NETVSP_WIRE_MSG_SIZE) return -1;

  uint32_t mtype = rd_le32(p + 0u);
  if (mtype == NETVSP_WIRE_MSG_INIT) {
    uint32_t ver = rd_le32(p + 4u);
    memset(reply, 0, sizeof(reply));
    wr_le32(reply + 0u, NETVSP_WIRE_MSG_INIT_COMPLETE);
    wr_le32(reply + 4u, ver);
    wr_le32(reply + 8u, 32u);
    /* Force step-down from 6.1 to 6.0 */
    wr_le32(reply + 12u, (ver == NETVSP_PROTO_V61) ? 2u : 1u);
    bus_push_comp(trans_id, reply, sizeof(reply));
    return 0;
  }
  if (mtype == NETVSP_WIRE_MSG2_SEND_NDIS_CONFIG) {
    g_bus.ndis_config_mtu = rd_le32(p + 4u);
    return 0;
  }
  if (mtype == NETVSP_WIRE_MSG1_SEND_NDIS_VERSION) {
    g_bus.ndis_ver_major = rd_le32(p + 4u);
    g_bus.ndis_ver_minor = rd_le32(p + 8u);
    return 0;
  }
  if (mtype == NETVSP_WIRE_MSG1_SEND_RECV_BUF) {
    memset(reply, 0, sizeof(reply));
    wr_le32(reply + 0u, NETVSP_WIRE_MSG1_SEND_RECV_BUF_COMPLETE);
    wr_le32(reply + 4u, NETVSP_WIRE_STATUS_SUCCESS);
    wr_le32(reply + 8u, 1u);
    wr_le32(reply + 16u, 2048u);
    wr_le32(reply + 20u, 48u);
    wr_le32(reply + 24u, NETVSC_VMBUS_RX_BUF_SIZE);
    bus_push_comp(trans_id, reply, sizeof(reply));
    return 0;
  }
  return -1;
}

static int mock_bus_send_prebuilt(struct vmbus_channel_runtime *channel,
                                  const void *packet, uint32_t packet_len) {
  const uint8_t *pkt = (const uint8_t *)packet;
  (void)channel;
  if (!pkt || packet_len < 16u) return -1;

  uint16_t ptype = rd_le16(pkt + 0u);
  uint64_t trans_id = rd_le64(pkt + 8u);
  if (ptype == 0x000Bu) {
    g_bus.comp_acks++;
    return 0;
  }
  if (ptype != 0x0009u || packet_len < 80u) return -1;

  uint32_t data_len = rd_le32(pkt + 24u);
  uint32_t byte_off = rd_le32(pkt + 28u);
  uint64_t pfn = rd_le64(pkt + 32u);
  const uint8_t *dma_ptr =
      (const uint8_t *)(uintptr_t)((pfn << 12) + (uint64_t)byte_off);
  uint32_t chan_type = rd_le32(pkt + 44u);
  uint32_t rtype = rd_le32(dma_ptr + 0u);

  if (g_bus.defer_tx_completions) {
    if (g_bus.deferred_count < 64u) {
      g_bus.deferred_trans_ids[g_bus.deferred_count++] = trans_id;
    }
  } else {
    uint8_t tx_done[NETVSP_WIRE_MSG_SIZE];
    (void)netvsp_wire_build_send_rndis_pkt_complete(
        tx_done, sizeof(tx_done), NETVSP_WIRE_STATUS_SUCCESS);
    bus_push_comp(trans_id, tx_done, sizeof(tx_done));
  }

  if (chan_type == NETVSP_WIRE_CHAN_DATA && rtype == RNDIS_MSG_PACKET) {
    const uint8_t *eth = NULL;
    size_t eth_len = 0u;
    if (rndis_parse_data_packet(dma_ptr, data_len, &eth, &eth_len, NULL) != 0) {
      return -2;
    }
    g_bus.data_tx_count++;
    g_bus.last_data_tx_frame_len = (uint32_t)eth_len;
    memcpy(g_bus.last_data_tx_frame, eth, eth_len);
    return 0;
  }

  if (rtype == RNDIS_MSG_KEEPALIVE_COMPLETE) {
    g_bus.keepalive_replies++;
    return 0;
  }

  uint8_t *rx_dma = netvsc_vmbus_rx_dma_buffer(NULL);
  uint32_t req_id = rd_le32(dma_ptr + 8u);
  if (rtype == RNDIS_MSG_INITIALIZE) {
    /* Interleave an unsolicited INDICATE + KEEPALIVE + INITIALIZE_COMPLETE */
    uint32_t offs[3] = {0u, 64u, 128u};
    uint32_t cnts[3] = {20u, 12u, 52u};
    memset(rx_dma, 0, 256u);
    wr_le32(rx_dma + 0u, RNDIS_MSG_INDICATE);
    wr_le32(rx_dma + 4u, 20u);
    wr_le32(rx_dma + 64u, RNDIS_MSG_KEEPALIVE);
    wr_le32(rx_dma + 68u, 12u);
    wr_le32(rx_dma + 72u, 0x77u);
    wr_le32(rx_dma + 128u, RNDIS_MSG_INITIALIZE_COMPLETE);
    wr_le32(rx_dma + 132u, 52u);
    wr_le32(rx_dma + 136u, req_id);
    wr_le32(rx_dma + 140u, RNDIS_STATUS_SUCCESS);
    wr_le32(rx_dma + 144u, 1u);
    wr_le32(rx_dma + 160u, 8u);
    wr_le32(rx_dma + 164u, 16384u);
    bus_push_xfer_ranges(0x9001ULL, 1u, offs, cnts, 3u);
    return 0;
  }
  if (rtype == RNDIS_MSG_QUERY) {
    uint32_t oid = rd_le32(dma_ptr + 12u);
    uint32_t off = 256u;
    uint32_t cnt = (oid == NETVSC_RNDIS_OID_802_3_CURRENT_ADDRESS) ? 30u : 28u;
    memset(rx_dma + off, 0, 64u);
    wr_le32(rx_dma + off + 0u, RNDIS_MSG_QUERY_COMPLETE);
    wr_le32(rx_dma + off + 4u, cnt);
    wr_le32(rx_dma + off + 8u, req_id);
    wr_le32(rx_dma + off + 12u, RNDIS_STATUS_SUCCESS);
    wr_le32(rx_dma + off + 16u, cnt - 24u);
    wr_le32(rx_dma + off + 20u, 16u);
    if (oid == NETVSC_RNDIS_OID_802_3_CURRENT_ADDRESS) {
      rx_dma[off + 24u] = 0x00u;
      rx_dma[off + 25u] = 0x15u;
      rx_dma[off + 26u] = 0x5Du;
      rx_dma[off + 27u] = 0xAAu;
      rx_dma[off + 28u] = 0xBBu;
      rx_dma[off + 29u] = 0xCCu;
    } else {
      wr_le32(rx_dma + off + 24u, 1500u);
    }
    bus_push_xfer_ranges(0x9002ULL, 1u, &off, &cnt, 1u);
    return 0;
  }
  if (rtype == RNDIS_MSG_SET) {
    uint32_t off = 384u;
    uint32_t cnt = 16u;
    memset(rx_dma + off, 0, 32u);
    wr_le32(rx_dma + off + 0u, RNDIS_MSG_SET_COMPLETE);
    wr_le32(rx_dma + off + 4u, 16u);
    wr_le32(rx_dma + off + 8u, req_id);
    wr_le32(rx_dma + off + 12u, RNDIS_STATUS_SUCCESS);
    bus_push_xfer_ranges(0x9003ULL, 1u, &off, &cnt, 1u);
    return 0;
  }
  return -1;
}

static int mock_bus_read_packet(struct vmbus_channel_runtime *channel,
                                void *buffer, uint32_t buffer_size,
                                uint32_t *out_packet_len) {
  (void)channel;
  if (g_bus.rx_count == 0u) return 0;
  struct mock_vmbus_pkt *slot = &g_bus.rx_ring[g_bus.rx_head];
  if (slot->len > buffer_size) return -3;
  memcpy(buffer, slot->bytes, slot->len);
  *out_packet_len = slot->len;
  g_bus.rx_head = (g_bus.rx_head + 1u) % MOCK_RING_MAX_PKTS;
  g_bus.rx_count--;
  return 1;
}

static void mock_bus_wait_us(uint64_t us) {
  (void)us;
  if (g_bus.defer_tx_completions && g_bus.deferred_count > 0u) {
    uint8_t tx_done[NETVSP_WIRE_MSG_SIZE];
    (void)netvsp_wire_build_send_rndis_pkt_complete(
        tx_done, sizeof(tx_done), NETVSP_WIRE_STATUS_SUCCESS);
    for (uint32_t i = 0; i < g_bus.deferred_count; ++i) {
      bus_push_comp(g_bus.deferred_trans_ids[i], tx_done, sizeof(tx_done));
    }
    g_bus.deferred_count = 0u;
  }
}

int run_netvsc_datapath_tests(void) {
  int fails = 0;
  struct netvsc_vmbus_transport_ops tops = {
      mock_bus_query_offer,     mock_bus_open_channel,
      mock_bus_establish_gpadl, mock_bus_send_inband,
      mock_bus_send_prebuilt,   mock_bus_read_packet,
      mock_bus_wait_us,
  };
  struct netvsc_backend_ops bops;
  struct netvsc_backend_state bstate;

  /* 1. RNDIS Indicate tolerance in control state machine */
  {
    struct netvsc_control_state cstate;
    uint8_t req[64];
    uint8_t indicate[20] = {0};
    netvsc_control_init(&cstate);
    (void)netvsc_control_build_next_request(&cstate, req, sizeof(req));
    wr_le32(indicate + 0u, RNDIS_MSG_INDICATE);
    wr_le32(indicate + 4u, 20u);
    if (netvsc_control_handle_response(&cstate, indicate, sizeof(indicate)) !=
            0 ||
        cstate.phase != NETVSC_CONTROL_WAIT_INITIALIZE) {
      printf("[netvsc_datapath] RNDIS_MSG_INDICATE poisoned control state\n");
      fails++;
    }
  }

  /* 2. Full VMBus NVSP + GPADL + RNDIS bring-up */
  memset(&g_bus, 0, sizeof(g_bus));
  netvsc_vmbus_reset_state();
  netvsc_vmbus_set_transport_ops(&tops);
  netvsc_vmbus_wire_ops_init(&bops);
  netvsc_backend_init(&bstate);

  for (int step = 0; step < 20 && !netvsc_backend_is_ready(&bstate); ++step) {
    if (netvsc_backend_step(&bstate, &bops) < 0) {
      printf("[netvsc_datapath] backend step failed at %d\n", step);
      fails++;
      break;
    }
  }

  if (!netvsc_backend_is_ready(&bstate) || g_bus.ndis_config_mtu != 1514u ||
      g_bus.ndis_ver_major != 6u || g_bus.ndis_ver_minor != 30u ||
      g_bus.rx_gpadl == 0u || g_bus.rx_gpadl_size != NETVSC_VMBUS_RX_BUF_SIZE ||
      g_bus.keepalive_replies != 1u || g_bus.comp_acks != 4u ||
      bstate.session.control.mac[2] != 0x5Du) {
    printf("[netvsc_datapath] NVSP/RNDIS wire bring-up invariants failed\n");
    fails++;
  }

  /* 3. TX/RX Ethernet datapath */
  if (netvsc_vmbus_data_path_ready() != 0) {
    printf("[netvsc_datapath] datapath reported ready before activation\n");
    fails++;
  }
  netvsc_vmbus_set_datapath_active(1);
  if (netvsc_vmbus_data_path_ready() != 1) {
    printf("[netvsc_datapath] datapath did not activate\n");
    fails++;
  }

  /* Short 42-byte ARP frame must be padded to 60B on wire */
  {
    uint8_t arp[42];
    for (size_t i = 0; i < sizeof(arp); ++i) arp[i] = (uint8_t)(0x10u + i);
    if (netvsc_vmbus_send_frame(arp, sizeof(arp)) != 0 ||
        g_bus.data_tx_count != 1u || g_bus.last_data_tx_frame_len != 60u ||
        memcmp(g_bus.last_data_tx_frame, arp, sizeof(arp)) != 0 ||
        g_bus.last_data_tx_frame[59] != 0u) {
      printf("[netvsc_datapath] short frame 60B padding failed\n");
      fails++;
    }
  }

  /* Burst 40 frames (> 32 TX DMA slots) with deferred completions */
  g_bus.defer_tx_completions = 1;
  {
    uint8_t tcp[120];
    memset(tcp, 0xAB, sizeof(tcp));
    for (int i = 0; i < 40; ++i) {
      if (netvsc_vmbus_send_frame(tcp, sizeof(tcp)) != 0) {
        printf("[netvsc_datapath] TX burst slot reclamation failed at %d\n", i);
        fails++;
        break;
      }
    }
  }
  g_bus.defer_tx_completions = 0;

  /* Coalesced 2-packet RNDIS range + second range in one XFER_PAGES packet */
  {
    uint8_t *rx_dma = netvsc_vmbus_rx_dma_buffer(NULL);
    uint8_t f1[60], f2[74], f3[90], out[1600];
    uint16_t out_len = 0u;
    memset(f1, 0x11, sizeof(f1));
    memset(f2, 0x22, sizeof(f2));
    memset(f3, 0x33, sizeof(f3));

    size_t n1 = rndis_build_data_packet(rx_dma + 1024u, 512u, f1, sizeof(f1));
    size_t n2 =
        rndis_build_data_packet(rx_dma + 1024u + n1, 512u, f2, sizeof(f2));
    size_t n3 = rndis_build_data_packet(rx_dma + 2048u, 512u, f3, sizeof(f3));
    uint32_t offs[2] = {1024u, 2048u};
    uint32_t cnts[2] = {(uint32_t)(n1 + n2), (uint32_t)n3};
    uint32_t prev_acks = g_bus.comp_acks;

    bus_push_xfer_ranges(0x9999ULL, 1u, offs, cnts, 2u);
    if (netvsc_vmbus_poll_frame(out, sizeof(out), &out_len) != 1 ||
        out_len != sizeof(f1) || memcmp(out, f1, sizeof(f1)) != 0 ||
        netvsc_vmbus_poll_frame(out, sizeof(out), &out_len) != 1 ||
        out_len != sizeof(f2) || memcmp(out, f2, sizeof(f2)) != 0 ||
        netvsc_vmbus_poll_frame(out, sizeof(out), &out_len) != 1 ||
        out_len != sizeof(f3) || memcmp(out, f3, sizeof(f3)) != 0 ||
        g_bus.comp_acks != prev_acks + 1u) {
      printf("[netvsc_datapath] multi-range / coalesced RX demux failed\n");
      fails++;
    }
    /* Buffer-too-small guard */
    bus_push_xfer_ranges(0x999AULL, 0u, offs + 1, cnts + 1, 1u);
    if (netvsc_vmbus_poll_frame(out, 16u, &out_len) != -2) {
      printf("[netvsc_datapath] poll_frame buffer-too-small check failed\n");
      fails++;
    }
  }

  /* 4. WinNAT / Default Switch RNDIS PPI checksum repair + VLAN 0 strip */
  {
    uint8_t rndis_buf[192];
    uint8_t vlan_tcp[58];
    uint8_t norm[128];
    size_t norm_len = 0u;
    size_t consumed = 0u;
    uint32_t csum_flags = RNDIS_RX_CSUM_IP_SUCCEEDED |
                          RNDIS_RX_CSUM_IP_VALUE_INVALID |
                          RNDIS_RX_CSUM_TCP_SUCCEEDED |
                          RNDIS_RX_CSUM_TCP_VALUE_INVALID;

    memset(vlan_tcp, 0, sizeof(vlan_tcp));
    /* Ethernet + 802.1p priority tag (VLAN ID 0 -> inner IPv4 0x0800) */
    vlan_tcp[12] = 0x81u;
    vlan_tcp[13] = 0x00u;
    vlan_tcp[14] = 0x60u; /* prio 3, VLAN 0 */
    vlan_tcp[15] = 0x00u;
    vlan_tcp[16] = 0x08u;
    vlan_tcp[17] = 0x00u;
    /* IPv4 header at offset 18 (20B) + TCP header at offset 38 (20B) */
    vlan_tcp[18] = 0x45u;
    vlan_tcp[21] = 40u; /* total len 40 */
    vlan_tcp[26] = 64u; /* TTL */
    vlan_tcp[27] = 6u;  /* TCP */
    vlan_tcp[28] = 0xDEu;
    vlan_tcp[29] = 0xADu; /* unfinalized IPv4 checksum */
    vlan_tcp[30] = 172u;
    vlan_tcp[31] = 24u;
    vlan_tcp[32] = 80u;
    vlan_tcp[33] = 1u;
    vlan_tcp[34] = 172u;
    vlan_tcp[35] = 24u;
    vlan_tcp[36] = 80u;
    vlan_tcp[37] = 42u;
    vlan_tcp[38] = 0x01u;
    vlan_tcp[39] = 0xBBu; /* sport 443 */
    vlan_tcp[40] = 0xC0u;
    vlan_tcp[41] = 0x01u; /* dport 49153 */
    vlan_tcp[50] = 0x50u; /* data offset 5 words */
    vlan_tcp[51] = 0x12u; /* SYN|ACK */
    vlan_tcp[54] = 0xBEu;
    vlan_tcp[55] = 0xEFu; /* unfinalized pseudo-header checksum */

    /* Build RNDIS_MSG_PACKET with 16-byte PPI block before payload */
    memset(rndis_buf, 0, sizeof(rndis_buf));
    wr_le32(rndis_buf + 0u, RNDIS_MSG_PACKET);
    wr_le32(rndis_buf + 4u, 60u + (uint32_t)sizeof(vlan_tcp));
    wr_le32(rndis_buf + 8u, 52u); /* data_offset -> byte 60 */
    wr_le32(rndis_buf + 12u, (uint32_t)sizeof(vlan_tcp));
    wr_le32(rndis_buf + 28u, 36u); /* per_pkt_info_offset -> byte 44 */
    wr_le32(rndis_buf + 32u, 16u); /* per_pkt_info_len */
    wr_le32(rndis_buf + 44u, 16u); /* ppi.size */
    wr_le32(rndis_buf + 48u, RNDIS_PPI_TCPIP_CHKSUM);
    wr_le32(rndis_buf + 52u, 12u); /* ppi.ppi_offset */
    wr_le32(rndis_buf + 56u, csum_flags);
    memcpy(rndis_buf + 60u, vlan_tcp, sizeof(vlan_tcp));

    if (rndis_extract_normalized_frame(rndis_buf, 60u + sizeof(vlan_tcp), norm,
                                       sizeof(norm), &norm_len,
                                       &consumed) != 0 ||
        norm_len != 54u || norm[12] != 0x08u || norm[13] != 0x00u) {
      printf("[netvsc_datapath] RNDIS VLAN0/PPI normalize failed\n");
      fails++;
    } else {
      uint32_t ip_sum = 0u;
      uint32_t tcp_sum = 0u;
      for (size_t i = 0; i < 20u; i += 2u) {
        ip_sum += ((uint32_t)norm[14u + i] << 8) | norm[15u + i];
      }
      while (ip_sum >> 16) ip_sum = (ip_sum & 0xFFFFu) + (ip_sum >> 16);

      for (size_t i = 0; i < 8u; i += 2u) {
        tcp_sum += ((uint32_t)norm[26u + i] << 8) | norm[27u + i];
      }
      tcp_sum += 6u + 20u;
      for (size_t i = 0; i < 20u; i += 2u) {
        tcp_sum += ((uint32_t)norm[34u + i] << 8) | norm[35u + i];
      }
      while (tcp_sum >> 16) tcp_sum = (tcp_sum & 0xFFFFu) + (tcp_sum >> 16);

      if (ip_sum != 0xFFFFu || tcp_sum != 0xFFFFu) {
        printf("[netvsc_datapath] repaired IPv4/TCP checksum invalid\n");
        fails++;
      }
    }
  }

  /* 5. 64-frame RX burst (> old 32-frame cap) without dropping frames */
  {
    uint8_t *rx_dma = netvsc_vmbus_rx_dma_buffer(NULL);
    uint8_t frame[60];
    uint8_t out[1600];
    uint16_t out_len = 0u;
    size_t cur_off = 4096u;
    uint32_t base_off = 4096u;

    for (uint32_t i = 0; i < 64u; ++i) {
      memset(frame, 0, sizeof(frame));
      frame[0] = (uint8_t)i;
      frame[59] = (uint8_t)(i ^ 0x5Au);
      cur_off += rndis_build_data_packet(rx_dma + cur_off, 256u, frame,
                                         sizeof(frame));
    }
    {
      uint32_t cnt = (uint32_t)(cur_off - base_off);
      bus_push_xfer_ranges(0xA000ULL, 1u, &base_off, &cnt, 1u);
    }
    for (uint32_t i = 0; i < 64u; ++i) {
      if (netvsc_vmbus_poll_frame(out, sizeof(out), &out_len) != 1 ||
          out_len != 60u || out[0] != (uint8_t)i ||
          out[59] != (uint8_t)(i ^ 0x5Au)) {
        printf("[netvsc_datapath] 64-frame RX burst dropped at %u\n", i);
        fails++;
        break;
      }
    }
  }

  netvsc_vmbus_set_transport_ops(NULL);
  netvsc_vmbus_reset_state();

  if (fails == 0) {
    printf("[tests] netvsc_datapath OK\n");
  }
  return fails;
}

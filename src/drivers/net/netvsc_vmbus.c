#include "drivers/net/netvsc_vmbus.h"

#include "arch/x86_64/timebase.h"
#include "drivers/hyperv/hyperv.h"
#include "drivers/net/netvsp.h"
#include "drivers/net/rndis.h"
#include "kernel/log/klog.h"

#ifndef UNIT_TEST
extern void *kmalloc_aligned(uint64_t size, uint64_t alignment);
#endif

#define NVSC_PKT_DATA_INBAND 0x0006u
#define NVSC_PKT_DATA_USING_XFER_PAGES 0x0007u
#define NVSC_PKT_DATA_USING_GPA_DIRECT 0x0009u
#define NVSC_PKT_COMP 0x000Bu
#define NVSC_PKT_FLAG_COMPLETION_REQUESTED 0x0001u

#define NVSC_RX_GPADL_BASE 0x000E4000u
#define NVSC_RX_GPADL_LIMIT 0x000E5000u
#define NVSC_ETH_MIN_FRAME_LEN 60u
#define NVSC_RAW_PKT_BUF_SIZE 8192u

struct nvsc_rx_frame {
  uint16_t len;
  uint8_t data[NETVSC_VMBUS_MAX_FRAME_SIZE];
};

struct nvsc_tx_slot {
  uint8_t in_use;
  uint64_t trans_id;
};

struct nvsc_vmbus_engine {
  struct vmbus_channel_runtime *channel;
  uint8_t nvsp_ready;
  uint8_t datapath_active;
  uint32_t negotiated_nvsp_ver;
  uint32_t rx_gpadl_handle;
  uint64_t next_trans_id;

  uint8_t has_nvsp_reply;
  uint32_t nvsp_reply_len;
  uint8_t nvsp_reply[64];

  uint8_t has_ctrl_resp;
  uint32_t ctrl_resp_len;
  uint8_t ctrl_resp[256];

  uint32_t tx_cursor;
  struct nvsc_tx_slot tx_slots[NETVSC_VMBUS_TX_SLOT_COUNT];

  uint32_t rx_head;
  uint32_t rx_tail;
  uint32_t rx_count;
};

static struct nvsc_vmbus_engine g_nvsc;
static uint32_t g_next_rx_gpadl = NVSC_RX_GPADL_BASE;
static struct netvsc_vmbus_transport_ops g_custom_ops;
static int g_has_custom_ops = 0;
static uint8_t g_raw_pkt_buf[NVSC_RAW_PKT_BUF_SIZE];
static uint32_t g_rx_dma_size = 0u;

#ifndef UNIT_TEST
static uint8_t *g_rx_dma_buf = NULL;
static uint8_t *g_tx_dma_pool = NULL;
static struct nvsc_rx_frame *g_rx_queue = NULL;
#else
static uint8_t g_unit_rx_dma[NETVSC_VMBUS_RX_BUF_SIZE]
    __attribute__((aligned(4096)));
static uint8_t g_unit_tx_dma[NETVSC_VMBUS_TX_SLOT_COUNT *
                             NETVSC_VMBUS_TX_SLOT_SIZE]
    __attribute__((aligned(4096)));
static struct nvsc_rx_frame g_unit_rx_queue[NETVSC_VMBUS_RX_QUEUE_CAP];
#endif

static void nvsc_zero(void *dst, size_t len) {
  uint8_t *b = (uint8_t *)dst;
  if (b) for (size_t i = 0; i < len; ++i) b[i] = 0u;
}

static void nvsc_copy(void *dst, const void *src, size_t len) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  if (d && s) for (size_t i = 0; i < len; ++i) d[i] = s[i];
}

static uint16_t nvsc_get_le16(const uint8_t *p) {
  return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t nvsc_get_le32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t nvsc_get_le64(const uint8_t *p) {
  uint64_t v = 0u;
  for (uint32_t i = 0; i < 8u; ++i) v |= ((uint64_t)p[i]) << (i * 8u);
  return v;
}

static void nvsc_put_le16(uint8_t *p, uint16_t v) {
  p[0] = (uint8_t)(v & 0xFFu);
  p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void nvsc_put_le32(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)(v & 0xFFu);
  p[1] = (uint8_t)((v >> 8) & 0xFFu);
  p[2] = (uint8_t)((v >> 16) & 0xFFu);
  p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void nvsc_put_le64(uint8_t *p, uint64_t v) {
  for (uint32_t i = 0; i < 8u; ++i) p[i] = (uint8_t)((v >> (i * 8u)) & 0xFFu);
}

static const struct hv_guid k_hyperv_nic_guid = {
    .data1 = HV_NIC_GUID_DATA1, .data2 = HV_NIC_GUID_DATA2,
    .data3 = HV_NIC_GUID_DATA3,
    .data4 = {HV_NIC_GUID_DATA4_0, HV_NIC_GUID_DATA4_1, HV_NIC_GUID_DATA4_2,
              HV_NIC_GUID_DATA4_3, HV_NIC_GUID_DATA4_4, HV_NIC_GUID_DATA4_5,
              HV_NIC_GUID_DATA4_6, HV_NIC_GUID_DATA4_7}};

#ifndef UNIT_TEST
static int default_query_offer(struct vmbus_offer_info *out) {
  if (vmbus_query_cached_offer(&k_hyperv_nic_guid, out) == 0) return 0;
  return vmbus_runtime_connected()
             ? vmbus_refresh_connected_offer(&k_hyperv_nic_guid, out)
             : -1;
}

static void default_wait_us(uint64_t us) { x64_timebase_wait_us(us); }

static const struct netvsc_vmbus_transport_ops k_default_transport_ops = {
    default_query_offer,
    vmbus_channel_runtime_open,
    vmbus_channel_runtime_establish_gpadl_buffer,
    vmbus_channel_runtime_send_inband_flags,
    vmbus_channel_runtime_send_prebuilt,
    vmbus_channel_runtime_read,
    default_wait_us,
};
#else
static const struct netvsc_vmbus_transport_ops k_default_transport_ops = {0};
#endif

static const struct netvsc_vmbus_transport_ops *nvsc_ops(void) {
  return g_has_custom_ops ? &g_custom_ops : &k_default_transport_ops;
}

static uint8_t *nvsc_ensure_rx_dma(void) {
#ifndef UNIT_TEST
  if (!g_rx_dma_buf) {
    static const uint32_t k_sizes[] = {NETVSC_VMBUS_RX_BUF_SIZE, 256u * 1024u,
                                       96u * 1024u};
    for (size_t i = 0; i < (sizeof(k_sizes) / sizeof(k_sizes[0])); ++i) {
      g_rx_dma_buf = (uint8_t *)kmalloc_aligned(k_sizes[i], 4096u);
      if (g_rx_dma_buf) {
        g_rx_dma_size = k_sizes[i];
        nvsc_zero(g_rx_dma_buf, g_rx_dma_size);
        break;
      }
    }
  }
  return g_rx_dma_buf;
#else
  g_rx_dma_size = NETVSC_VMBUS_RX_BUF_SIZE;
  return g_unit_rx_dma;
#endif
}

static struct nvsc_rx_frame *nvsc_ensure_rx_queue(void) {
#ifndef UNIT_TEST
  if (!g_rx_queue) {
    uint64_t total =
        (uint64_t)NETVSC_VMBUS_RX_QUEUE_CAP * sizeof(struct nvsc_rx_frame);
    g_rx_queue = (struct nvsc_rx_frame *)kmalloc_aligned(total, 64u);
    if (g_rx_queue) nvsc_zero(g_rx_queue, (size_t)total);
  }
  return g_rx_queue;
#else
  return g_unit_rx_queue;
#endif
}

static uint8_t *nvsc_ensure_tx_pool(void) {
#ifndef UNIT_TEST
  if (!g_tx_dma_pool) {
    uint32_t total = NETVSC_VMBUS_TX_SLOT_COUNT * NETVSC_VMBUS_TX_SLOT_SIZE;
    g_tx_dma_pool = (uint8_t *)kmalloc_aligned(total, 4096u);
    if (g_tx_dma_pool) nvsc_zero(g_tx_dma_pool, total);
  }
  return g_tx_dma_pool;
#else
  return g_unit_tx_dma;
#endif
}

uint8_t *netvsc_vmbus_rx_dma_buffer(uint32_t *out_size) {
  uint8_t *buf = nvsc_ensure_rx_dma();
  if (out_size) *out_size = g_rx_dma_size;
  return buf;
}

void netvsc_vmbus_set_transport_ops(
    const struct netvsc_vmbus_transport_ops *ops) {
  if (!ops) {
    nvsc_zero(&g_custom_ops, sizeof(g_custom_ops));
    g_has_custom_ops = 0;
    return;
  }
  g_custom_ops = *ops;
  g_has_custom_ops = 1;
}

void netvsc_vmbus_reset_state(void) {
  nvsc_zero(&g_nvsc, sizeof(g_nvsc));
  g_nvsc.next_trans_id = 0x4E56534300000001ULL;
}

static size_t nvsc_build_gpa_direct_1pfn(uint8_t *out, size_t cap,
                                         uint64_t data_gpa, uint32_t data_len,
                                         const uint8_t *payload,
                                         uint32_t payload_len,
                                         uint64_t trans_id) {
  uint32_t byte_offset = (uint32_t)(data_gpa & 0xFFFu);
  uint32_t header_len = 40u;
  uint32_t raw_len = header_len + payload_len;
  uint32_t aligned_len = (raw_len + 7u) & ~7u;

  if (!out || !payload || data_len == 0u ||
      (byte_offset + data_len) > 4096u || cap < aligned_len) {
    return 0u;
  }
  nvsc_zero(out, aligned_len);
  nvsc_put_le16(out + 0u, NVSC_PKT_DATA_USING_GPA_DIRECT);
  nvsc_put_le16(out + 2u, (uint16_t)(header_len >> 3));
  nvsc_put_le16(out + 4u, (uint16_t)(aligned_len >> 3));
  nvsc_put_le16(out + 6u, NVSC_PKT_FLAG_COMPLETION_REQUESTED);
  nvsc_put_le64(out + 8u, trans_id);
  nvsc_put_le32(out + 16u, 0u);
  nvsc_put_le32(out + 20u, 1u);
  nvsc_put_le32(out + 24u, data_len);
  nvsc_put_le32(out + 28u, byte_offset);
  nvsc_put_le64(out + 32u, data_gpa >> 12);
  nvsc_copy(out + header_len, payload, payload_len);
  return aligned_len;
}

static size_t nvsc_build_rx_comp_packet(uint8_t *out, size_t cap,
                                        uint64_t host_trans_id) {
  uint8_t nvsp_comp[NETVSP_WIRE_MSG_SIZE];
  uint32_t pkt_len = 16u + NETVSP_WIRE_MSG_SIZE;

  if (!out || cap < pkt_len) {
    return 0u;
  }
  if (netvsp_wire_build_send_rndis_pkt_complete(
          nvsp_comp, sizeof(nvsp_comp), NETVSP_WIRE_STATUS_SUCCESS) == 0u) {
    return 0u;
  }
  nvsc_zero(out, pkt_len);
  nvsc_put_le16(out + 0u, NVSC_PKT_COMP);
  nvsc_put_le16(out + 2u, 2u);
  nvsc_put_le16(out + 4u, (uint16_t)(pkt_len >> 3));
  nvsc_put_le16(out + 6u, 0u);
  nvsc_put_le64(out + 8u, host_trans_id);
  nvsc_copy(out + 16u, nvsp_comp, NETVSP_WIRE_MSG_SIZE);
  return pkt_len;
}

static void nvsc_reclaim_tx_slot(uint64_t trans_id) {
  if (trans_id == 0u) return;
  for (uint32_t i = 0; i < NETVSC_VMBUS_TX_SLOT_COUNT; ++i) {
    if (g_nvsc.tx_slots[i].in_use && g_nvsc.tx_slots[i].trans_id == trans_id) {
      g_nvsc.tx_slots[i].in_use = 0u;
      g_nvsc.tx_slots[i].trans_id = 0u;
      return;
    }
  }
}

static int nvsc_send_rndis_via_gpa(struct vmbus_channel_runtime *channel,
                                   uint32_t nvsp_channel_type,
                                   const uint8_t *rndis_msg,
                                   uint32_t rndis_len);

static void nvsc_demux_rndis_range(struct vmbus_channel_runtime *channel,
                                   const uint8_t *buf, uint32_t byte_count) {
  struct nvsc_rx_frame *rx_q = nvsc_ensure_rx_queue();
  size_t rem = byte_count;
  const uint8_t *cur = buf;

  while (rem >= 8u) {
    uint32_t rtype = nvsc_get_le32(cur + 0u);
    uint32_t rlen = nvsc_get_le32(cur + 4u);

    if (rlen < 8u || rlen > rem) {
      break;
    }
    if (rtype == RNDIS_MSG_PACKET) {
      uint8_t scratch[NETVSC_VMBUS_MAX_FRAME_SIZE];
      uint8_t *dst = scratch;
      size_t eth_len = 0u;
      size_t consumed = 0u;
      int queue_ok = (rx_q && g_nvsc.rx_count < NETVSC_VMBUS_RX_QUEUE_CAP);
      if (queue_ok) {
        dst = rx_q[g_nvsc.rx_tail].data;
      }
      if (rndis_extract_normalized_frame(
              cur, rem, dst, NETVSC_VMBUS_MAX_FRAME_SIZE, &eth_len,
              &consumed) == 0 &&
          consumed >= 44u && consumed <= rem) {
        if (queue_ok && eth_len > 0u) {
          rx_q[g_nvsc.rx_tail].len = (uint16_t)eth_len;
          g_nvsc.rx_tail = (g_nvsc.rx_tail + 1u) % NETVSC_VMBUS_RX_QUEUE_CAP;
          g_nvsc.rx_count += 1u;
        }
        cur += consumed;
        rem -= consumed;
        continue;
      }
      break;
    }
    if (rtype == RNDIS_MSG_INITIALIZE_COMPLETE ||
        rtype == RNDIS_MSG_QUERY_COMPLETE || rtype == RNDIS_MSG_SET_COMPLETE) {
      size_t copy_len = rlen;
      if (copy_len <= sizeof(g_nvsc.ctrl_resp)) {
        nvsc_copy(g_nvsc.ctrl_resp, cur, copy_len);
        g_nvsc.ctrl_resp_len = (uint32_t)copy_len;
        g_nvsc.has_ctrl_resp = 1u;
      }
    } else if (rtype == RNDIS_MSG_KEEPALIVE && rlen >= 12u) {
      uint8_t ka_reply[16];
      uint32_t req_id = nvsc_get_le32(cur + 8u);
      size_t ka_len = rndis_build_keepalive_complete(
          ka_reply, sizeof(ka_reply), req_id, RNDIS_STATUS_SUCCESS);
      if (ka_len != 0u) {
        (void)nvsc_send_rndis_via_gpa(channel, NETVSP_WIRE_CHAN_CONTROL,
                                      ka_reply, (uint32_t)ka_len);
      }
    }
    cur += rlen;
    rem -= rlen;
  }
}

static int nvsc_pump_channel(struct vmbus_channel_runtime *channel,
                             uint32_t budget) {
  const struct netvsc_vmbus_transport_ops *ops = nvsc_ops();
  uint8_t *rx_dma = nvsc_ensure_rx_dma();
  int processed = 0;

  if (!channel || !ops || !ops->read_packet) {
    return -1;
  }

  for (uint32_t step = 0; step < budget; ++step) {
    uint32_t raw_len = 0u;
    uint16_t pkt_type = 0u;
    uint16_t offset8 = 0u;
    uint16_t flags = 0u;
    uint64_t trans_id = 0u;
    uint32_t payload_offset = 0u;
    int rc = 0;

    if (g_nvsc.datapath_active &&
        g_nvsc.rx_count >= (NETVSC_VMBUS_RX_QUEUE_CAP - 64u)) {
      break;
    }

    rc = ops->read_packet(channel, g_raw_pkt_buf,
                          (uint32_t)sizeof(g_raw_pkt_buf), &raw_len);
    if (rc < 0) {
      return rc;
    }
    if (rc == 0) {
      break;
    }
    if (raw_len < 16u) {
      continue;
    }

    processed += 1;
    pkt_type = nvsc_get_le16(g_raw_pkt_buf + 0u);
    offset8 = nvsc_get_le16(g_raw_pkt_buf + 2u);
    flags = nvsc_get_le16(g_raw_pkt_buf + 6u);
    trans_id = nvsc_get_le64(g_raw_pkt_buf + 8u);
    payload_offset = (uint32_t)offset8 << 3;
    if (payload_offset < 16u || payload_offset > raw_len) {
      payload_offset = 16u;
    }

    if (pkt_type == NVSC_PKT_COMP) {
      nvsc_reclaim_tx_slot(trans_id);
      if (raw_len >= payload_offset + 4u) {
        uint32_t mtype = nvsc_get_le32(g_raw_pkt_buf + payload_offset);
        if (mtype == NETVSP_WIRE_MSG_INIT_COMPLETE ||
            mtype == NETVSP_WIRE_MSG1_SEND_RECV_BUF_COMPLETE) {
          uint32_t clen = raw_len - payload_offset;
          if (clen > sizeof(g_nvsc.nvsp_reply)) {
            clen = (uint32_t)sizeof(g_nvsc.nvsp_reply);
          }
          nvsc_copy(g_nvsc.nvsp_reply, g_raw_pkt_buf + payload_offset, clen);
          g_nvsc.nvsp_reply_len = clen;
          g_nvsc.has_nvsp_reply = 1u;
        }
      }
      continue;
    }

    if (pkt_type == NVSC_PKT_DATA_INBAND) {
      if (raw_len >= payload_offset + 4u) {
        uint32_t mtype = nvsc_get_le32(g_raw_pkt_buf + payload_offset);
        uint32_t clen = raw_len - payload_offset;
        if (mtype == NETVSP_WIRE_MSG_INIT_COMPLETE ||
            mtype == NETVSP_WIRE_MSG1_SEND_RECV_BUF_COMPLETE) {
          if (clen > sizeof(g_nvsc.nvsp_reply)) {
            clen = (uint32_t)sizeof(g_nvsc.nvsp_reply);
          }
          nvsc_copy(g_nvsc.nvsp_reply, g_raw_pkt_buf + payload_offset, clen);
          g_nvsc.nvsp_reply_len = clen;
          g_nvsc.has_nvsp_reply = 1u;
        } else if (mtype == NETVSP_WIRE_MSG1_SEND_RNDIS_PKT &&
                   clen > NETVSP_WIRE_MSG_SIZE) {
          nvsc_demux_rndis_range(
              channel, g_raw_pkt_buf + payload_offset + NETVSP_WIRE_MSG_SIZE,
              clen - NETVSP_WIRE_MSG_SIZE);
        }
      }
      if ((flags & NVSC_PKT_FLAG_COMPLETION_REQUESTED) != 0u &&
          ops->send_prebuilt) {
        uint8_t comp_pkt[64];
        size_t comp_len =
            nvsc_build_rx_comp_packet(comp_pkt, sizeof(comp_pkt), trans_id);
        if (comp_len != 0u) {
          (void)ops->send_prebuilt(channel, comp_pkt, (uint32_t)comp_len);
        }
      }
      continue;
    }

    if (pkt_type == NVSC_PKT_DATA_USING_XFER_PAGES && rx_dma &&
        raw_len >= 24u) {
      uint16_t pageset_id = nvsc_get_le16(g_raw_pkt_buf + 16u);
      uint32_t range_cnt = nvsc_get_le32(g_raw_pkt_buf + 20u);
      int valid_nvsp = 1;

      if (raw_len >= payload_offset + 4u) {
        uint32_t mtype = nvsc_get_le32(g_raw_pkt_buf + payload_offset);
        if (mtype != NETVSP_WIRE_MSG1_SEND_RNDIS_PKT) {
          valid_nvsp = 0;
        }
      }
      if (valid_nvsp && pageset_id == NETVSP_WIRE_RECV_BUF_ID &&
          payload_offset >= 24u &&
          range_cnt <= ((payload_offset - 24u) / 8u)) {
        for (uint32_t i = 0; i < range_cnt; ++i) {
          const uint8_t *rp = g_raw_pkt_buf + 24u + (i * 8u);
          uint32_t byte_count = nvsc_get_le32(rp + 0u);
          uint32_t byte_offset = nvsc_get_le32(rp + 4u);
          if (byte_count >= 8u && byte_offset < g_rx_dma_size &&
              byte_count <= (g_rx_dma_size - byte_offset)) {
            nvsc_demux_rndis_range(channel, rx_dma + byte_offset, byte_count);
          }
        }
      }
      if ((flags & NVSC_PKT_FLAG_COMPLETION_REQUESTED) != 0u &&
          ops->send_prebuilt) {
        uint8_t comp_pkt[64];
        size_t comp_len =
            nvsc_build_rx_comp_packet(comp_pkt, sizeof(comp_pkt), trans_id);
        if (comp_len != 0u) {
          (void)ops->send_prebuilt(channel, comp_pkt, (uint32_t)comp_len);
        }
      }
    }
  }
  return processed;
}

static int nvsc_wait_nvsp_reply(struct vmbus_channel_runtime *channel,
                                uint32_t expected_msg_type) {
  const struct netvsc_vmbus_transport_ops *ops = nvsc_ops();
  for (uint32_t wait = 0; wait < 20000u; ++wait) {
    (void)nvsc_pump_channel(channel, 8u);
    if (g_nvsc.has_nvsp_reply && g_nvsc.nvsp_reply_len >= 4u &&
        nvsc_get_le32(g_nvsc.nvsp_reply) == expected_msg_type) {
      return 0;
    }
    if (ops && ops->wait_us) {
      ops->wait_us(100ULL);
    }
  }
  return -1;
}

static int nvsc_alloc_tx_slot(struct vmbus_channel_runtime *channel,
                              uint32_t *out_idx) {
  const struct netvsc_vmbus_transport_ops *ops = nvsc_ops();
  if (!out_idx) return -1;

  for (uint32_t retry = 0; retry < 128u; ++retry) {
    for (uint32_t n = 0; n < NETVSC_VMBUS_TX_SLOT_COUNT; ++n) {
      uint32_t idx =
          (g_nvsc.tx_cursor + n) % NETVSC_VMBUS_TX_SLOT_COUNT;
      if (!g_nvsc.tx_slots[idx].in_use) {
        g_nvsc.tx_cursor = (idx + 1u) % NETVSC_VMBUS_TX_SLOT_COUNT;
        *out_idx = idx;
        return 0;
      }
    }
    (void)nvsc_pump_channel(channel, 16u);
    if (retry > 0u && ops && ops->wait_us) {
      ops->wait_us(50ULL);
    }
  }
  return -1;
}

static int nvsc_send_rndis_via_gpa(struct vmbus_channel_runtime *channel,
                                   uint32_t nvsp_channel_type,
                                   const uint8_t *rndis_msg,
                                   uint32_t rndis_len) {
  const struct netvsc_vmbus_transport_ops *ops = nvsc_ops();
  uint8_t *tx_pool = nvsc_ensure_tx_pool();
  uint8_t nvsp_pkt[NETVSP_WIRE_MSG_SIZE];
  uint8_t vmbus_pkt[96];
  uint32_t slot_idx = 0u;
  uint8_t *slot_ptr = NULL;
  uint64_t trans_id = 0u;
  size_t pkt_len = 0u;

  if (!channel || !ops || !ops->send_prebuilt || !tx_pool || !rndis_msg ||
      rndis_len == 0u || rndis_len > NETVSC_VMBUS_TX_SLOT_SIZE) {
    return -1;
  }
  if (nvsc_alloc_tx_slot(channel, &slot_idx) != 0) {
    return -2;
  }
  if (netvsp_wire_build_send_rndis_pkt(nvsp_pkt, sizeof(nvsp_pkt),
                                       nvsp_channel_type,
                                       NETVSP_WIRE_INVALID_SECTION_INDEX,
                                       0u) == 0u) {
    return -3;
  }

  slot_ptr = tx_pool + ((size_t)slot_idx * NETVSC_VMBUS_TX_SLOT_SIZE);
  nvsc_copy(slot_ptr, rndis_msg, rndis_len);
  trans_id = g_nvsc.next_trans_id++;
  if (trans_id == 0u) {
    trans_id = g_nvsc.next_trans_id++;
  }

  pkt_len = nvsc_build_gpa_direct_1pfn(
      vmbus_pkt, sizeof(vmbus_pkt), (uint64_t)(uintptr_t)slot_ptr, rndis_len,
      nvsp_pkt, NETVSP_WIRE_MSG_SIZE, trans_id);
  if (pkt_len == 0u) {
    return -4;
  }

  g_nvsc.tx_slots[slot_idx].in_use = 1u;
  g_nvsc.tx_slots[slot_idx].trans_id = trans_id;
  if (ops->send_prebuilt(channel, vmbus_pkt, (uint32_t)pkt_len) != 0) {
    g_nvsc.tx_slots[slot_idx].in_use = 0u;
    g_nvsc.tx_slots[slot_idx].trans_id = 0u;
    return -5;
  }
  return 0;
}

static int nvsc_wire_handshake(struct vmbus_channel_runtime *channel) {
  static const uint32_t k_nvsp_versions[] = {
      NETVSP_PROTO_V61, NETVSP_PROTO_V6, NETVSP_PROTO_V5,
      NETVSP_PROTO_V4,  NETVSP_PROTO_V2, NETVSP_PROTO_V1};
  const struct netvsc_vmbus_transport_ops *ops = nvsc_ops();
  uint8_t msg[NETVSP_WIRE_MSG_SIZE];
  uint8_t *rx_dma = nvsc_ensure_rx_dma();
  uint32_t negotiated = 0u;

  if (!channel || !ops || !ops->send_inband_flags || !ops->establish_gpadl ||
      !rx_dma || g_rx_dma_size == 0u || !nvsc_ensure_rx_queue() ||
      !nvsc_ensure_tx_pool()) {
    return -1;
  }

  for (size_t i = 0; i < (sizeof(k_nvsp_versions) / sizeof(k_nvsp_versions[0]));
       ++i) {
    struct netvsp_wire_init_complete init_comp;
    uint32_t ver = k_nvsp_versions[i];
    g_nvsc.has_nvsp_reply = 0u;
    if (netvsp_wire_build_init(msg, sizeof(msg), ver) == 0u) return -2;
    if (ops->send_inband_flags(channel, msg, NETVSP_WIRE_MSG_SIZE,
                               NVSC_PKT_FLAG_COMPLETION_REQUESTED,
                               g_nvsc.next_trans_id++) != 0) {
      return -3;
    }
    if (nvsc_wait_nvsp_reply(channel, NETVSP_WIRE_MSG_INIT_COMPLETE) != 0) {
      return -4;
    }
    if (netvsp_wire_parse_init_complete(g_nvsc.nvsp_reply,
                                        g_nvsc.nvsp_reply_len,
                                        &init_comp) == 0 &&
        init_comp.status == NETVSP_WIRE_STATUS_SUCCESS) {
      negotiated = ver;
      break;
    }
  }

  if (negotiated == 0u) {
    klog(KLOG_ERROR, "[netvsc] NVSP protocol negotiation failed.");
    return -5;
  }
  g_nvsc.negotiated_nvsp_ver = negotiated;

  if (negotiated >= NETVSP_PROTO_V2) {
    /* Linux hv_netvsc passes mtu + ETH_HLEN (1500 + 14 = 1514) to vSwitch. */
    (void)netvsp_wire_build_ndis_config(msg, sizeof(msg), 1514u, 0ULL);
    if (ops->send_inband_flags(channel, msg, NETVSP_WIRE_MSG_SIZE, 0u,
                               g_nvsc.next_trans_id++) != 0) {
      return -6;
    }
  }

  {
    uint32_t ndis_minor = (negotiated >= NETVSP_PROTO_V5) ? 30u : 1u;
    (void)netvsp_wire_build_ndis_version(msg, sizeof(msg), 6u, ndis_minor);
    if (ops->send_inband_flags(channel, msg, NETVSP_WIRE_MSG_SIZE, 0u,
                               g_nvsc.next_trans_id++) != 0) {
      return -7;
    }
  }

  g_nvsc.rx_gpadl_handle = g_next_rx_gpadl++;
  if (g_next_rx_gpadl >= NVSC_RX_GPADL_LIMIT ||
      g_next_rx_gpadl < NVSC_RX_GPADL_BASE) {
    g_next_rx_gpadl = NVSC_RX_GPADL_BASE;
  }
  if (ops->establish_gpadl(channel, rx_dma, g_rx_dma_size,
                           g_nvsc.rx_gpadl_handle) != 0) {
    klog(KLOG_ERROR, "[netvsc] Failed to establish RX buffer GPADL.");
    return -8;
  }

  g_nvsc.has_nvsp_reply = 0u;
  (void)netvsp_wire_build_send_recv_buf(
      msg, sizeof(msg), g_nvsc.rx_gpadl_handle, NETVSP_WIRE_RECV_BUF_ID);
  if (ops->send_inband_flags(channel, msg, NETVSP_WIRE_MSG_SIZE,
                             NVSC_PKT_FLAG_COMPLETION_REQUESTED,
                             g_nvsc.next_trans_id++) != 0) {
    return -9;
  }
  if (nvsc_wait_nvsp_reply(channel,
                           NETVSP_WIRE_MSG1_SEND_RECV_BUF_COMPLETE) != 0) {
    klog(KLOG_ERROR, "[netvsc] SEND_RECV_BUF_COMPLETE timed out.");
    return -10;
  }
  {
    struct netvsp_wire_recv_buf_complete rb_comp;
    if (netvsp_wire_parse_send_recv_buf_complete(
            g_nvsc.nvsp_reply, g_nvsc.nvsp_reply_len, &rb_comp) != 0 ||
        rb_comp.status != NETVSP_WIRE_STATUS_SUCCESS) {
      klog_hex(KLOG_ERROR, "[netvsc] Host rejected RX GPADL status=",
               rb_comp.status);
      return -11;
    }
  }

  g_nvsc.nvsp_ready = 1u;
  klog_hex(KLOG_INFO, "[netvsc] NVSP wire handshake ready ver=", negotiated);
  return 0;
}

#ifndef UNIT_TEST
int netvsc_vmbus_offer_cached(struct vmbus_offer_info *out) {
  return vmbus_query_cached_offer(&k_hyperv_nic_guid, out);
}

int netvsc_vmbus_offer_refresh_connected(struct vmbus_offer_info *out) {
  return vmbus_refresh_connected_offer(&k_hyperv_nic_guid, out);
}
#else
__attribute__((weak)) int netvsc_vmbus_offer_cached(
    struct vmbus_offer_info *out) {
  (void)k_hyperv_nic_guid;
  (void)out;
  return -1;
}

__attribute__((weak)) int netvsc_vmbus_offer_refresh_connected(
    struct vmbus_offer_info *out) {
  (void)out;
  return -1;
}
#endif

static int netvsc_vmbus_query_offer_op(struct vmbus_offer_info *out) {
  const struct netvsc_vmbus_transport_ops *ops = nvsc_ops();
  return (ops && ops->query_offer) ? ops->query_offer(out) : -1;
}

static int netvsc_vmbus_open_channel_op(struct vmbus_channel_runtime *channel) {
  const struct netvsc_vmbus_transport_ops *ops = nvsc_ops();
  int rc = 0;

  if (!channel || !ops || !ops->open_channel) return -1;
  netvsc_vmbus_reset_state();
  rc = ops->open_channel(channel);
  if (rc != 0) return rc;
  g_nvsc.channel = channel;
  return 0;
}

static int netvsc_vmbus_send_control_op(struct vmbus_channel_runtime *channel,
                                        const uint8_t *buf, size_t len) {
  struct netvsp_transport_info info;
  const uint8_t *rndis_payload = NULL;
  size_t rndis_len = 0u;

  if (!channel || !buf || len < 4u) return -1;
  g_nvsc.channel = channel;

  if (nvsc_get_le32(buf) == NETVSP_MSG_INIT) {
    int rc = nvsc_wire_handshake(channel);
    if (rc != 0) return rc;
    /* Synthesize the internal netvsp_init_complete expected by netvsc_session */
    nvsc_zero(g_nvsc.ctrl_resp, 20u);
    nvsc_put_le32(g_nvsc.ctrl_resp + 0u, NETVSP_MSG_INIT_COMPLETE);
    nvsc_put_le32(g_nvsc.ctrl_resp + 4u, 20u);
    nvsc_put_le32(g_nvsc.ctrl_resp + 8u, NETVSP_STATUS_SUCCESS);
    nvsc_put_le32(g_nvsc.ctrl_resp + 12u,
                  (g_nvsc.negotiated_nvsp_ver >> 16) & 0xFFFFu);
    nvsc_put_le32(g_nvsc.ctrl_resp + 16u,
                  g_nvsc.negotiated_nvsp_ver & 0xFFFFu);
    g_nvsc.ctrl_resp_len = 20u;
    g_nvsc.has_ctrl_resp = 1u;
    return 0;
  }

  if (!g_nvsc.nvsp_ready) return -2;
  if (netvsp_parse_rndis_control_message(buf, len, &info, &rndis_payload,
                                         &rndis_len) != 0 ||
      !rndis_payload || rndis_len == 0u) {
    return -3;
  }
  g_nvsc.has_ctrl_resp = 0u;
  g_nvsc.ctrl_resp_len = 0u;
  return nvsc_send_rndis_via_gpa(channel, NETVSP_WIRE_CHAN_CONTROL,
                                 rndis_payload, (uint32_t)rndis_len);
}

static int netvsc_vmbus_recv_control_op(struct vmbus_channel_runtime *channel,
                                        uint8_t *buf, size_t cap,
                                        size_t *out_len) {
  const struct netvsc_vmbus_transport_ops *ops = nvsc_ops();

  if (!channel || !buf || !out_len || cap == 0u) return -1;
  *out_len = 0u;
  g_nvsc.channel = channel;

  if (g_nvsc.has_ctrl_resp && g_nvsc.ctrl_resp_len >= 8u &&
      nvsc_get_le32(g_nvsc.ctrl_resp) == NETVSP_MSG_INIT_COMPLETE) {
    if (cap < g_nvsc.ctrl_resp_len) return -2;
    nvsc_copy(buf, g_nvsc.ctrl_resp, g_nvsc.ctrl_resp_len);
    *out_len = g_nvsc.ctrl_resp_len;
    g_nvsc.has_ctrl_resp = 0u;
    g_nvsc.ctrl_resp_len = 0u;
    return 1;
  }

  for (uint32_t wait = 0; wait < 2500u; ++wait) {
    int prc = nvsc_pump_channel(channel, 8u);
    if (prc < 0) return prc;
    if (g_nvsc.has_ctrl_resp && g_nvsc.ctrl_resp_len > 0u) {
      size_t wrapped = netvsp_build_rndis_control_message(
          buf, cap, g_nvsc.ctrl_resp, g_nvsc.ctrl_resp_len);
      g_nvsc.has_ctrl_resp = 0u;
      g_nvsc.ctrl_resp_len = 0u;
      if (wrapped == 0u) return -3;
      *out_len = wrapped;
      return 1;
    }
    if (ops && ops->wait_us) ops->wait_us(100ULL);
  }
  return 0;
}

void netvsc_vmbus_wire_ops_init(struct netvsc_backend_ops *out) {
  if (!out) return;
  out->query_offer = netvsc_vmbus_query_offer_op;
  out->open_channel = netvsc_vmbus_open_channel_op;
  out->send_control = netvsc_vmbus_send_control_op;
  out->recv_control = netvsc_vmbus_recv_control_op;
}

#ifdef UNIT_TEST
__attribute__((weak))
#endif
void netvsc_vmbus_ops_init(struct netvsc_backend_ops *out) {
  netvsc_vmbus_wire_ops_init(out);
}

void netvsc_vmbus_set_datapath_active(int active) {
  g_nvsc.datapath_active = active ? 1u : 0u;
}

int netvsc_vmbus_data_path_ready(void) {
  return (g_nvsc.channel && g_nvsc.channel->opened && g_nvsc.nvsp_ready &&
          g_nvsc.datapath_active)
             ? 1
             : 0;
}

int netvsc_vmbus_send_frame(const uint8_t *frame, uint16_t len) {
  uint8_t padded_eth[NVSC_ETH_MIN_FRAME_LEN];
  uint8_t rndis_pkt[RNDIS_DATA_PACKET_HEADER_SIZE + NETVSC_VMBUS_MAX_FRAME_SIZE];
  const uint8_t *eth_src = frame;
  size_t eth_len = len;
  size_t rndis_len = 0u;

  if (!frame || len == 0u || len > NETVSC_VMBUS_MAX_FRAME_SIZE) return -1;
  if (!netvsc_vmbus_data_path_ready()) return -2;

  (void)nvsc_pump_channel(g_nvsc.channel, 4u);

  if (eth_len < NVSC_ETH_MIN_FRAME_LEN) {
    nvsc_zero(padded_eth, sizeof(padded_eth));
    nvsc_copy(padded_eth, frame, eth_len);
    eth_src = padded_eth;
    eth_len = NVSC_ETH_MIN_FRAME_LEN;
  }

  rndis_len =
      rndis_build_data_packet(rndis_pkt, sizeof(rndis_pkt), eth_src, eth_len);
  if (rndis_len == 0u) return -3;
  return nvsc_send_rndis_via_gpa(g_nvsc.channel, NETVSP_WIRE_CHAN_DATA,
                                 rndis_pkt, (uint32_t)rndis_len);
}

int netvsc_vmbus_poll_frame(uint8_t *out, uint16_t cap, uint16_t *out_len) {
  struct nvsc_rx_frame *rx_q = nvsc_ensure_rx_queue();
  struct nvsc_rx_frame *slot = NULL;

  if (!out || !out_len || cap == 0u || !rx_q) return -1;
  *out_len = 0u;
  if (!netvsc_vmbus_data_path_ready()) return 0;

  if (g_nvsc.rx_count == 0u) {
    int rc = nvsc_pump_channel(g_nvsc.channel, 32u);
    if (rc < 0 && g_nvsc.rx_count == 0u) return rc;
  }
  if (g_nvsc.rx_count == 0u) return 0;

  slot = &rx_q[g_nvsc.rx_head];
  g_nvsc.rx_head = (g_nvsc.rx_head + 1u) % NETVSC_VMBUS_RX_QUEUE_CAP;
  g_nvsc.rx_count -= 1u;

  if (slot->len > cap) return -2;
  nvsc_copy(out, slot->data, slot->len);
  *out_len = slot->len;
  return 1;
}

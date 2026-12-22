#ifndef DRIVERS_NET_NETVSC_VMBUS_INTERNAL_H
#define DRIVERS_NET_NETVSC_VMBUS_INTERNAL_H

#include "drivers/net/netvsc_vmbus.h"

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
  uint32_t tx_pending_slot;
  uint8_t tx_pending_valid;
  struct nvsc_tx_slot tx_slots[NETVSC_VMBUS_TX_SLOT_COUNT];

  uint32_t rx_head;
  uint32_t rx_tail;
  uint32_t rx_count;
};

extern struct nvsc_vmbus_engine g_nvsc;

void nvsc_zero(void *dst, size_t len);
void nvsc_copy(void *dst, const void *src, size_t len);
struct nvsc_rx_frame *nvsc_ensure_rx_queue(void);
uint8_t *nvsc_ensure_tx_pool(void);
int nvsc_pump_channel(struct vmbus_channel_runtime *channel, uint32_t budget);
int nvsc_alloc_tx_slot(struct vmbus_channel_runtime *channel,
                       uint32_t *out_idx);
int nvsc_send_gpa_slot(struct vmbus_channel_runtime *channel,
                       uint32_t nvsp_channel_type, uint32_t slot_idx,
                       uint32_t rndis_len);

#endif /* DRIVERS_NET_NETVSC_VMBUS_INTERNAL_H */

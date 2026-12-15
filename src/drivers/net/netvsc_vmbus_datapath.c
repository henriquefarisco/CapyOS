#include "internal/netvsc_vmbus_internal.h"

#include "drivers/net/netvsp.h"
#include "drivers/net/rndis.h"

void netvsc_vmbus_set_datapath_active(int active) {
  g_nvsc.datapath_active = active ? 1u : 0u;
}

int netvsc_vmbus_data_path_ready(void) {
  return (g_nvsc.channel && g_nvsc.channel->opened && g_nvsc.nvsp_ready &&
          g_nvsc.datapath_active)
             ? 1
             : 0;
}

uint8_t *netvsc_vmbus_tx_acquire(uint16_t len) {
  uint8_t *tx_pool = nvsc_ensure_tx_pool();
  uint32_t slot_idx = 0u;

  if (len == 0u || len > NETVSC_VMBUS_MAX_FRAME_SIZE || !tx_pool) return NULL;
  if (!netvsc_vmbus_data_path_ready()) return NULL;

  (void)nvsc_pump_channel(g_nvsc.channel, 4u);
  if (nvsc_alloc_tx_slot(g_nvsc.channel, &slot_idx) != 0) {
    return NULL;
  }

  g_nvsc.tx_pending_slot = slot_idx;
  g_nvsc.tx_pending_valid = 1u;
  return tx_pool + ((size_t)slot_idx * NETVSC_VMBUS_TX_SLOT_SIZE) +
         RNDIS_DATA_PACKET_HEADER_SIZE;
}

int netvsc_vmbus_tx_commit(uint16_t len) {
  uint8_t *tx_pool = nvsc_ensure_tx_pool();
  uint32_t slot_idx = g_nvsc.tx_pending_slot;
  uint8_t *slot_ptr = NULL;
  size_t eth_len = len;
  size_t rndis_len = 0u;

  if (!g_nvsc.tx_pending_valid || !tx_pool || len == 0u ||
      len > NETVSC_VMBUS_MAX_FRAME_SIZE ||
      slot_idx >= NETVSC_VMBUS_TX_SLOT_COUNT) {
    g_nvsc.tx_pending_valid = 0u;
    return -1;
  }
  g_nvsc.tx_pending_valid = 0u;

  slot_ptr = tx_pool + ((size_t)slot_idx * NETVSC_VMBUS_TX_SLOT_SIZE);
  if (eth_len < NVSC_ETH_MIN_FRAME_LEN) {
    nvsc_zero(slot_ptr + RNDIS_DATA_PACKET_HEADER_SIZE + eth_len,
              NVSC_ETH_MIN_FRAME_LEN - eth_len);
    eth_len = NVSC_ETH_MIN_FRAME_LEN;
  }

  rndis_len = rndis_build_data_packet_header(
      slot_ptr, NETVSC_VMBUS_TX_SLOT_SIZE, eth_len);
  if (rndis_len == 0u) return -3;
  return nvsc_send_gpa_slot(g_nvsc.channel, NETVSP_WIRE_CHAN_DATA, slot_idx,
                            (uint32_t)rndis_len);
}

int netvsc_vmbus_send_frame(const uint8_t *frame, uint16_t len) {
  uint8_t *dst = NULL;
  if (!frame || len == 0u || len > NETVSC_VMBUS_MAX_FRAME_SIZE) return -1;
  if (!netvsc_vmbus_data_path_ready()) return -2;
  dst = netvsc_vmbus_tx_acquire(len);
  if (!dst) return -2;
  nvsc_copy(dst, frame, len);
  return netvsc_vmbus_tx_commit(len);
}

int netvsc_vmbus_rx_peek(const uint8_t **out_frame, uint16_t *out_len) {
  struct nvsc_rx_frame *rx_q = nvsc_ensure_rx_queue();
  struct nvsc_rx_frame *slot = NULL;

  if (!out_frame || !out_len || !rx_q) return -1;
  *out_len = 0u;
  if (!netvsc_vmbus_data_path_ready()) return 0;

  if (g_nvsc.rx_count == 0u) {
    int rc = nvsc_pump_channel(g_nvsc.channel, 32u);
    if (rc < 0 && g_nvsc.rx_count == 0u) return rc;
  }
  if (g_nvsc.rx_count == 0u) return 0;

  slot = &rx_q[g_nvsc.rx_head];
  *out_frame = slot->data;
  *out_len = slot->len;
  return 1;
}

void netvsc_vmbus_rx_release(void) {
  if (g_nvsc.rx_count == 0u) return;
  g_nvsc.rx_head = (g_nvsc.rx_head + 1u) % NETVSC_VMBUS_RX_QUEUE_CAP;
  g_nvsc.rx_count -= 1u;
}

int netvsc_vmbus_poll_frame(uint8_t *out, uint16_t cap, uint16_t *out_len) {
  const uint8_t *src = NULL;
  uint16_t len = 0u;
  int rc;

  if (!out || !out_len || cap == 0u) return -1;
  *out_len = 0u;
  rc = netvsc_vmbus_rx_peek(&src, &len);
  if (rc <= 0) return rc;

  netvsc_vmbus_rx_release();
  if (len > cap) return -2;
  nvsc_copy(out, src, len);
  *out_len = len;
  return 1;
}

#ifndef DRIVERS_NET_NETVSC_VMBUS_H
#define DRIVERS_NET_NETVSC_VMBUS_H

#include "drivers/net/netvsc_backend.h"

#include <stddef.h>
#include <stdint.h>

#define NETVSC_VMBUS_RX_BUF_SIZE (1024u * 1024u)
#define NETVSC_VMBUS_TX_SLOT_SIZE 2048u
#define NETVSC_VMBUS_TX_SLOT_COUNT 32u
#define NETVSC_VMBUS_RX_QUEUE_CAP 256u
#define NETVSC_VMBUS_MAX_FRAME_SIZE 1600u

struct netvsc_vmbus_transport_ops {
  int (*query_offer)(struct vmbus_offer_info *out);
  int (*open_channel)(struct vmbus_channel_runtime *channel);
  int (*establish_gpadl)(struct vmbus_channel_runtime *channel,
                         const void *buffer, uint32_t buffer_size,
                         uint32_t gpadl_handle);
  int (*send_inband_flags)(struct vmbus_channel_runtime *channel,
                           const void *payload, uint32_t payload_len,
                           uint16_t flags, uint64_t trans_id);
  int (*send_prebuilt)(struct vmbus_channel_runtime *channel,
                       const void *packet, uint32_t packet_len);
  int (*read_packet)(struct vmbus_channel_runtime *channel, void *buffer,
                     uint32_t buffer_size, uint32_t *out_packet_len);
  void (*wait_us)(uint64_t us);
};

int netvsc_vmbus_offer_cached(struct vmbus_offer_info *out);
int netvsc_vmbus_offer_refresh_connected(struct vmbus_offer_info *out);
void netvsc_vmbus_ops_init(struct netvsc_backend_ops *out);
void netvsc_vmbus_wire_ops_init(struct netvsc_backend_ops *out);

void netvsc_vmbus_set_transport_ops(
    const struct netvsc_vmbus_transport_ops *ops);
void netvsc_vmbus_reset_state(void);
uint8_t *netvsc_vmbus_rx_dma_buffer(uint32_t *out_size);
void netvsc_vmbus_set_datapath_active(int active);
int netvsc_vmbus_data_path_ready(void);
int netvsc_vmbus_send_frame(const uint8_t *frame, uint16_t len);
int netvsc_vmbus_poll_frame(uint8_t *out, uint16_t cap, uint16_t *out_len);
uint8_t *netvsc_vmbus_tx_acquire(uint16_t len);
int netvsc_vmbus_tx_commit(uint16_t len);
int netvsc_vmbus_rx_peek(const uint8_t **out_frame, uint16_t *out_len);
void netvsc_vmbus_rx_release(void);

#endif /* DRIVERS_NET_NETVSC_VMBUS_H */

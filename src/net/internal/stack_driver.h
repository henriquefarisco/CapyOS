#ifndef NET_STACK_DRIVER_H
#define NET_STACK_DRIVER_H

#include "drivers/net/net_probe.h"

#include <stdint.h>

int net_stack_driver_send_frame(const struct net_nic_probe *nic,
                                const uint8_t *frame, uint16_t len);
int net_stack_driver_poll_frame(const struct net_nic_probe *nic, uint8_t *out,
                                uint16_t cap, uint16_t *len);
uint8_t *net_stack_driver_tx_acquire(const struct net_nic_probe *nic,
                                     uint16_t len);
int net_stack_driver_tx_commit(const struct net_nic_probe *nic, uint16_t len);
int net_stack_driver_rx_peek(const struct net_nic_probe *nic,
                             const uint8_t **out_frame, uint16_t *out_len);
void net_stack_driver_rx_release(const struct net_nic_probe *nic);
int net_stack_driver_init_runtime(const struct net_nic_probe *nic,
                                  uint8_t mac[6]);
int net_stack_driver_data_path_ready(const struct net_nic_probe *nic);

#endif /* NET_STACK_DRIVER_H */

#include "net/stack.h"

#include "kernel/log/klog.h"
#include "drivers/hyperv/hyperv.h"
#include "drivers/net/netvsc_vmbus.h"
#include "net/dns.h"
#include "net/hyperv_runtime.h"
#include "net/hyperv_runtime_gate.h"
#include "net/hyperv_runtime_policy.h"
#include "../internal/stack_arp.h"
#include "../internal/stack_driver.h"
#include "../internal/stack_icmp.h"
#include "../internal/stack_ipv4.h"
#include "../internal/stack_services.h"
#include "../internal/stack_selftest.h"
#include "../internal/stack_utils.h"
#include "net/ipv6_addr.h"
#include "net/stack_ipv6.h"

#include "core/system_init.h"

#include <stddef.h>
#include <stdint.h>

#define NET_ETHERTYPE_IPV4 0x0800u
#define NET_FRAME_MAX 1600u
#define NET_POLL_BUDGET 128u

extern void tcp_flush_acks(void) __attribute__((weak));

struct net_eth_hdr {
  uint8_t dst[6];
  uint8_t src[6];
  uint16_t ethertype;
} __attribute__((packed));

struct net_state {
  uint8_t initialized;
  uint8_t ready;
  uint8_t driver_available;
  uint8_t dhcp_lease_acquired;
  uint16_t ident_seq;
  uint32_t age_ticks;
  uint32_t dhcp_attempts;
  int32_t dhcp_last_error;
  const char *unavailable_reason;
  struct net_nic_probe nic;
  struct net_ipv4_config ipv4;
  struct net_stack_stats stats;
  struct net_arp_entry arp[NET_ARP_CAPACITY];
  struct net_dhcp_state dhcp;
  struct net_dns_state dns;
  struct net_icmp_state icmp;
  struct net_hyperv_runtime_state hyperv_runtime;
  struct ipv6_iface ipv6;
  uint8_t ipv6_ready;
};

static struct net_state g_net;
static unsigned char g_poll_busy;
static unsigned char g_dhcp_busy;

static int ip_is_broadcast(uint32_t ip) {
  return ip == NET_IPV4_ADDR(255, 255, 255, 255);
}

static const uint8_t net_broadcast_mac[6] = {
    0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu};

static void set_default_config(void) {
  g_net.ipv4.addr = NET_IPV4_ADDR(10, 0, 2, 15);
  g_net.ipv4.mask = NET_IPV4_ADDR(255, 255, 255, 0);
  g_net.ipv4.gateway = NET_IPV4_ADDR(10, 0, 2, 2);
  g_net.ipv4.dns = NET_IPV4_ADDR(1, 1, 1, 1);
  g_net.ipv4.mtu = 1500;
  g_net.ipv4.ttl = 64;
  g_net.ipv4.mac[0] = 0x02u;
  g_net.ipv4.mac[1] = 0xCAu;
  g_net.ipv4.mac[2] = 0x50u;
  g_net.ipv4.mac[3] = 0x59u;
  g_net.ipv4.mac[4] = 0x00u;
  g_net.ipv4.mac[5] = 0x64u;
}

static int arp_send_frame_cb(const uint8_t *frame, uint16_t len) {
  return net_stack_driver_send_frame(&g_net.nic, frame, len);
}

static uint8_t *ipv4_tx_acquire_cb(uint16_t len) {
  return net_stack_driver_tx_acquire(&g_net.nic, len);
}

static int ipv4_tx_commit_cb(uint16_t len) {
  return net_stack_driver_tx_commit(&g_net.nic, len);
}

static int arp_poll_cb(void) { return net_stack_poll(); }

static void arp_delay_cb(void) { net_stack_delay_approx_1ms(); }

static struct net_stack_ipv4_runtime stack_ipv4_runtime(void) {
  struct net_stack_ipv4_runtime runtime;

  runtime.initialized = g_net.initialized;
  runtime.ready = g_net.ready;
  runtime.ident_seq = &g_net.ident_seq;
  runtime.age_ticks = &g_net.age_ticks;
  runtime.ipv4 = &g_net.ipv4;
  runtime.stats = &g_net.stats;
  runtime.arp_entries = g_net.arp;
  runtime.arp_capacity = NET_ARP_CAPACITY;
  runtime.dhcp = &g_net.dhcp;
  runtime.dns = &g_net.dns;
  runtime.icmp = &g_net.icmp;
  return runtime;
}

int net_stack_init(void) {
  net_stack_mem_zero(&g_net, sizeof(g_net));
  set_default_config();
  g_net.ident_seq = 1;
  g_net.driver_available = 0;
  g_net.unavailable_reason = NULL;
  net_hyperv_runtime_state_init(&g_net.hyperv_runtime);

  klog(KLOG_INFO, "[net] net_stack_init: probing NICs...");

  if (net_probe_first_supported(&g_net.nic) == 0 && g_net.nic.found) {
    g_net.driver_available = 1;
    g_net.ipv4.mtu = g_net.nic.mtu;
    net_stack_mem_copy(g_net.ipv4.mac, g_net.nic.mac, 6);
    g_net.ready = 0;

    klog_hex(KLOG_INFO, "[net] NIC found kind=", (uint64_t)g_net.nic.kind);
    klog_hex(KLOG_INFO, "[net] NIC vendor=", (uint64_t)g_net.nic.vendor_id);
    klog_hex(KLOG_INFO, "[net] NIC device=", (uint64_t)g_net.nic.device_id);

    if (net_stack_driver_init_runtime(&g_net.nic, g_net.ipv4.mac) == 0) {
      g_net.ready =
          (uint8_t)(net_stack_driver_data_path_ready(&g_net.nic) ? 1 : 0);
      if (g_net.ready) {
        ipv6_iface_init(&g_net.ipv6, g_net.ipv4.mac);
        g_net.ipv6_ready = 1u;
        klog(KLOG_INFO, "[net] Driver runtime ready (immediate).");
      } else {
        klog(KLOG_INFO, "[net] Driver runtime deferred (NetVSC path).");
        if (g_net.nic.kind == NET_NIC_KIND_HYPERV_NETVSC) {
          g_net.unavailable_reason = "Hyper-V NetVSC datapath pending";
        }
      }
    } else {
      klog(KLOG_WARN, "[net] Driver runtime init failed; stack not ready.");
      g_net.unavailable_reason = "driver runtime init failed";
    }

    if (g_net.nic.kind == NET_NIC_KIND_HYPERV_NETVSC) {
      klog(KLOG_INFO, "[net] Configuring Hyper-V NetVSC runtime...");
      if (net_hyperv_runtime_state_configure(&g_net.nic,
                                              &g_net.hyperv_runtime) != 0) {
        klog(KLOG_WARN, "[net] Hyper-V runtime configure returned error.");
      }
      net_hyperv_runtime_state_apply_nic(&g_net.hyperv_runtime, &g_net.nic);
    }
  } else {
    g_net.ready = 0;
    g_net.driver_available = 0;
    g_net.unavailable_reason = "no compatible NIC found";
    klog(KLOG_WARN, "[net] No compatible NIC found. Continuing without network.");
  }

  g_net.initialized = 1;

  /* Always return 0 so the boot flow continues even without network.
   * Callers check net_stack_ready() or net_stack_driver_available()
   * to determine actual network status. */
  if (!g_net.ready && !g_net.driver_available) {
    klog(KLOG_WARN, "[net] AVISO: Nenhum driver de rede compativel. Sistema continuara sem rede.");
  }
  return 0;
}

int net_stack_ready(void) { return g_net.initialized && g_net.ready; }

int net_stack_refresh_runtime(void) {
  struct system_runtime_platform platform;
  struct net_hyperv_runtime_snapshot live_snap;
  int rc = 0;

  if (!g_net.initialized || !g_net.nic.found) {
    return -1;
  }
  if (g_net.ready) {
    return 0;
  }
  if (g_net.nic.kind != NET_NIC_KIND_HYPERV_NETVSC) {
    return -2;
  }
  system_runtime_platform_get(&platform);
  if (platform.boot_services_active || platform.firmware_block_io_active ||
      platform.hybrid_boot) {
    return 0;
  }
  if (!vmbus_runtime_connected()) {
    (void)vmbus_runtime_connect();
  }
  net_hyperv_runtime_snapshot(&g_net.nic, &g_net.hyperv_runtime, &live_snap);
  if (!live_snap.runtime_configured) {
    return -3;
  }
  if (!live_snap.bus_connected) {
    return 0;
  }
  rc = net_hyperv_runtime_state_refresh(g_net.initialized, g_net.ready,
                                        &g_net.nic, &g_net.hyperv_runtime);
  net_hyperv_runtime_state_apply_nic(&g_net.hyperv_runtime, &g_net.nic);

  /* Late promotion: the NetVSC control handshake is necessary but not enough
   * for user traffic. Do not advertise the stack as ready until the packet
   * TX/RX datapath is compiled in; otherwise DHCP and ping report confusing
   * timeouts while no frames can leave the guest. */
  if (!g_net.ready &&
      g_net.hyperv_runtime.runtime_phase == NETVSC_RUNTIME_READY) {
    if (g_net.hyperv_runtime.controller.backend.session.control.mac_valid) {
      net_stack_mem_copy(
          g_net.ipv4.mac,
          g_net.hyperv_runtime.controller.backend.session.control.mac, 6);
      net_stack_mem_copy(
          g_net.nic.mac,
          g_net.hyperv_runtime.controller.backend.session.control.mac, 6);
    }
    if (g_net.hyperv_runtime.controller.backend.session.control.mtu != 0u) {
      uint32_t negotiated_mtu =
          g_net.hyperv_runtime.controller.backend.session.control.mtu;
      if (negotiated_mtu > 1500u) {
        negotiated_mtu = 1500u;
      }
      g_net.ipv4.mtu = (uint16_t)negotiated_mtu;
      g_net.nic.mtu = g_net.ipv4.mtu;
    }
    netvsc_vmbus_set_datapath_active(1);
    if (net_stack_driver_data_path_ready(&g_net.nic)) {
      g_net.ready = 1;
      g_net.unavailable_reason = NULL;
      klog(KLOG_INFO, "[net] Hyper-V NetVSC packet datapath active.");
    } else {
      g_net.unavailable_reason =
          "Hyper-V NetVSC control ready; packet datapath unavailable";
    }
  }
  return rc;
}

int net_stack_set_ipv4(uint32_t addr, uint32_t mask, uint32_t gateway,
                       uint32_t dns) {
  if (!g_net.initialized) {
    return -1;
  }
  g_net.ipv4.addr = addr;
  g_net.ipv4.mask = mask;
  g_net.ipv4.gateway = gateway;
  g_net.ipv4.dns = dns;
  net_stack_mem_zero(g_net.arp, sizeof(g_net.arp));
  net_dhcp_reset(&g_net.dhcp);
  g_net.dhcp_lease_acquired = 0;
  net_dns_reset(&g_net.dns);
  net_icmp_reset(&g_net.icmp);
  return 0;
}

int net_stack_status(struct net_stack_status *out) {
  struct system_runtime_platform platform;

  if (!out || !g_net.initialized) {
    return -1;
  }
  out->initialized = g_net.initialized;
  out->ready = g_net.ready;
  out->runtime_supported = g_net.nic.runtime_supported;
  out->hyperv_vmbus_stage = g_net.hyperv_runtime.vmbus_stage;
  out->hyperv_stage = g_net.hyperv_runtime.stage;
  out->hyperv_offer_ready = g_net.hyperv_runtime.offer_ready;
  out->hyperv_bus_prepared = g_net.hyperv_runtime.bus_prepared;
  out->hyperv_channel_ready = g_net.hyperv_runtime.channel_ready;
  out->hyperv_bus_connected = g_net.hyperv_runtime.bus_connected;
  out->hyperv_runtime_configured = g_net.hyperv_runtime.runtime_configured;
  out->hyperv_runtime_enabled = g_net.hyperv_runtime.runtime_enabled;
  out->hyperv_runtime_phase = g_net.hyperv_runtime.runtime_phase;
  out->hyperv_refresh_action = NET_HYPERV_RUNTIME_ACTION_INVALID_KIND;
  out->hyperv_gate_state = NET_HYPERV_RUNTIME_GATE_INVALID;
  out->dhcp_lease_acquired = g_net.dhcp_lease_acquired;
  out->arp_entries = net_arp_count(g_net.arp, NET_ARP_CAPACITY);
  out->dhcp_attempts = g_net.dhcp_attempts;
  out->hyperv_refresh_attempts = g_net.hyperv_runtime.refresh_attempts;
  out->hyperv_refresh_changes = g_net.hyperv_runtime.refresh_changes;
  out->dhcp_last_error = g_net.dhcp_last_error;
  out->hyperv_last_error = g_net.hyperv_runtime.last_error;
  out->hyperv_last_result = g_net.hyperv_runtime.last_result;
  out->nic = g_net.nic;
  out->ipv4 = g_net.ipv4;
  out->stats = g_net.stats;
  if (g_net.nic.kind == NET_NIC_KIND_HYPERV_NETVSC) {
    struct net_hyperv_runtime_policy policy;
    struct net_hyperv_runtime_snapshot snapshot;

    system_runtime_platform_get(&platform);
    net_hyperv_runtime_snapshot(&g_net.nic, &g_net.hyperv_runtime, &snapshot);
    net_hyperv_runtime_policy_plan(g_net.initialized, g_net.ready, &g_net.nic,
                                   &snapshot, &policy);
    out->hyperv_refresh_action = policy.action;
    out->hyperv_gate_state = net_hyperv_runtime_gate_state_for(
        g_net.nic.found, g_net.nic.kind,
        g_net.hyperv_runtime.runtime_configured,
        g_net.hyperv_runtime.bus_connected, &platform);
  }
  return 0;
}

int net_stack_receive_frame(const uint8_t *frame, size_t len) {
  if (!g_net.initialized || !frame || len < sizeof(struct net_eth_hdr)) {
    return -1;
  }

  const struct net_eth_hdr *eth = (const struct net_eth_hdr *)frame;
  uint16_t ethertype = net_stack_ntohs16(eth->ethertype);
  const uint8_t *payload = frame + sizeof(struct net_eth_hdr);
  size_t payload_len = len - sizeof(struct net_eth_hdr);

  g_net.stats.frames_rx++;
  switch (ethertype) {
  case NET_ETHERTYPE_ARP:
    return net_arp_handle(g_net.arp, NET_ARP_CAPACITY, &g_net.age_ticks,
                          &g_net.stats, &g_net.ipv4, payload, payload_len,
                          g_net.ready, arp_send_frame_cb);
  case NET_ETHERTYPE_IPV4:
    {
      struct net_stack_ipv4_runtime runtime = stack_ipv4_runtime();
      return net_stack_ipv4_handle(&runtime, payload, payload_len, eth->src,
                                   net_stack_send_ipv4);
    }
  case ETHERTYPE_IPV6:
    {
      static uint8_t v6_tx[NET_FRAME_MAX];
      int rlen;
      if (!g_net.ipv6_ready) {
        ipv6_iface_init(&g_net.ipv6, g_net.ipv4.mac);
        g_net.ipv6_ready = 1u;
      }
      rlen = ipv6_handle_eth_frame(&g_net.ipv6, frame, len, v6_tx,
                                   sizeof(v6_tx));
      if (rlen > 0 && rlen <= (int)sizeof(v6_tx)) {
        (void)arp_send_frame_cb(v6_tx, (uint16_t)rlen);
      }
      return (rlen >= 0) ? 0 : -1;
    }
  default:
    g_net.stats.eth_unknown++;
    g_net.stats.frames_drop++;
    return -1;
  }
}

int net_stack_poll(void) {
  if (!g_net.initialized || !g_net.ready) {
    return 0;
  }
  if (__atomic_test_and_set(&g_poll_busy, __ATOMIC_ACQUIRE)) {
    return 0;
  }

  uint8_t frame[NET_FRAME_MAX];
  uint16_t frame_len = 0;
  int processed = 0;
  for (uint32_t i = 0; i < NET_POLL_BUDGET; ++i) {
    const uint8_t *zc_frame = NULL;
    int rc = net_stack_driver_rx_peek(&g_net.nic, &zc_frame, &frame_len);
    if (rc == 1) {
      (void)net_stack_receive_frame(zc_frame, frame_len);
      net_stack_driver_rx_release(&g_net.nic);
      processed++;
      continue;
    }
    if (rc == 0) {
      break;
    }
    rc = net_stack_driver_poll_frame(&g_net.nic, frame, sizeof(frame),
                                     &frame_len);
    if (rc <= 0) {
      break;
    }
    (void)net_stack_receive_frame(frame, frame_len);
    processed++;
  }
  __atomic_clear(&g_poll_busy, __ATOMIC_RELEASE);
  if (processed > 0 && tcp_flush_acks) {
    tcp_flush_acks();
  }
  return processed;
}

static int net_stack_send_ipv4_from(uint8_t protocol, uint32_t src_ip,
                                    uint32_t dst_ip, const uint8_t *payload,
                                    size_t payload_len) {
  if (!g_net.initialized || !g_net.ready || !payload || payload_len == 0) {
    g_net.stats.frames_drop++;
    return -1;
  }

  size_t ip_payload_max =
      (g_net.ipv4.mtu > NET_IPV4_HEADER_SIZE)
          ? (g_net.ipv4.mtu - NET_IPV4_HEADER_SIZE)
          : 0;
  if (payload_len > ip_payload_max) {
    g_net.stats.frames_drop++;
    return -1;
  }

  if (ip_is_broadcast(dst_ip)) {
    struct net_stack_ipv4_runtime runtime = stack_ipv4_runtime();
    return net_stack_ipv4_send_frame_zc(&runtime, protocol, src_ip, dst_ip,
                                        net_broadcast_mac, payload,
                                        payload_len, ipv4_tx_acquire_cb,
                                        ipv4_tx_commit_cb, arp_send_frame_cb);
  }

  uint32_t next_hop =
      net_arp_route_next_hop(g_net.ipv4.addr, g_net.ipv4.mask,
                             g_net.ipv4.gateway, dst_ip);
  if (net_arp_resolve(g_net.arp, NET_ARP_CAPACITY, &g_net.age_ticks,
                      &g_net.stats, &g_net.ipv4, next_hop, arp_send_frame_cb,
                      arp_poll_cb, arp_delay_cb) != 0) {
    g_net.stats.frames_drop++;
    return -1;
  }
  int arp_idx = net_arp_find(g_net.arp, NET_ARP_CAPACITY, next_hop);
  if (arp_idx < 0) {
    g_net.stats.frames_drop++;
    return -1;
  }
  g_net.stats.arp_hits++;
  {
    struct net_stack_ipv4_runtime runtime = stack_ipv4_runtime();
    return net_stack_ipv4_send_frame_zc(&runtime, protocol, src_ip, dst_ip,
                                        g_net.arp[arp_idx].mac, payload,
                                        payload_len, ipv4_tx_acquire_cb,
                                        ipv4_tx_commit_cb, arp_send_frame_cb);
  }
}

int net_stack_send_ipv4(uint8_t protocol, uint32_t dst_ip,
                        const uint8_t *payload, size_t payload_len) {
  return net_stack_send_ipv4_from(protocol, g_net.ipv4.addr, dst_ip, payload,
                                  payload_len);
}

int net_stack_send_ipv6(uint8_t next_hdr, const uint8_t dst_ip[16],
                        const uint8_t *payload, size_t payload_len) {
  static uint8_t v6_out[NET_FRAME_MAX];
  int rlen;
  if (!g_net.ready || !dst_ip) return -1;
  if (!g_net.ipv6_ready) {
    ipv6_iface_init(&g_net.ipv6, g_net.ipv4.mac);
    g_net.ipv6_ready = 1u;
  }
  rlen = ipv6_build_eth_packet(&g_net.ipv6, dst_ip, next_hdr, 64u, payload,
                               payload_len, v6_out, sizeof(v6_out));
  if (rlen == 0) {
    int nslen = ipv6_build_ns(&g_net.ipv6, dst_ip, v6_out, sizeof(v6_out));
    if (nslen > 0) (void)arp_send_frame_cb(v6_out, (uint16_t)nslen);
    return -2; /* NDP resolution initiated */
  }
  if (rlen < 0) return -1;
  return arp_send_frame_cb(v6_out, (uint16_t)rlen);
}

int net_stack_ipv6_status(struct net_ipv6_status *out) {
  if (!out || !g_net.initialized) return -1;
  net_stack_mem_zero(out, sizeof(*out));
  if (!g_net.ipv6_ready) return 0;
  out->ready = 1u;
  out->has_global = g_net.ipv6.has_global;
  out->has_router = g_net.ipv6.has_router;
  net_stack_mem_copy(out->link_local, g_net.ipv6.link_local, 16u);
  net_stack_mem_copy(out->global, g_net.ipv6.global, 16u);
  net_stack_mem_copy(out->router_ip, g_net.ipv6.router_ip, 16u);
  net_stack_mem_copy(out->router_mac, g_net.ipv6.router_mac, 6u);
  out->ndp_entries = ipv6_ndp_count(&g_net.ipv6);
  return 0;
}

int net_stack_ipv6_solicit_router(void) {
  static uint8_t rs_out[128];
  int n;
  if (!g_net.ready) return -1;
  if (!g_net.ipv6_ready) {
    ipv6_iface_init(&g_net.ipv6, g_net.ipv4.mac);
    g_net.ipv6_ready = 1u;
  }
  n = ipv6_build_rs(&g_net.ipv6, rs_out, sizeof(rs_out));
  return (n > 0) ? arp_send_frame_cb(rs_out, (uint16_t)n) : -1;
}

int net_stack_ipv6_ping(const uint8_t dst_ip[16], uint32_t timeout_ms,
                        uint32_t *rtt_ms) {
  if (!g_net.ready || !dst_ip || timeout_ms == 0u) return -1;
  if (!g_net.ipv6_ready) {
    ipv6_iface_init(&g_net.ipv6, g_net.ipv4.mac);
    g_net.ipv6_ready = 1u;
  }
  return ipv6_ping_run(&g_net.ipv6, dst_ip, 0xCA60u, g_net.ident_seq++,
                       timeout_ms, arp_send_frame_cb, arp_poll_cb,
                       arp_delay_cb, rtt_ms);
}

static int net_stack_send_service_ipv4(uint8_t protocol, uint32_t src_ip,
                                       uint32_t dst_ip,
                                       const uint8_t *payload,
                                       size_t payload_len) {
  return net_stack_send_ipv4_from(protocol, src_ip, dst_ip, payload,
                                  payload_len);
}

static int net_stack_wait_dhcp_stage(uint32_t timeout_ms, int waiting_offer) {
  uint64_t start_ticks = net_stack_clock_ticks_100hz();
  uint64_t timeout_ticks = ((uint64_t)timeout_ms + 9u) / 10u;
  uint32_t fallback_elapsed = 0u;

  if (timeout_ticks == 0u) {
    timeout_ticks = 1u;
  }

  for (;;) {
    (void)net_stack_poll();
    if ((waiting_offer && g_net.dhcp.offer_ready) ||
        (!waiting_offer &&
         (g_net.dhcp.ack_ready || g_net.dhcp.nak_received))) {
      return 1;
    }

    if (start_ticks != UINT64_MAX) {
      uint64_t now_ticks = net_stack_clock_ticks_100hz();
      if (now_ticks != UINT64_MAX &&
          (now_ticks - start_ticks) >= timeout_ticks) {
        return 0;
      }
    } else if (fallback_elapsed++ >= timeout_ms) {
      return 0;
    }
    net_stack_delay_approx_1ms();
  }
}

int net_stack_ping(uint32_t dst_ip, uint32_t timeout_ms, uint32_t *rtt_ms,
                   uint32_t *reply_ip) {
  if (!g_net.initialized || !g_net.ready || dst_ip == 0 || timeout_ms == 0) {
    return -1;
  }

  uint32_t next_hop =
      net_arp_route_next_hop(g_net.ipv4.addr, g_net.ipv4.mask,
                             g_net.ipv4.gateway, dst_ip);
  if (net_arp_resolve(g_net.arp, NET_ARP_CAPACITY, &g_net.age_ticks,
                      &g_net.stats, &g_net.ipv4, next_hop, arp_send_frame_cb,
                      arp_poll_cb, arp_delay_cb) != 0) {
    return -1;
  }

  uint8_t icmp_pkt[32];
  uint16_t seq = g_net.ident_seq++;
  uint16_t ident = 0xCA50u;
  size_t icmp_len = 0;

  if (net_icmp_build_echo_request(ident, seq, icmp_pkt, sizeof(icmp_pkt),
                                  &icmp_len) != 0) {
    return -1;
  }
  net_icmp_begin_wait(&g_net.icmp, ident, seq);

  if (net_stack_send_ipv4(NET_L4_PROTO_ICMP, dst_ip, icmp_pkt,
                          icmp_len) != 0) {
    net_icmp_end_wait(&g_net.icmp);
    return -1;
  }

  for (uint32_t elapsed = 0; elapsed <= timeout_ms; ++elapsed) {
    (void)net_stack_poll();
    if (g_net.icmp.reply_ready) {
      g_net.icmp.waiting = 0;
      if (rtt_ms) {
        *rtt_ms = elapsed;
      }
      if (reply_ip) {
        *reply_ip = g_net.icmp.reply_ip;
      }
      g_net.icmp.reply_ready = 0;
      return 0;
    }
    net_stack_delay_approx_1ms();
  }

  net_icmp_end_wait(&g_net.icmp);
  return -1;
}

int net_stack_dhcp_acquire(uint32_t timeout_ms) {
  uint32_t fallback_addr = 0;
  uint32_t fallback_mask = 0;
  uint32_t fallback_gateway = 0;
  uint32_t fallback_dns = 0;
  uint32_t stage_timeout = 0;
  int had_lease = 0;
  int rc = -1;

  if (__atomic_test_and_set(&g_dhcp_busy, __ATOMIC_ACQUIRE)) {
    return -1;
  }
  g_net.dhcp_attempts++;
  if (!g_net.initialized || timeout_ms < 200u) {
    g_net.dhcp_last_error = -1;
    goto out;
  }
  if (!g_net.ready) {
    (void)net_stack_refresh_runtime();
  }
  if (!g_net.ready) {
    g_net.dhcp_last_error = -1;
    goto out;
  }
  had_lease = g_net.dhcp_lease_acquired;

  fallback_addr = g_net.ipv4.addr;
  fallback_mask = g_net.ipv4.mask;
  fallback_gateway = g_net.ipv4.gateway;
  fallback_dns = g_net.ipv4.dns;
  stage_timeout = timeout_ms / 2u;
  if (stage_timeout < 150u) {
    stage_timeout = 150u;
  }

  net_dhcp_reset(&g_net.dhcp);
  g_net.dhcp.xid =
      (0xCA500000u ^ ((uint32_t)g_net.ident_seq << 8) ^ g_net.age_ticks);
  g_net.dhcp.waiting_offer = 1;

  if (net_dhcp_send_message(&g_net.dhcp, &g_net.ipv4,
                            NET_DHCP_MSG_DISCOVER, 0u, 0u,
                            net_stack_send_service_ipv4) != 0) {
    net_dhcp_reset(&g_net.dhcp);
    g_net.dhcp_last_error = -2;
    goto out;
  }

  {
    uint32_t elapsed_ms = 0u;
    while (elapsed_ms < stage_timeout && !g_net.dhcp.offer_ready) {
      uint32_t slice_ms = stage_timeout - elapsed_ms;
      if (slice_ms > 450u) {
        slice_ms = 450u;
      }
      if (elapsed_ms > 0u) {
        (void)net_dhcp_send_message(&g_net.dhcp, &g_net.ipv4,
                                    NET_DHCP_MSG_DISCOVER, 0u, 0u,
                                    net_stack_send_service_ipv4);
      }
      (void)net_stack_wait_dhcp_stage(slice_ms, 1);
      elapsed_ms += slice_ms;
    }
  }
  if (!g_net.dhcp.offer_ready || g_net.dhcp.offered_ip == 0u ||
      g_net.dhcp.server_id == 0u) {
    net_dhcp_reset(&g_net.dhcp);
    g_net.dhcp_last_error = -3;
    goto out;
  }

  g_net.dhcp.waiting_offer = 0;
  g_net.dhcp.waiting_ack = 1;
  g_net.dhcp.ack_ready = 0;
  g_net.dhcp.nak_received = 0;
  if (net_dhcp_send_message(&g_net.dhcp, &g_net.ipv4,
                            NET_DHCP_MSG_REQUEST,
                            g_net.dhcp.offered_ip, g_net.dhcp.server_id,
                            net_stack_send_service_ipv4) != 0) {
    net_dhcp_reset(&g_net.dhcp);
    g_net.dhcp_last_error = -4;
    goto out;
  }

  {
    uint32_t elapsed_ms = 0u;
    while (elapsed_ms < stage_timeout && !g_net.dhcp.ack_ready &&
           !g_net.dhcp.nak_received) {
      uint32_t slice_ms = stage_timeout - elapsed_ms;
      if (slice_ms > 450u) {
        slice_ms = 450u;
      }
      if (elapsed_ms > 0u) {
        (void)net_dhcp_send_message(&g_net.dhcp, &g_net.ipv4,
                                    NET_DHCP_MSG_REQUEST,
                                    g_net.dhcp.offered_ip, g_net.dhcp.server_id,
                                    net_stack_send_service_ipv4);
      }
      (void)net_stack_wait_dhcp_stage(slice_ms, 0);
      elapsed_ms += slice_ms;
    }
  }
  if (!g_net.dhcp.ack_ready || g_net.dhcp.nak_received ||
      g_net.dhcp.ack_ip == 0u) {
    net_dhcp_reset(&g_net.dhcp);
    g_net.dhcp_last_error = -5;
    goto out;
  }

  {
    uint32_t mask = g_net.dhcp.subnet_mask ? g_net.dhcp.subnet_mask : fallback_mask;
    uint32_t gw = g_net.dhcp.router ? g_net.dhcp.router : fallback_gateway;
    uint32_t dns = g_net.dhcp.dns ? g_net.dhcp.dns : fallback_dns;
    uint32_t ip = g_net.dhcp.ack_ip;
    if (ip == fallback_addr && mask == fallback_mask &&
        gw == fallback_gateway && dns == fallback_dns) {
      net_dhcp_reset(&g_net.dhcp);
    } else {
      (void)net_stack_set_ipv4(ip, mask, gw, dns);
    }
  }
  if (g_net.ipv4.addr == 0u) {
    g_net.ipv4.addr = fallback_addr;
    g_net.dhcp_lease_acquired = (uint8_t)had_lease;
    g_net.dhcp_last_error = -6;
    goto out;
  }
  g_net.dhcp_lease_acquired = 1;
  g_net.dhcp_last_error = 0;
  rc = 0;
out:
  __atomic_clear(&g_dhcp_busy, __ATOMIC_RELEASE);
  return rc;
}

/* Sessão 44 (2026-05-08): tristate via signed-rc + optional out_neg_ttl.
 *   rc == 0  : positive A record. *out_ip, *out_ttl populated.
 *   rc == -1 : either (a) parseable definitive negative (NXDOMAIN /
 *              NODATA with SOA) -> *out_neg_ttl populated with the
 *              SOA-derived negative TTL; *out_ip and *out_ttl untouched;
 *              or (b) transport/timeout/malformed -> nothing populated.
 * Callers that need the (a)/(b) distinction pass a non-NULL out_neg_ttl
 * and check `*out_neg_ttl > 0` after rc == -1. Older callers still get
 * the binary 0/-1 contract by passing NULL. */
/* DNS runs over UDP, so the query or its reply can be silently dropped.
   Rather than burn the whole timeout window on a single send, resend the
   same query (unchanged query_id, so a late reply to an earlier datagram
   still matches) at this interval up to NET_DNS_MAX_RETRANSMITS times --
   mirroring the TCP SYN retransmit in net/services/socket.c. */
#define NET_DNS_RETRANSMIT_INTERVAL_MS 1000u
#define NET_DNS_MAX_RETRANSMITS 2u

int net_stack_dns_resolve(const char *hostname, uint32_t timeout_ms,
                          uint32_t *out_ip, uint32_t *out_ttl,
                          uint32_t *out_neg_ttl) {
  if (!g_net.initialized || !g_net.ready || !hostname || !out_ip ||
      timeout_ms < 100u || g_net.ipv4.addr == 0u || g_net.ipv4.dns == 0u) {
    return -1;
  }

  net_dns_reset(&g_net.dns);
  g_net.dns.waiting_reply = 1;
  g_net.dns.query_id =
      (uint16_t)(0xCA00u ^ g_net.ident_seq ^ (uint16_t)g_net.age_ticks);
  if (g_net.dns.query_id == 0u) {
    g_net.dns.query_id = 0xCA51u;
  }

  if (net_dns_send_query(&g_net.dns, &g_net.ipv4, hostname,
                         net_stack_send_service_ipv4) != 0) {
    net_dns_reset(&g_net.dns);
    return -1;
  }

  uint32_t next_retransmit_at = NET_DNS_RETRANSMIT_INTERVAL_MS;
  uint32_t retransmit_count = 0;
  for (uint32_t elapsed = 0; elapsed <= timeout_ms; ++elapsed) {
    (void)net_stack_poll();
    if (g_net.dns.response_ready) {
      if (g_net.dns.response_is_negative) {
        if (out_neg_ttl) *out_neg_ttl = g_net.dns.answer_negative_ttl;
        net_dns_reset(&g_net.dns);
        return -1;
      }
      *out_ip = g_net.dns.answer_ip;
      if (out_ttl) *out_ttl = g_net.dns.answer_ttl;
      net_dns_reset(&g_net.dns);
      return 0;
    }
    if (g_net.dns.response_failed) {
      break;
    }
    if (elapsed >= next_retransmit_at &&
        retransmit_count < NET_DNS_MAX_RETRANSMITS) {
      (void)net_dns_send_query(&g_net.dns, &g_net.ipv4, hostname,
                               net_stack_send_service_ipv4);
      retransmit_count++;
      next_retransmit_at += NET_DNS_RETRANSMIT_INTERVAL_MS;
    }
    net_stack_delay_approx_1ms();
  }

  net_dns_reset(&g_net.dns);
  return -1;
}

int net_stack_dns_resolve_aaaa(const char *hostname, uint32_t timeout_ms,
                               uint8_t out_ip6[16], uint32_t *out_ttl) {
  if (!g_net.initialized || !g_net.ready || !hostname || !out_ip6 ||
      timeout_ms < 100u || g_net.ipv4.addr == 0u || g_net.ipv4.dns == 0u)
    return -1;
  net_dns_reset(&g_net.dns);
  g_net.dns.waiting_reply = 1u;
  g_net.dns.query_id = (uint16_t)(0xCB00u ^ g_net.ident_seq ^ (uint16_t)g_net.age_ticks);
  if (g_net.dns.query_id == 0u) g_net.dns.query_id = 0xCB51u;
  if (net_dns_send_query_type(&g_net.dns, &g_net.ipv4, hostname,
                              NET_DNS_TYPE_AAAA, net_stack_send_service_ipv4) != 0) {
    net_dns_reset(&g_net.dns);
    return -1;
  }
  for (uint32_t elapsed = 0u; elapsed <= timeout_ms; ++elapsed) {
    (void)net_stack_poll();
    if (g_net.dns.response_ready) {
      if (g_net.dns.response_is_negative) { net_dns_reset(&g_net.dns); return -1; }
      net_stack_mem_copy(out_ip6, g_net.dns.answer_ip6, 16u);
      if (out_ttl) *out_ttl = g_net.dns.answer_ttl;
      net_dns_reset(&g_net.dns);
      return 0;
    }
    if (g_net.dns.response_failed) break;
    net_stack_delay_approx_1ms();
  }
  net_dns_reset(&g_net.dns);
  return -1;
}

int net_stack_dns_resolve_dualstack(const char *hostname, uint32_t timeout_ms,
                                    int prefer_v6, int *out_family,
                                    uint8_t out_ip6[16], uint32_t *out_ip4,
                                    uint32_t *out_ttl) {
  int has_v6 = 0, v6_route_ok = 0, has_v4 = 0, pick;
  uint32_t ttl6 = 0u, ttl4 = 0u, ip4 = 0u;
  uint8_t ip6[16];
  if (!hostname || !out_family) return -1;
  *out_family = 0;
  if (prefer_v6 && out_ip6 && g_net.ipv6_ready) {
    if (net_stack_dns_resolve_aaaa(hostname, timeout_ms, ip6, &ttl6) == 0) {
      has_v6 = 1;
      v6_route_ok = ipv6_route_ready(&g_net.ipv6, ip6);
    }
  }
  if (!(has_v6 && v6_route_ok) && out_ip4) {
    if (net_stack_dns_resolve(hostname, timeout_ms, &ip4, &ttl4, NULL) == 0)
      has_v4 = 1;
  }
  pick = capy_dualstack_pick(has_v6, v6_route_ok, has_v4, has_v4);
  if (pick == AF_INET6) {
    net_stack_mem_copy(out_ip6, ip6, 16u);
    if (out_ttl) *out_ttl = ttl6;
  } else if (pick == 2) {
    *out_ip4 = ip4;
    if (out_ttl) *out_ttl = ttl4;
  } else {
    return -1;
  }
  *out_family = pick;
  return 0;
}

int net_stack_driver_available(void) {
  return g_net.initialized && g_net.driver_available;
}

const char *net_stack_unavailable_reason(void) {
  if (!g_net.initialized) {
    return "stack not initialized";
  }
  if (g_net.driver_available && g_net.ready) {
    return NULL; /* available */
  }
  return g_net.unavailable_reason ? g_net.unavailable_reason : "unknown";
}

int net_stack_protocol_selftest(void) {
  if (!g_net.initialized) {
    return -1;
  }
  return net_stack_protocol_selftest_run(&g_net.ipv4, &g_net.stats,
                                         net_stack_receive_frame);
}

const char *net_driver_name(uint8_t kind) { return net_probe_kind_name(kind); }

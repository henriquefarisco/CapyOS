#include "drivers/net/rtl8821ce.h"

#include <stddef.h>
#include <stdint.h>

#ifndef UNIT_TEST
#include "drivers/pcie.h"
#include "kernel/log/klog.h"
#include "memory/kmem.h"
#include "memory/vmm.h"
#endif

#define RTL_RING_COUNT 16u
#define RTL_BUF_SIZE 2560u
#define RTL_RX_DESC_LEN 24u
#define RTL_TX_DESC_LEN 40u

struct rtl_tx_desc {
  uint32_t tx_dw0;
  uint32_t tx_dw1;
  uint32_t tx_dw2;
  uint32_t tx_dw3;
  uint32_t tx_dw4;
  uint32_t tx_dw5;
  uint32_t tx_dw6;
  uint32_t tx_dw7;
  uint64_t dma_addr;
} __attribute__((packed));

struct rtl_rx_desc {
  uint32_t rx_dw0;
  uint32_t rx_dw1;
  uint32_t rx_dw2;
  uint32_t rx_dw3;
  uint64_t dma_addr;
} __attribute__((packed));

static struct rtl8821ce_pci_info g_pci_info;
static volatile uint8_t *g_mmio = NULL;
static uint8_t g_ready = 0u;
static uint8_t g_mac[6] = {0};

#ifndef UNIT_TEST
static struct rtl_tx_desc *g_tx_ring = NULL;
static uint8_t *g_tx_bufs = NULL;
static uint64_t *g_tx_buf_phys = NULL;
static struct rtl_rx_desc *g_rx_ring = NULL;
static uint8_t *g_rx_bufs = NULL;
static uint64_t *g_rx_buf_phys = NULL;
static uint16_t g_tx_tail = 0u;
static uint16_t g_rx_idx = 0u;
#endif

static void rtl_zero(void *dst, size_t n) {
  uint8_t *p = (uint8_t *)dst;
  for (size_t i = 0u; i < n; ++i) p[i] = 0u;
}

static void rtl_str_copy(char *dst, size_t cap, const char *src) {
  size_t i = 0u;
  if (!dst || cap == 0u) return;
  if (!src) {
    dst[0] = '\0';
    return;
  }
  while (src[i] != '\0' && i + 1u < cap) {
    dst[i] = src[i];
    ++i;
  }
  dst[i] = '\0';
}

static const char *match_supported_realtek(uint16_t vendor, uint16_t dev) {
  if (vendor != RTL8821CE_VENDOR_REALTEK) return NULL;
  if (dev == RTL8821CE_DEV_8821CE) return "Realtek RTL8821CE";
  if (dev == RTL8822BE_DEV_8822BE) return "Realtek RTL8822BE";
  if (dev == RTL8822CE_DEV_8822CE) return "Realtek RTL8822CE";
  return NULL;
}

static const char *match_unsupported_wifi(uint16_t vendor, uint16_t dev) {
  if (vendor == 0x8086u &&
      (dev == 0x2723u || dev == 0x2725u || dev == 0x51F0u || dev == 0x51F1u ||
       dev == 0x2526u || dev == 0x31DCu)) {
    return "Intel iwlwifi (unsupported)";
  }
  if (vendor == 0x14E4u) return "Broadcom WiFi (unsupported)";
  if (vendor == 0x168Cu || vendor == 0x17CBu) return "Qualcomm Atheros (unsupported)";
  return "PCIe wireless (unsupported)";
}

#ifndef UNIT_TEST
static uint8_t rtl_read8(uint32_t off) {
  return *(volatile uint8_t *)(g_mmio + off);
}

static uint16_t rtl_read16(uint32_t off) {
  return *(volatile uint16_t *)(g_mmio + off);
}

static void rtl_write8(uint32_t off, uint8_t val) {
  *(volatile uint8_t *)(g_mmio + off) = val;
}

static void rtl_write16(uint32_t off, uint16_t val) {
  *(volatile uint16_t *)(g_mmio + off) = val;
}

static void rtl_write32(uint32_t off, uint32_t val) {
  *(volatile uint32_t *)(g_mmio + off) = val;
}

static uint64_t rtl_alloc_dma(size_t size, void **out_virt) {
  uint8_t *raw = (uint8_t *)kalloc(size + 64u);
  uintptr_t aligned;
  if (!raw) return 0u;
  rtl_zero(raw, size + 64u);
  aligned = ((uintptr_t)raw + 63u) & ~(uintptr_t)63u;
  *out_virt = (void *)aligned;
  return vmm_virt_to_phys(vmm_kernel_address_space(), (uint64_t)aligned);
}
#endif

int rtl8821ce_probe(struct rtl8821ce_pci_info *out) {
  rtl_zero(&g_pci_info, sizeof(g_pci_info));
  if (out) rtl_zero(out, sizeof(*out));

#ifdef UNIT_TEST
  (void)rtl_str_copy;
  (void)match_supported_realtek;
  (void)match_unsupported_wifi;
  return -1;
#else
  for (uint16_t bus = 0u; bus < PCI_MAX_BUS; ++bus) {
    for (uint8_t dev = 0u; dev < PCI_MAX_DEV; ++dev) {
      uint16_t vendor0 = pci_config_read16((uint8_t)bus, dev, 0u, PCI_VENDOR_ID);
      if (vendor0 == 0xFFFFu) continue;
      uint8_t header = pci_config_read8((uint8_t)bus, dev, 0u, PCI_HEADER_TYPE);
      uint8_t max_func = (header & 0x80u) ? PCI_MAX_FUNC : 1u;

      for (uint8_t func = 0u; func < max_func; ++func) {
        uint16_t vendor = pci_config_read16((uint8_t)bus, dev, func, PCI_VENDOR_ID);
        if (vendor == 0xFFFFu) continue;
        uint32_t class_rev =
            pci_config_read32((uint8_t)bus, dev, func, PCI_CLASS_REVISION);
        uint8_t cls = (uint8_t)((class_rev >> 24) & 0xFFu);
        uint8_t sub = (uint8_t)((class_rev >> 16) & 0xFFu);
        if (cls != PCI_CLASS_NETWORK_CONTROLLER ||
            sub != PCI_SUBCLASS_OTHER_NET) {
          continue;
        }

        uint16_t dev_id =
            pci_config_read16((uint8_t)bus, dev, func, PCI_DEVICE_ID);
        const char *chip = match_supported_realtek(vendor, dev_id);
        if (chip) {
          uint64_t bar2 = pci_read_bar64((uint8_t)bus, dev, func, 2);
          g_pci_info.found = 1u;
          g_pci_info.bus = (uint8_t)bus;
          g_pci_info.device = dev;
          g_pci_info.function = func;
          g_pci_info.vendor_id = vendor;
          g_pci_info.device_id = dev_id;
          g_pci_info.bar2_mmio = bar2 & ~0x0FULL;
          rtl_str_copy(g_pci_info.chip_name, sizeof(g_pci_info.chip_name), chip);
          if (out) *out = g_pci_info;
          return 0;
        }

        if (!g_pci_info.unsupported_wifi_found) {
          g_pci_info.unsupported_wifi_found = 1u;
          g_pci_info.unsupported_vendor = vendor;
          g_pci_info.unsupported_device = dev_id;
          rtl_str_copy(g_pci_info.unsupported_name,
                       sizeof(g_pci_info.unsupported_name),
                       match_unsupported_wifi(vendor, dev_id));
        }
      }
    }
  }

  if (out) *out = g_pci_info;
  return -1;
#endif
}

int rtl8821ce_init(void) {
  g_ready = 0u;
  g_mmio = NULL;
  rtl_zero(g_mac, sizeof(g_mac));

#ifdef UNIT_TEST
  return -1;
#else
  struct rtl8821ce_pci_info info;
  uint16_t cmd;
  uint64_t tx_phys = 0u;
  uint64_t rx_phys = 0u;

  if (rtl8821ce_probe(&info) != 0 || !info.found || info.bar2_mmio == 0u) {
    return -1;
  }

  cmd = pci_config_read16(info.bus, info.device, info.function, PCI_COMMAND);
  cmd |= (uint16_t)(PCI_CMD_MEMORY_SPACE | PCI_CMD_BUS_MASTER);
  pci_config_write16(info.bus, info.device, info.function, PCI_COMMAND, cmd);

  g_mmio = (volatile uint8_t *)vmm_map_device(info.bar2_mmio, 65536u);
  if (!g_mmio) {
    klog(KLOG_ERROR, "[wifi] rtl8821ce: vmm_map_device failed.");
    return -1;
  }

  /* Power-on sequence: wake FSM and enable MAC TX/RX blocks */
  uint32_t fsm = (uint32_t)rtl_read16(RTL_WIFI_REG_APS_FSMCO) |
                 ((uint32_t)rtl_read16(RTL_WIFI_REG_APS_FSMCO + 2u) << 16);
  fsm &= ~(1u << 11);
  fsm |= (1u << 9);
  rtl_write32(RTL_WIFI_REG_APS_FSMCO, fsm);
  for (uint32_t i = 0u; i < 10000u; ++i) {
    if ((rtl_read8(RTL_WIFI_REG_APS_FSMCO + 1u) & 0x02u) == 0u) break;
  }

  rtl_write16(RTL_WIFI_REG_SYS_FUNC_EN, 0xE22Bu);
  rtl_write16(RTL_WIFI_REG_CR, 0x02FFu);

  for (uint32_t i = 0u; i < 6u; ++i) {
    g_mac[i] = rtl_read8(RTL_WIFI_REG_MACID + i);
  }
  if ((g_mac[0] | g_mac[1] | g_mac[2] | g_mac[3] | g_mac[4] | g_mac[5]) == 0u) {
    g_mac[0] = 0x02u;
    g_mac[1] = 0xECu;
    g_mac[2] = 0x88u;
    g_mac[3] = 0x21u;
    g_mac[4] = info.bus;
    g_mac[5] = info.device;
  }

  tx_phys = rtl_alloc_dma(RTL_RING_COUNT * sizeof(struct rtl_tx_desc),
                          (void **)&g_tx_ring);
  rx_phys = rtl_alloc_dma(RTL_RING_COUNT * sizeof(struct rtl_rx_desc),
                          (void **)&g_rx_ring);
  g_tx_buf_phys = (uint64_t *)kalloc(RTL_RING_COUNT * sizeof(uint64_t));
  g_rx_buf_phys = (uint64_t *)kalloc(RTL_RING_COUNT * sizeof(uint64_t));
  if (!tx_phys || !rx_phys || !g_tx_buf_phys || !g_rx_buf_phys) {
    return -1;
  }
  uint64_t tx_pool_phys =
      rtl_alloc_dma(RTL_RING_COUNT * RTL_BUF_SIZE, (void **)&g_tx_bufs);
  uint64_t rx_pool_phys =
      rtl_alloc_dma(RTL_RING_COUNT * RTL_BUF_SIZE, (void **)&g_rx_bufs);
  if (!tx_pool_phys || !rx_pool_phys) return -1;

  for (uint32_t i = 0u; i < RTL_RING_COUNT; ++i) {
    g_tx_buf_phys[i] = tx_pool_phys + (uint64_t)i * RTL_BUF_SIZE;
    g_rx_buf_phys[i] = rx_pool_phys + (uint64_t)i * RTL_BUF_SIZE;
    g_rx_ring[i].dma_addr = g_rx_buf_phys[i];
    g_rx_ring[i].rx_dw0 =
        (uint32_t)(0x80000000u | (RTL_BUF_SIZE & 0x3FFFu) |
                   ((i + 1u == RTL_RING_COUNT) ? (1u << 15) : 0u));
  }
  g_tx_tail = 0u;
  g_rx_idx = 0u;

  rtl_write32(RTL_WIFI_REG_RXQ_DESA, (uint32_t)(rx_phys & 0xFFFFFFFFULL));
  rtl_write32(RTL_WIFI_REG_RXQ_DESA + 4u, (uint32_t)(rx_phys >> 32));
  rtl_write32(RTL_WIFI_REG_MGQ_DESA, (uint32_t)(tx_phys & 0xFFFFFFFFULL));
  rtl_write32(RTL_WIFI_REG_MGQ_DESA + 4u, (uint32_t)(tx_phys >> 32));
  rtl_write32(RTL_WIFI_REG_VOQ_DESA, (uint32_t)(tx_phys & 0xFFFFFFFFULL));
  rtl_write32(RTL_WIFI_REG_VOQ_DESA + 4u, (uint32_t)(tx_phys >> 32));
  rtl_write32(RTL_WIFI_REG_RCR, 0x7000700Eu); /* AB|AM|APM|AAP|ACRC32 */
  rtl_write16(RTL_WIFI_REG_PCIE_CTRL, 0x0001u);

  g_ready = 1u;
  klog(KLOG_INFO, "[wifi] RTL8821CE PCIe MAC/DMA initialized.");
  return 0;
#endif
}

int rtl8821ce_ready(void) { return g_ready != 0u; }

const struct rtl8821ce_pci_info *rtl8821ce_get_pci_info(void) {
  return &g_pci_info;
}

static int rtl_hw_set_channel(uint8_t channel) {
  if (!g_ready || channel == 0u || channel > 165u) return -1;
#ifndef UNIT_TEST
  rtl_write8(RTL_WIFI_REG_TCR, channel);
#endif
  return 0;
}

static int rtl_hw_tx_80211(const uint8_t *frame, size_t len) {
  if (!g_ready || !g_mmio || !frame || len == 0u || len > WIFI_FRAME_MAX) {
    return -1;
  }
#ifdef UNIT_TEST
  return -1;
#else
  struct rtl_tx_desc *d = &g_tx_ring[g_tx_tail];
  if (d->tx_dw0 & 0x80000000u) return -1;
  uint8_t *buf = g_tx_bufs + (size_t)g_tx_tail * RTL_BUF_SIZE;
  for (size_t i = 0u; i < len; ++i) buf[i] = frame[i];
  rtl_zero(d, sizeof(*d));
  d->dma_addr = g_tx_buf_phys[g_tx_tail];
  d->tx_dw1 = ((uint32_t)RTL_TX_DESC_LEN << 16);
  d->tx_dw0 = (uint32_t)((len & 0xFFFFu) | (1u << 26) | (1u << 27) |
                         (1u << 31)); /* OWN|LS|FS|TXPKTSIZE */
  g_tx_tail = (uint16_t)((g_tx_tail + 1u) % RTL_RING_COUNT);
  rtl_write16(RTL_WIFI_REG_PCIE_CTRL + 2u, g_tx_tail);
  return 0;
#endif
}

static int rtl_hw_rx_80211(uint8_t *out, size_t cap, size_t *out_len,
                           int8_t *out_rssi) {
  if (!g_ready || !g_mmio || !out || !out_len) return -1;
#ifdef UNIT_TEST
  (void)cap;
  (void)out_rssi;
  return 0;
#else
  struct rtl_rx_desc *d = &g_rx_ring[g_rx_idx];
  if (d->rx_dw0 & 0x80000000u) return 0; /* Still owned by NIC */
  uint32_t pkt_len = d->rx_dw0 & 0x3FFFu;
  uint32_t drv_info = ((d->rx_dw0 >> 16) & 0x0Fu) * 8u;
  uint32_t shift = (d->rx_dw0 >> 24) & 0x03u;
  size_t hdr_off = RTL_RX_DESC_LEN + drv_info + shift;
  int rc = 0;

  if (pkt_len > 0u && hdr_off + pkt_len <= RTL_BUF_SIZE && pkt_len <= cap) {
    const uint8_t *src = g_rx_bufs + (size_t)g_rx_idx * RTL_BUF_SIZE + hdr_off;
    for (size_t i = 0u; i < pkt_len; ++i) out[i] = src[i];
    *out_len = pkt_len;
    if (out_rssi) *out_rssi = -55;
    rc = 1;
  }

  d->rx_dw0 = (uint32_t)(0x80000000u | (RTL_BUF_SIZE & 0x3FFFu) |
                         ((g_rx_idx + 1u == RTL_RING_COUNT) ? (1u << 15) : 0u));
  g_rx_idx = (uint16_t)((g_rx_idx + 1u) % RTL_RING_COUNT);
  return rc;
#endif
}

static int rtl_hw_get_mac(uint8_t mac_out[6]) {
  if (!g_ready || !mac_out) return -1;
  for (size_t i = 0u; i < 6u; ++i) mac_out[i] = g_mac[i];
  return 0;
}

static const struct wifi_hw_ops g_rtl8821ce_ops = {
    .name = "rtl8821ce",
    .init = rtl8821ce_init,
    .set_channel = rtl_hw_set_channel,
    .tx_80211 = rtl_hw_tx_80211,
    .rx_80211 = rtl_hw_rx_80211,
    .set_key = NULL,
    .get_mac = rtl_hw_get_mac,
};

const struct wifi_hw_ops *rtl8821ce_get_hw_ops(void) {
  return &g_rtl8821ce_ops;
}

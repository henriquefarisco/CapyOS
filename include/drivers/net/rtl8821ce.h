#ifndef DRIVERS_NET_RTL8821CE_H
#define DRIVERS_NET_RTL8821CE_H

#include "net/wifi.h"

#include <stdint.h>

#define RTL8821CE_VENDOR_REALTEK 0x10ECu
#define RTL8821CE_DEV_8821CE 0xC821u
#define RTL8822BE_DEV_8822BE 0xB822u
#define RTL8822CE_DEV_8822CE 0xC822u

#define RTL_WIFI_REG_SYS_FUNC_EN 0x0002u
#define RTL_WIFI_REG_APS_FSMCO 0x0004u
#define RTL_WIFI_REG_CR 0x0100u
#define RTL_WIFI_REG_PCIE_CTRL 0x0300u
#define RTL_WIFI_REG_MGQ_DESA 0x0318u
#define RTL_WIFI_REG_VOQ_DESA 0x0320u
#define RTL_WIFI_REG_RXQ_DESA 0x0340u
#define RTL_WIFI_REG_TCR 0x0604u
#define RTL_WIFI_REG_RCR 0x0608u
#define RTL_WIFI_REG_MACID 0x0610u

#define PCI_CLASS_NETWORK_CONTROLLER 0x02u
#define PCI_SUBCLASS_OTHER_NET 0x80u

struct rtl8821ce_pci_info {
  uint8_t found;
  uint8_t unsupported_wifi_found;
  uint8_t bus;
  uint8_t device;
  uint8_t function;
  uint16_t vendor_id;
  uint16_t device_id;
  uint16_t unsupported_vendor;
  uint16_t unsupported_device;
  uint64_t bar2_mmio;
  char chip_name[32];
  char unsupported_name[32];
};

int rtl8821ce_probe(struct rtl8821ce_pci_info *out);
int rtl8821ce_init(void);
int rtl8821ce_ready(void);
const struct wifi_hw_ops *rtl8821ce_get_hw_ops(void);
const struct rtl8821ce_pci_info *rtl8821ce_get_pci_info(void);

#endif /* DRIVERS_NET_RTL8821CE_H */

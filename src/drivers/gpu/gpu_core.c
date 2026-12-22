#include "drivers/gpu/gpu_core.h"
#include "drivers/gpu/virtio_gpu.h"
#include "drivers/gpu/vmware_svga.h"
#include "drivers/pcie.h"
#include "kernel/log/klog.h"
#include "memory/vmm.h"
#include <stddef.h>

#define VBE_DISPI_IOPORT_INDEX 0x01CEu
#define VBE_DISPI_IOPORT_DATA  0x01CFu
#define VBE_DISPI_INDEX_ID     0x00u
#define VBE_DISPI_INDEX_XRES   0x01u
#define VBE_DISPI_INDEX_YRES   0x02u
#define VBE_DISPI_INDEX_BPP    0x03u
#define VBE_DISPI_INDEX_ENABLE 0x04u
#define VBE_DISPI_INDEX_VIRT_W 0x06u
#define VBE_DISPI_INDEX_VIRT_H 0x07u
#define VBE_DISPI_INDEX_X_OFF  0x08u
#define VBE_DISPI_INDEX_Y_OFF  0x09u
#define VBE_DISPI_ENABLED      0x01u
#define VBE_DISPI_LFB_ENABLED  0x40u
#define BOCHS_VBE_MAP_BYTES    (16u * 1024u * 1024u)

static struct gpu_device g_gpu;
static int g_gpu_detected = 0;
static uint32_t *g_bochs_fb_map = NULL;

static void gpu_memset(void *d, int v, size_t n) {
  uint8_t *p = (uint8_t *)d; for (size_t i = 0; i < n; i++) p[i] = (uint8_t)v;
}

static inline uint32_t pci_read32(uint8_t bus, uint8_t dev, uint8_t func, uint8_t off) {
  uint32_t addr = (1u << 31) | ((uint32_t)bus << 16) | ((uint32_t)dev << 11) |
                  ((uint32_t)func << 8) | (off & 0xFC);
  __asm__ volatile("outl %0, %1" : : "a"(addr), "Nd"((uint16_t)0xCF8));
  uint32_t val;
  __asm__ volatile("inl %1, %0" : "=a"(val) : "Nd"((uint16_t)0xCFC));
  return val;
}

static inline void vbe_write(uint16_t reg, uint16_t val) {
  __asm__ volatile("outw %0, %1"
                   :
                   : "a"(reg), "Nd"((uint16_t)VBE_DISPI_IOPORT_INDEX));
  __asm__ volatile("outw %0, %1"
                   :
                   : "a"(val), "Nd"((uint16_t)VBE_DISPI_IOPORT_DATA));
}

static inline uint16_t vbe_read(uint16_t reg) {
  uint16_t val;
  __asm__ volatile("outw %0, %1"
                   :
                   : "a"(reg), "Nd"((uint16_t)VBE_DISPI_IOPORT_INDEX));
  __asm__ volatile("inw %1, %0"
                   : "=a"(val)
                   : "Nd"((uint16_t)VBE_DISPI_IOPORT_DATA));
  return val;
}

void gpu_init(void) {
  gpu_memset(&g_gpu, 0, sizeof(g_gpu));
  g_gpu.driver = GPU_DRIVER_UEFI_GOP;
  g_gpu_detected = 0;
}

int gpu_detect(void) {
  for (uint16_t bus = 0; bus < 256; bus++) {
    for (uint8_t dev = 0; dev < 32; dev++) {
      for (uint8_t func = 0; func < 8; func++) {
        uint32_t id = pci_read32((uint8_t)bus, dev, func, 0);
        if (id == 0xFFFFFFFF) continue;

        uint32_t class_reg = pci_read32((uint8_t)bus, dev, func, 0x08);
        uint8_t class_code = (uint8_t)(class_reg >> 24);

        if (class_code != 0x03) continue; /* Display controller */

        uint16_t vendor = (uint16_t)(id & 0xFFFF);
        uint16_t device = (uint16_t)(id >> 16);

        g_gpu.vendor_id = vendor;
        g_gpu.device_id = device;
        g_gpu.bus = (uint8_t)bus;
        g_gpu.dev = dev;
        g_gpu.func = func;
        g_gpu.detected = 1;

        uint32_t bar0 = pci_read32((uint8_t)bus, dev, func, 0x10);
        g_gpu.bar0 = (uint64_t)(bar0 & 0xFFFFFFF0);

        if (vendor == GPU_VENDOR_NVIDIA) {
          g_gpu.driver = GPU_DRIVER_NOUVEAU;
          klog(KLOG_INFO, "[gpu] NVIDIA GPU detected.");
          klog_hex(KLOG_INFO, "[gpu] Device ID: 0x", device);
        } else if (vendor == GPU_VENDOR_AMD) {
          klog(KLOG_INFO, "[gpu] AMD GPU detected.");
        } else if (vendor == GPU_VENDOR_INTEL) {
          klog(KLOG_INFO, "[gpu] Intel GPU detected.");
        } else if (vendor == 0x1AF4u && device == 0x1050u) {
          g_gpu.driver = GPU_DRIVER_VIRTIO_2D;
          klog(KLOG_INFO, "[gpu] VirtIO-GPU 2D detected.");
        } else if (vendor == 0x15ADu && device == 0x0405u) {
          g_gpu.driver = GPU_DRIVER_VMWARE_SVGA;
          klog(KLOG_INFO, "[gpu] VMware SVGA II detected.");
        } else if (vendor == 0x1234u && device == 0x1111u) {
          g_gpu.driver = GPU_DRIVER_GENERIC_VBE;
          klog(KLOG_INFO, "[gpu] Bochs/QEMU VBE display detected.");
        } else {
          klog(KLOG_INFO, "[gpu] Unknown GPU vendor detected.");
        }

        klog_hex(KLOG_INFO, "[gpu] BAR0: 0x", g_gpu.bar0);
        g_gpu_detected = 1;
        return 1;
      }
    }
  }
  klog(KLOG_INFO, "[gpu] No discrete GPU found, using UEFI GOP framebuffer.");
  return 0;
}

int gpu_set_mode(uint32_t width, uint32_t height, uint32_t bpp) {
  /* For now, mode setting is only via UEFI GOP (already set by loader).
   * Nouveau mode setting would program CRTC/encoder/connector here. */
  g_gpu.current_mode.width = width;
  g_gpu.current_mode.height = height;
  g_gpu.current_mode.bpp = bpp;
  return 0;
}

void gpu_get_info(struct gpu_info *out) {
  if (!out) return;
  gpu_memset(out, 0, sizeof(*out));
  out->device = g_gpu;
  out->mode_count = 1;
  out->modes[0] = g_gpu.current_mode;
}

uint32_t *gpu_get_framebuffer(void) {
  return g_gpu.framebuffer;
}

int gpu_is_nvidia(void) {
  return (g_gpu_detected && g_gpu.vendor_id == GPU_VENDOR_NVIDIA) ? 1 : 0;
}

int gpu_bochs_vbe_available(void) {
  if (!g_gpu_detected || g_gpu.driver != GPU_DRIVER_GENERIC_VBE ||
      g_gpu.bar0 == 0u) {
    return 0;
  }
  uint16_t id = vbe_read(VBE_DISPI_INDEX_ID);
  return (id >= 0xB0C0u && id <= 0xB0C6u) ? 1 : 0;
}

int gpu_bochs_vbe_set_mode(uint32_t width, uint32_t height,
                           uint32_t **out_fb, uint32_t *out_pitch) {
  if (!gpu_bochs_vbe_available()) return -1;
  if (width < 640u || width > 1920u || height < 480u || height > 1200u) {
    return -1;
  }
  if ((uint64_t)width * (uint64_t)height * 4u > (uint64_t)BOCHS_VBE_MAP_BYTES) {
    return -1;
  }
  if (!g_bochs_fb_map) {
    g_bochs_fb_map = (uint32_t *)vmm_map_device(g_gpu.bar0, BOCHS_VBE_MAP_BYTES);
    if (!g_bochs_fb_map) return -1;
  }

  vbe_write(VBE_DISPI_INDEX_ENABLE, 0u);
  vbe_write(VBE_DISPI_INDEX_XRES, (uint16_t)width);
  vbe_write(VBE_DISPI_INDEX_YRES, (uint16_t)height);
  vbe_write(VBE_DISPI_INDEX_VIRT_W, (uint16_t)width);
  vbe_write(VBE_DISPI_INDEX_VIRT_H, (uint16_t)height);
  vbe_write(VBE_DISPI_INDEX_BPP, 32u);
  vbe_write(VBE_DISPI_INDEX_X_OFF, 0u);
  vbe_write(VBE_DISPI_INDEX_Y_OFF, 0u);
  vbe_write(VBE_DISPI_INDEX_ENABLE,
            (uint16_t)(VBE_DISPI_ENABLED | VBE_DISPI_LFB_ENABLED));

  g_gpu.framebuffer = g_bochs_fb_map;
  g_gpu.current_mode.width = width;
  g_gpu.current_mode.height = height;
  g_gpu.current_mode.bpp = 32u;
  g_gpu.current_mode.pitch = width * 4u;
  if (out_fb) *out_fb = g_bochs_fb_map;
  if (out_pitch) *out_pitch = width * 4u;
  return 0;
}

const char *gpu_driver_name(void) {
  if (virtio_gpu_is_active()) return "virtio-gpu-2d";
  if (vmware_svga_is_available() || vmware_svga_is_active()) return "vmware-svga";
  if (gpu_bochs_vbe_available()) return "bochs-vbe";
  switch (g_gpu.driver) {
    case GPU_DRIVER_NOUVEAU: return "nouveau";
    case GPU_DRIVER_UEFI_GOP: return "uefi-gop";
    case GPU_DRIVER_GENERIC_VBE: return "bochs-vbe";
    case GPU_DRIVER_VIRTIO_2D: return "virtio-gpu-2d";
    case GPU_DRIVER_VMWARE_SVGA: return "vmware-svga";
    default: return "none";
  }
}

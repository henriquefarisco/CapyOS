#include "drivers/gpu/virtio_gpu.h"
#include "arch/x86_64/timebase.h"
#include "drivers/pcie.h"
#include "kernel/log/klog.h"
#include "kernel/media_stream_abi.h"
#include "memory/kmem.h"
#include "memory/pmm.h"
#include "memory/vmm.h"
#include "util/kstring.h"

#include <stddef.h>

#define VIRTIO_VENDOR_ID           0x1AF4u
#define VIRTIO_GPU_DEVICE_ID       0x1050u

#define PCI_CAPABILITY_LIST        0x34u
#define PCI_STATUS_CAP_LIST        0x10u
#define PCI_CAP_ID_VNDR            0x09u

#define VIRTIO_PCI_CAP_COMMON_CFG  1u
#define VIRTIO_PCI_CAP_NOTIFY_CFG  2u
#define VIRTIO_PCI_CAP_ISR_CFG     3u
#define VIRTIO_PCI_CAP_DEVICE_CFG  4u

#define VIRTIO_STATUS_ACK          0x01u
#define VIRTIO_STATUS_DRIVER       0x02u
#define VIRTIO_STATUS_DRIVER_OK    0x04u
#define VIRTIO_STATUS_FEATURES_OK  0x08u

#define VIRTIO_GPU_CMD_GET_DISPLAY_INFO        0x0100u
#define VIRTIO_GPU_CMD_RESOURCE_CREATE_2D      0x0101u
#define VIRTIO_GPU_CMD_RESOURCE_UNREF          0x0102u
#define VIRTIO_GPU_CMD_SET_SCANOUT             0x0103u
#define VIRTIO_GPU_CMD_RESOURCE_FLUSH          0x0104u
#define VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D     0x0105u
#define VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING 0x0106u
#define VIRTIO_GPU_CMD_RESOURCE_DETACH_BACKING 0x0107u

#define VIRTIO_GPU_RESP_OK_NODATA              0x1100u
#define VIRTIO_GPU_RESP_OK_DISPLAY_INFO        0x1101u

#define VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM       2u

#define VGPU_QSIZE 16u
#define VRING_DESC_F_NEXT  1u
#define VRING_DESC_F_WRITE 2u
#define VGPU_RESOURCE_ID   1u

struct vring_desc {
  uint64_t addr;
  uint32_t len;
  uint16_t flags;
  uint16_t next;
} __attribute__((packed));

struct vring_avail {
  uint16_t flags;
  uint16_t idx;
  uint16_t ring[VGPU_QSIZE];
} __attribute__((packed));

struct vring_used_elem {
  uint32_t id;
  uint32_t len;
} __attribute__((packed));

struct vring_used {
  uint16_t flags;
  uint16_t idx;
  struct vring_used_elem ring[VGPU_QSIZE];
} __attribute__((packed));

struct vgpu_ctrl_hdr {
  uint32_t type;
  uint32_t flags;
  uint64_t fence_id;
  uint32_t ctx_id;
  uint8_t  ring_idx;
  uint8_t  padding[3];
} __attribute__((packed));

struct vgpu_rect {
  uint32_t x;
  uint32_t y;
  uint32_t width;
  uint32_t height;
} __attribute__((packed));

struct vgpu_display_one {
  struct vgpu_rect r;
  uint32_t enabled;
  uint32_t flags;
} __attribute__((packed));

struct vgpu_resp_display_info {
  struct vgpu_ctrl_hdr hdr;
  struct vgpu_display_one pmodes[16];
} __attribute__((packed));

struct vgpu_res_create_2d {
  struct vgpu_ctrl_hdr hdr;
  uint32_t resource_id;
  uint32_t format;
  uint32_t width;
  uint32_t height;
} __attribute__((packed));

struct vgpu_mem_entry {
  uint64_t addr;
  uint32_t length;
  uint32_t padding;
} __attribute__((packed));

struct vgpu_res_attach_backing {
  struct vgpu_ctrl_hdr hdr;
  uint32_t resource_id;
  uint32_t nr_entries;
  struct vgpu_mem_entry entry;
} __attribute__((packed));

struct vgpu_set_scanout {
  struct vgpu_ctrl_hdr hdr;
  struct vgpu_rect r;
  uint32_t scanout_id;
  uint32_t resource_id;
} __attribute__((packed));

struct vgpu_transfer_to_host_2d {
  struct vgpu_ctrl_hdr hdr;
  struct vgpu_rect r;
  uint64_t offset;
  uint32_t resource_id;
  uint32_t padding;
} __attribute__((packed));

struct vgpu_res_detach_backing {
  struct vgpu_ctrl_hdr hdr;
  uint32_t resource_id;
  uint32_t padding;
} __attribute__((packed));

struct vgpu_res_unref {
  struct vgpu_ctrl_hdr hdr;
  uint32_t resource_id;
  uint32_t padding;
} __attribute__((packed));

struct vgpu_resource_flush {
  struct vgpu_ctrl_hdr hdr;
  struct vgpu_rect r;
  uint32_t resource_id;
  uint32_t padding;
} __attribute__((packed));

struct virtio_gpu_state {
  int active;
  uint8_t bus;
  uint8_t dev;
  uint8_t func;
  volatile uint8_t *common_cfg;
  volatile uint8_t *notify_base;
  uint32_t notify_mult;
  uint16_t ctrl_notify_off;
  uint16_t queue_sz;

  struct vring_desc *desc;
  struct vring_avail *avail;
  struct vring_used *used;
  uint64_t q_phys;
  size_t q_pages;
  uint16_t last_used;

  uint8_t *cmd_page;
  uint8_t *resp_page;
  uint64_t cmd_phys;

  uint32_t *backing;
  uint64_t backing_phys;
  size_t backing_pages;
  uint32_t width;
  uint32_t height;
  uint32_t resource_id;
  struct capy_surface_slot slot;
};

static struct virtio_gpu_state g_vgpu;

static void vgpu_zero(void *dst, size_t len) {
  kmemzero(dst, len);
}

static inline uint32_t mmio_r32(volatile uint8_t *base, uint32_t off) {
  return *(volatile uint32_t *)(base + off);
}
static inline uint16_t mmio_r16(volatile uint8_t *base, uint32_t off) {
  return *(volatile uint16_t *)(base + off);
}
static inline uint8_t mmio_r8(volatile uint8_t *base, uint32_t off) {
  return *(volatile uint8_t *)(base + off);
}
static inline void mmio_w32(volatile uint8_t *base, uint32_t off, uint32_t v) {
  *(volatile uint32_t *)(base + off) = v;
}
static inline void mmio_w16(volatile uint8_t *base, uint32_t off, uint16_t v) {
  *(volatile uint16_t *)(base + off) = v;
}
static inline void mmio_w8(volatile uint8_t *base, uint32_t off, uint8_t v) {
  *(volatile uint8_t *)(base + off) = v;
}
static inline void mmio_w64(volatile uint8_t *base, uint32_t off, uint64_t v) {
  mmio_w32(base, off, (uint32_t)(v & 0xFFFFFFFFu));
  mmio_w32(base, off + 4u, (uint32_t)(v >> 32));
}

static int find_virtio_gpu_pci(uint8_t *ob, uint8_t *od, uint8_t *of) {
  for (uint16_t bus = 0u; bus < PCI_MAX_BUS; ++bus) {
    for (uint8_t dev = 0u; dev < PCI_MAX_DEV; ++dev) {
      for (uint8_t func = 0u; func < PCI_MAX_FUNC; ++func) {
        uint32_t id = pci_config_read32((uint8_t)bus, dev, func, 0u);
        if (id == 0xFFFFFFFFu) continue;
        uint16_t ven = (uint16_t)(id & 0xFFFFu);
        uint16_t devid = (uint16_t)(id >> 16);
        if (ven == VIRTIO_VENDOR_ID && devid == VIRTIO_GPU_DEVICE_ID) {
          *ob = (uint8_t)bus;
          *od = dev;
          *of = func;
          return 1;
        }
      }
    }
  }
  return 0;
}

static int submit_ctrl_sync(const void *req, uint32_t req_len,
                            uint32_t resp_len) {
  if (!g_vgpu.desc || !g_vgpu.avail || !g_vgpu.used || !g_vgpu.notify_base)
    return -1;
  if (req_len > 2048u || resp_len > 2048u) return -1;

  kmemcpy(g_vgpu.cmd_page, req, req_len);
  vgpu_zero(g_vgpu.resp_page, resp_len);

  g_vgpu.desc[0].addr = g_vgpu.cmd_phys;
  g_vgpu.desc[0].len = req_len;
  g_vgpu.desc[0].flags = VRING_DESC_F_NEXT;
  g_vgpu.desc[0].next = 1u;

  g_vgpu.desc[1].addr = g_vgpu.cmd_phys + 2048u;
  g_vgpu.desc[1].len = resp_len;
  g_vgpu.desc[1].flags = VRING_DESC_F_WRITE;
  g_vgpu.desc[1].next = 0u;

  uint16_t avail_slot = g_vgpu.avail->idx % g_vgpu.queue_sz;
  g_vgpu.avail->ring[avail_slot] = 0u;
  __asm__ volatile("mfence" ::: "memory");
  g_vgpu.avail->idx++;
  __asm__ volatile("mfence" ::: "memory");

  mmio_w16(g_vgpu.notify_base,
           (uint32_t)g_vgpu.ctrl_notify_off * g_vgpu.notify_mult, 0u);

  uint64_t t0 = x64_timebase_now_us();
  while (g_vgpu.used->idx == g_vgpu.last_used) {
    __asm__ volatile("pause" ::: "memory");
    if (x64_timebase_now_us() - t0 > 50000u) {
      klog(KLOG_WARN, "[virtio-gpu] controlq timeout; falling back to GOP.");
      g_vgpu.active = 0;
      return -1;
    }
  }
  g_vgpu.last_used = g_vgpu.used->idx;
  return 0;
}

static int submit_ctrl_pair_sync(const void *req1, uint32_t req1_len,
                                 uint32_t resp1_len, const void *req2,
                                 uint32_t req2_len, uint32_t resp2_len) {
  if (!g_vgpu.desc || !g_vgpu.avail || !g_vgpu.used || !g_vgpu.notify_base)
    return -1;
  if (req1_len > 1024u || resp1_len > 1024u || req2_len > 1024u ||
      resp2_len > 1024u) {
    return -1;
  }

  kmemcpy(g_vgpu.cmd_page, req1, req1_len);
  vgpu_zero(g_vgpu.cmd_page + 1024u, resp1_len);
  kmemcpy(g_vgpu.cmd_page + 2048u, req2, req2_len);
  vgpu_zero(g_vgpu.cmd_page + 3072u, resp2_len);

  g_vgpu.desc[0].addr = g_vgpu.cmd_phys;
  g_vgpu.desc[0].len = req1_len;
  g_vgpu.desc[0].flags = VRING_DESC_F_NEXT;
  g_vgpu.desc[0].next = 1u;

  g_vgpu.desc[1].addr = g_vgpu.cmd_phys + 1024u;
  g_vgpu.desc[1].len = resp1_len;
  g_vgpu.desc[1].flags = VRING_DESC_F_WRITE;
  g_vgpu.desc[1].next = 0u;

  g_vgpu.desc[2].addr = g_vgpu.cmd_phys + 2048u;
  g_vgpu.desc[2].len = req2_len;
  g_vgpu.desc[2].flags = VRING_DESC_F_NEXT;
  g_vgpu.desc[2].next = 3u;

  g_vgpu.desc[3].addr = g_vgpu.cmd_phys + 3072u;
  g_vgpu.desc[3].len = resp2_len;
  g_vgpu.desc[3].flags = VRING_DESC_F_WRITE;
  g_vgpu.desc[3].next = 0u;

  uint16_t slot0 = g_vgpu.avail->idx % g_vgpu.queue_sz;
  uint16_t slot1 = (uint16_t)(g_vgpu.avail->idx + 1u) % g_vgpu.queue_sz;
  g_vgpu.avail->ring[slot0] = 0u;
  g_vgpu.avail->ring[slot1] = 2u;
  __asm__ volatile("mfence" ::: "memory");
  g_vgpu.avail->idx += 2u;
  __asm__ volatile("mfence" ::: "memory");

  mmio_w16(g_vgpu.notify_base,
           (uint32_t)g_vgpu.ctrl_notify_off * g_vgpu.notify_mult, 0u);

  uint64_t t0 = x64_timebase_now_us();
  while ((uint16_t)(g_vgpu.used->idx - g_vgpu.last_used) < 2u) {
    __asm__ volatile("pause" ::: "memory");
    if (x64_timebase_now_us() - t0 > 50000u) {
      klog(KLOG_WARN, "[virtio-gpu] controlq timeout; falling back to GOP.");
      g_vgpu.active = 0;
      return -1;
    }
  }
  g_vgpu.last_used = g_vgpu.used->idx;
  return 0;
}

int virtio_gpu_init(uint32_t target_w, uint32_t target_h) {
  vgpu_zero(&g_vgpu, sizeof(g_vgpu));
  if (target_w == 0u || target_h == 0u) return -1;

  uint8_t bus = 0u, dev = 0u, func = 0u;
  if (!find_virtio_gpu_pci(&bus, &dev, &func)) {
    return -1;
  }
  g_vgpu.bus = bus;
  g_vgpu.dev = dev;
  g_vgpu.func = func;

  uint16_t cmd = pci_config_read16(bus, dev, func, PCI_COMMAND);
  cmd |= (uint16_t)(PCI_CMD_MEMORY_SPACE | PCI_CMD_BUS_MASTER |
                    PCI_CMD_INT_DISABLE);
  pci_config_write16(bus, dev, func, PCI_COMMAND, cmd);

  uint16_t st = pci_config_read16(bus, dev, func, PCI_STATUS);
  if (!(st & PCI_STATUS_CAP_LIST)) return -1;

  uint8_t cap_ptr = pci_config_read8(bus, dev, func, PCI_CAPABILITY_LIST);
  volatile uint8_t *mapped_bars[6] = {NULL};

  for (int hops = 0; hops < 48 && cap_ptr >= 0x40u; ++hops) {
    uint8_t cap_id = pci_config_read8(bus, dev, func, cap_ptr);
    uint8_t next = pci_config_read8(bus, dev, func, (uint8_t)(cap_ptr + 1u));
    if (cap_id == PCI_CAP_ID_VNDR) {
      uint8_t cfg_type = pci_config_read8(bus, dev, func, (uint8_t)(cap_ptr + 3u));
      uint8_t bar_idx = pci_config_read8(bus, dev, func, (uint8_t)(cap_ptr + 4u));
      uint32_t offset = pci_config_read32(bus, dev, func, (uint8_t)(cap_ptr + 8u));
      uint32_t len = pci_config_read32(bus, dev, func, (uint8_t)(cap_ptr + 12u));
      if (bar_idx < 6u) {
        if (!mapped_bars[bar_idx]) {
          uint64_t phys = pci_read_bar64(bus, dev, func, (int)bar_idx);
          if (phys != 0u) {
            size_t map_sz = (size_t)offset + (len ? len : 4096u);
            if (map_sz < 65536u) map_sz = 65536u;
            mapped_bars[bar_idx] = (volatile uint8_t *)vmm_map_device(phys, map_sz);
          }
        }
        if (mapped_bars[bar_idx]) {
          if (cfg_type == VIRTIO_PCI_CAP_COMMON_CFG && !g_vgpu.common_cfg) {
            g_vgpu.common_cfg = mapped_bars[bar_idx] + offset;
          } else if (cfg_type == VIRTIO_PCI_CAP_NOTIFY_CFG && !g_vgpu.notify_base) {
            g_vgpu.notify_base = mapped_bars[bar_idx] + offset;
            g_vgpu.notify_mult =
                pci_config_read32(bus, dev, func, (uint8_t)(cap_ptr + 16u));
          }
        }
      }
    }
    cap_ptr = next;
  }

  if (!g_vgpu.common_cfg || !g_vgpu.notify_base) {
    return -1;
  }

  /* Reset device */
  mmio_w8(g_vgpu.common_cfg, 0x14u, 0u);
  mmio_w8(g_vgpu.common_cfg, 0x14u, VIRTIO_STATUS_ACK);
  mmio_w8(g_vgpu.common_cfg, 0x14u, VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRIVER);

  /* Negotiate VIRTIO_F_VERSION_1 (bit 32 = select 1 bit 0). */
  mmio_w32(g_vgpu.common_cfg, 0x00u, 1u);
  uint32_t dev_f_hi = mmio_r32(g_vgpu.common_cfg, 0x04u);
  if (!(dev_f_hi & 1u)) {
    mmio_w8(g_vgpu.common_cfg, 0x14u, 0u);
    return -1;
  }
  mmio_w32(g_vgpu.common_cfg, 0x08u, 0u);
  mmio_w32(g_vgpu.common_cfg, 0x0Cu, 0u);
  mmio_w32(g_vgpu.common_cfg, 0x08u, 1u);
  mmio_w32(g_vgpu.common_cfg, 0x0Cu, 1u);
  mmio_w8(g_vgpu.common_cfg, 0x14u,
          VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRIVER | VIRTIO_STATUS_FEATURES_OK);
  if (!(mmio_r8(g_vgpu.common_cfg, 0x14u) & VIRTIO_STATUS_FEATURES_OK)) {
    mmio_w8(g_vgpu.common_cfg, 0x14u, 0u);
    return -1;
  }

  /* Setup controlq (queue 0). */
  mmio_w16(g_vgpu.common_cfg, 0x16u, 0u);
  uint16_t max_q = mmio_r16(g_vgpu.common_cfg, 0x18u);
  if (max_q < VGPU_QSIZE) {
    mmio_w8(g_vgpu.common_cfg, 0x14u, 0u);
    return -1;
  }
  g_vgpu.queue_sz = VGPU_QSIZE;
  mmio_w16(g_vgpu.common_cfg, 0x18u, g_vgpu.queue_sz);
  g_vgpu.ctrl_notify_off = mmio_r16(g_vgpu.common_cfg, 0x1Eu);

  g_vgpu.q_pages = 3u;
  g_vgpu.q_phys = pmm_alloc_pages(g_vgpu.q_pages);
  g_vgpu.cmd_phys = pmm_alloc_pages(1u);
  if (!g_vgpu.q_phys || !g_vgpu.cmd_phys) {
    virtio_gpu_shutdown();
    return -1;
  }
  vgpu_zero((void *)(uintptr_t)g_vgpu.q_phys, g_vgpu.q_pages * PMM_PAGE_SIZE);
  vgpu_zero((void *)(uintptr_t)g_vgpu.cmd_phys, PMM_PAGE_SIZE);

  g_vgpu.desc = (struct vring_desc *)(uintptr_t)g_vgpu.q_phys;
  g_vgpu.avail = (struct vring_avail *)(uintptr_t)(g_vgpu.q_phys + 1024u);
  g_vgpu.used = (struct vring_used *)(uintptr_t)(g_vgpu.q_phys + PMM_PAGE_SIZE);
  g_vgpu.cmd_page = (uint8_t *)(uintptr_t)g_vgpu.cmd_phys;
  g_vgpu.resp_page = g_vgpu.cmd_page + 2048u;

  mmio_w64(g_vgpu.common_cfg, 0x20u, g_vgpu.q_phys);
  mmio_w64(g_vgpu.common_cfg, 0x28u, g_vgpu.q_phys + 1024u);
  mmio_w64(g_vgpu.common_cfg, 0x30u, g_vgpu.q_phys + PMM_PAGE_SIZE);
  mmio_w16(g_vgpu.common_cfg, 0x1Cu, 1u);

  mmio_w8(g_vgpu.common_cfg, 0x14u,
          VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRIVER |
              VIRTIO_STATUS_FEATURES_OK | VIRTIO_STATUS_DRIVER_OK);

  /* Probe display info */
  struct vgpu_ctrl_hdr get_info;
  vgpu_zero(&get_info, sizeof(get_info));
  get_info.type = VIRTIO_GPU_CMD_GET_DISPLAY_INFO;
  if (submit_ctrl_sync(&get_info, sizeof(get_info),
                       sizeof(struct vgpu_resp_display_info)) != 0) {
    virtio_gpu_shutdown();
    return -1;
  }
  const struct vgpu_resp_display_info *info =
      (const struct vgpu_resp_display_info *)g_vgpu.resp_page;
  if (info->hdr.type != VIRTIO_GPU_RESP_OK_DISPLAY_INFO) {
    virtio_gpu_shutdown();
    return -1;
  }

  g_vgpu.width = target_w;
  g_vgpu.height = target_h;
  g_vgpu.resource_id = VGPU_RESOURCE_ID;
  uint64_t fb_bytes64 = (uint64_t)target_w * (uint64_t)target_h * sizeof(uint32_t);
  if (fb_bytes64 == 0u || fb_bytes64 > (uint64_t)UINT32_MAX) {
    virtio_gpu_shutdown();
    return -1;
  }
  size_t fb_bytes = (size_t)fb_bytes64;
  g_vgpu.backing_pages = (fb_bytes + PMM_PAGE_SIZE - 1u) / PMM_PAGE_SIZE;
  g_vgpu.backing_phys = pmm_alloc_pages(g_vgpu.backing_pages);
  if (!g_vgpu.backing_phys) {
    virtio_gpu_shutdown();
    return -1;
  }
  g_vgpu.backing = (uint32_t *)(uintptr_t)g_vgpu.backing_phys;
  vgpu_zero(g_vgpu.backing, g_vgpu.backing_pages * PMM_PAGE_SIZE);

  struct vgpu_res_create_2d cr;
  vgpu_zero(&cr, sizeof(cr));
  cr.hdr.type = VIRTIO_GPU_CMD_RESOURCE_CREATE_2D;
  cr.resource_id = g_vgpu.resource_id;
  cr.format = VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM;
  cr.width = g_vgpu.width;
  cr.height = g_vgpu.height;
  if (submit_ctrl_sync(&cr, sizeof(cr), sizeof(struct vgpu_ctrl_hdr)) != 0 ||
      ((const struct vgpu_ctrl_hdr *)g_vgpu.resp_page)->type !=
          VIRTIO_GPU_RESP_OK_NODATA) {
    virtio_gpu_shutdown();
    return -1;
  }

  struct vgpu_res_attach_backing ab;
  vgpu_zero(&ab, sizeof(ab));
  ab.hdr.type = VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING;
  ab.resource_id = g_vgpu.resource_id;
  ab.nr_entries = 1u;
  ab.entry.addr = g_vgpu.backing_phys;
  ab.entry.length = (uint32_t)fb_bytes;
  if (submit_ctrl_sync(&ab, sizeof(ab), sizeof(struct vgpu_ctrl_hdr)) != 0 ||
      ((const struct vgpu_ctrl_hdr *)g_vgpu.resp_page)->type !=
          VIRTIO_GPU_RESP_OK_NODATA) {
    virtio_gpu_shutdown();
    return -1;
  }

  struct vgpu_set_scanout ss;
  vgpu_zero(&ss, sizeof(ss));
  ss.hdr.type = VIRTIO_GPU_CMD_SET_SCANOUT;
  ss.r.width = g_vgpu.width;
  ss.r.height = g_vgpu.height;
  ss.scanout_id = 0u;
  ss.resource_id = g_vgpu.resource_id;
  if (submit_ctrl_sync(&ss, sizeof(ss), sizeof(struct vgpu_ctrl_hdr)) != 0 ||
      ((const struct vgpu_ctrl_hdr *)g_vgpu.resp_page)->type !=
          VIRTIO_GPU_RESP_OK_NODATA) {
    virtio_gpu_shutdown();
    return -1;
  }

  (void)capy_surf_resize_reset(&g_vgpu.slot, target_w, target_h, target_w * 4u);
  g_vgpu.active = 1;
  klog(KLOG_INFO, "[virtio-gpu] 2D scanout resource ready.");
  return 0;
}

int virtio_gpu_is_active(void) {
  return g_vgpu.active ? 1 : 0;
}

uint32_t *virtio_gpu_backing_fb(void) {
  return g_vgpu.active ? g_vgpu.backing : NULL;
}

void virtio_gpu_get_mode(uint32_t *out_w, uint32_t *out_h) {
  if (out_w) *out_w = g_vgpu.width;
  if (out_h) *out_h = g_vgpu.height;
}

int virtio_gpu_set_mode(uint32_t width, uint32_t height) {
  if (!g_vgpu.active) return -1;
  if (g_vgpu.slot.state == CAPY_SURF_DISPLAYING) return -1;
  if (width < 640u || width > 3840u || height < 480u || height > 2160u) {
    return -1;
  }
  if (width == g_vgpu.width && height == g_vgpu.height) return 0;

  size_t fb_bytes = (size_t)width * (size_t)height * sizeof(uint32_t);
  size_t new_pages = (fb_bytes + PMM_PAGE_SIZE - 1u) / PMM_PAGE_SIZE;
  if (!pmm_tier_has_headroom(PMM_TIER_DESKTOP_INTERACTIVE, new_pages)) {
    return -1;
  }
  uint64_t new_phys = pmm_alloc_pages(new_pages);
  if (!new_phys) return -1;
  uint32_t *new_backing = (uint32_t *)(uintptr_t)new_phys;
  vgpu_zero(new_backing, new_pages * PMM_PAGE_SIZE);

  uint32_t old_res_id = g_vgpu.resource_id;
  uint32_t new_res_id = (old_res_id == 1u) ? 2u : 1u;

  struct vgpu_res_create_2d cr;
  vgpu_zero(&cr, sizeof(cr));
  cr.hdr.type = VIRTIO_GPU_CMD_RESOURCE_CREATE_2D;
  cr.resource_id = new_res_id;
  cr.format = VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM;
  cr.width = width;
  cr.height = height;
  if (submit_ctrl_sync(&cr, sizeof(cr), sizeof(struct vgpu_ctrl_hdr)) != 0 ||
      ((const struct vgpu_ctrl_hdr *)g_vgpu.resp_page)->type !=
          VIRTIO_GPU_RESP_OK_NODATA) {
    pmm_free_pages(new_phys, new_pages);
    return -1;
  }

  struct vgpu_res_attach_backing ab;
  vgpu_zero(&ab, sizeof(ab));
  ab.hdr.type = VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING;
  ab.resource_id = new_res_id;
  ab.nr_entries = 1u;
  ab.entry.addr = new_phys;
  ab.entry.length = (uint32_t)fb_bytes;
  if (submit_ctrl_sync(&ab, sizeof(ab), sizeof(struct vgpu_ctrl_hdr)) != 0 ||
      ((const struct vgpu_ctrl_hdr *)g_vgpu.resp_page)->type !=
          VIRTIO_GPU_RESP_OK_NODATA) {
    struct vgpu_res_unref ur;
    vgpu_zero(&ur, sizeof(ur));
    ur.hdr.type = VIRTIO_GPU_CMD_RESOURCE_UNREF;
    ur.resource_id = new_res_id;
    (void)submit_ctrl_sync(&ur, sizeof(ur), sizeof(struct vgpu_ctrl_hdr));
    pmm_free_pages(new_phys, new_pages);
    return -1;
  }

  struct vgpu_set_scanout ss;
  vgpu_zero(&ss, sizeof(ss));
  ss.hdr.type = VIRTIO_GPU_CMD_SET_SCANOUT;
  ss.r.width = width;
  ss.r.height = height;
  ss.scanout_id = 0u;
  ss.resource_id = new_res_id;
  if (submit_ctrl_sync(&ss, sizeof(ss), sizeof(struct vgpu_ctrl_hdr)) != 0 ||
      ((const struct vgpu_ctrl_hdr *)g_vgpu.resp_page)->type !=
          VIRTIO_GPU_RESP_OK_NODATA) {
    struct vgpu_res_detach_backing db;
    vgpu_zero(&db, sizeof(db));
    db.hdr.type = VIRTIO_GPU_CMD_RESOURCE_DETACH_BACKING;
    db.resource_id = new_res_id;
    (void)submit_ctrl_sync(&db, sizeof(db), sizeof(struct vgpu_ctrl_hdr));
    struct vgpu_res_unref ur;
    vgpu_zero(&ur, sizeof(ur));
    ur.hdr.type = VIRTIO_GPU_CMD_RESOURCE_UNREF;
    ur.resource_id = new_res_id;
    (void)submit_ctrl_sync(&ur, sizeof(ur), sizeof(struct vgpu_ctrl_hdr));
    pmm_free_pages(new_phys, new_pages);
    return -1;
  }

  struct vgpu_transfer_to_host_2d xfer;
  vgpu_zero(&xfer, sizeof(xfer));
  xfer.hdr.type = VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D;
  xfer.r.width = width;
  xfer.r.height = height;
  xfer.resource_id = new_res_id;
  (void)submit_ctrl_sync(&xfer, sizeof(xfer), sizeof(struct vgpu_ctrl_hdr));

  struct vgpu_resource_flush fl;
  vgpu_zero(&fl, sizeof(fl));
  fl.hdr.type = VIRTIO_GPU_CMD_RESOURCE_FLUSH;
  fl.r = xfer.r;
  fl.resource_id = new_res_id;
  (void)submit_ctrl_sync(&fl, sizeof(fl), sizeof(struct vgpu_ctrl_hdr));

  struct vgpu_res_detach_backing old_db;
  vgpu_zero(&old_db, sizeof(old_db));
  old_db.hdr.type = VIRTIO_GPU_CMD_RESOURCE_DETACH_BACKING;
  old_db.resource_id = old_res_id;
  (void)submit_ctrl_sync(&old_db, sizeof(old_db), sizeof(struct vgpu_ctrl_hdr));

  struct vgpu_res_unref old_ur;
  vgpu_zero(&old_ur, sizeof(old_ur));
  old_ur.hdr.type = VIRTIO_GPU_CMD_RESOURCE_UNREF;
  old_ur.resource_id = old_res_id;
  (void)submit_ctrl_sync(&old_ur, sizeof(old_ur), sizeof(struct vgpu_ctrl_hdr));

  uint64_t old_phys = g_vgpu.backing_phys;
  size_t old_pages = g_vgpu.backing_pages;
  g_vgpu.width = width;
  g_vgpu.height = height;
  g_vgpu.resource_id = new_res_id;
  g_vgpu.backing_phys = new_phys;
  g_vgpu.backing_pages = new_pages;
  g_vgpu.backing = new_backing;
  (void)capy_surf_resize_reset(&g_vgpu.slot, width, height, width * 4u);
  if (old_phys && old_pages) pmm_free_pages(old_phys, old_pages);
  return 0;
}

static int vgpu_union_clamped_rects(uint32_t w, uint32_t h,
                                    const struct gui_rect *rects, uint32_t count,
                                    uint32_t *ox, uint32_t *oy,
                                    uint32_t *ow, uint32_t *oh) {
  int found = 0;
  uint32_t ux0 = w, uy0 = h, ux1 = 0u, uy1 = 0u;
  for (uint32_t i = 0u; i < count; ++i) {
    int32_t x0 = rects[i].x < 0 ? 0 : rects[i].x;
    int32_t y0 = rects[i].y < 0 ? 0 : rects[i].y;
    int64_t x1 = (int64_t)rects[i].x + (int64_t)rects[i].width;
    int64_t y1 = (int64_t)rects[i].y + (int64_t)rects[i].height;
    if (x1 > (int64_t)w) x1 = (int64_t)w;
    if (y1 > (int64_t)h) y1 = (int64_t)h;
    if (x0 >= x1 || y0 >= y1) continue;
    if ((uint32_t)x0 < ux0) ux0 = (uint32_t)x0;
    if ((uint32_t)y0 < uy0) uy0 = (uint32_t)y0;
    if ((uint32_t)x1 > ux1) ux1 = (uint32_t)x1;
    if ((uint32_t)y1 > uy1) uy1 = (uint32_t)y1;
    found = 1;
  }
  if (!found) return 0;
  *ox = ux0; *oy = uy0; *ow = ux1 - ux0; *oh = uy1 - uy0;
  return 1;
}

static int vgpu_cpu_blit_clamped(const uint32_t *src, uint32_t src_stride_px,
                                 uint32_t x0, uint32_t y0,
                                 uint32_t cw, uint32_t ch) {
  if (src == g_vgpu.backing) return 0;
  if ((uint64_t)x0 + (uint64_t)cw > (uint64_t)src_stride_px) return -1;
  if (x0 == 0u && cw == g_vgpu.width && src_stride_px == g_vgpu.width) {
    kmemcpy(g_vgpu.backing + (size_t)y0 * g_vgpu.width,
            src + (size_t)y0 * src_stride_px,
            (size_t)ch * (size_t)cw * sizeof(uint32_t));
  } else {
    for (uint32_t r = 0u; r < ch; ++r) {
      uint32_t gy = y0 + r;
      kmemcpy(g_vgpu.backing + (size_t)gy * g_vgpu.width + (size_t)x0,
              src + (size_t)gy * src_stride_px + (size_t)x0,
              (size_t)cw * sizeof(uint32_t));
    }
  }
  return 0;
}

int virtio_gpu_surface_status(struct capy_surface_slot *out) {
  if (!out) return -1;
  *out = g_vgpu.slot;
  return 0;
}

void virtio_gpu_present_rects(const uint32_t *src, uint32_t src_stride_px,
                              const struct gui_rect *rects, uint32_t count) {
  uint32_t ux = 0u, uy = 0u, uw = 0u, uh = 0u, gen;
  if (!g_vgpu.active || !src || !rects || count == 0u || !g_vgpu.backing) return;
  if (g_vgpu.slot.state == CAPY_SURF_DISPLAYING) return;
  if (!vgpu_union_clamped_rects(g_vgpu.width, g_vgpu.height, rects, count,
                                &ux, &uy, &uw, &uh)) {
    return;
  }
  if (g_vgpu.slot.width != g_vgpu.width || g_vgpu.slot.height != g_vgpu.height) {
    if (capy_surf_resize_reset(&g_vgpu.slot, g_vgpu.width, g_vgpu.height,
                               g_vgpu.width * 4u) != 0) return;
  }
  if (capy_surf_begin_write(&g_vgpu.slot, g_vgpu.width, g_vgpu.height,
                            g_vgpu.width * 4u) != 0) return;

  for (uint32_t i = 0u; i < count; ++i) {
    int32_t x0 = rects[i].x < 0 ? 0 : rects[i].x;
    int32_t y0 = rects[i].y < 0 ? 0 : rects[i].y;
    int64_t x1 = (int64_t)rects[i].x + (int64_t)rects[i].width;
    int64_t y1 = (int64_t)rects[i].y + (int64_t)rects[i].height;
    if (x1 > (int64_t)g_vgpu.width) x1 = (int64_t)g_vgpu.width;
    if (y1 > (int64_t)g_vgpu.height) y1 = (int64_t)g_vgpu.height;
    if (x0 >= x1 || y0 >= y1) continue;
    if (vgpu_cpu_blit_clamped(src, src_stride_px, (uint32_t)x0, (uint32_t)y0,
                              (uint32_t)(x1 - x0), (uint32_t)(y1 - y0)) != 0) {
      g_vgpu.slot.state = CAPY_SURF_FREE;
      return;
    }
  }
  if (capy_surf_commit_ready(&g_vgpu.slot, ux, uy, uw, uh) != 0) {
    g_vgpu.slot.state = CAPY_SURF_FREE;
    return;
  }
  gen = g_vgpu.slot.generation;
  if (capy_surf_acquire_display(&g_vgpu.slot, gen) != 0) return;

  for (uint32_t i = 0u; i < count; ++i) {
    int32_t x0 = rects[i].x < 0 ? 0 : rects[i].x;
    int32_t y0 = rects[i].y < 0 ? 0 : rects[i].y;
    int64_t x1 = (int64_t)rects[i].x + (int64_t)rects[i].width;
    int64_t y1 = (int64_t)rects[i].y + (int64_t)rects[i].height;
    if (x1 > (int64_t)g_vgpu.width) x1 = (int64_t)g_vgpu.width;
    if (y1 > (int64_t)g_vgpu.height) y1 = (int64_t)g_vgpu.height;
    if (x0 >= x1 || y0 >= y1) continue;

    uint32_t cw = (uint32_t)(x1 - x0);
    uint32_t ch = (uint32_t)(y1 - y0);
    struct vgpu_transfer_to_host_2d xfer;
    vgpu_zero(&xfer, sizeof(xfer));
    xfer.hdr.type = VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D;
    xfer.r.x = (uint32_t)x0;
    xfer.r.y = (uint32_t)y0;
    xfer.r.width = cw;
    xfer.r.height = ch;
    xfer.offset =
        ((uint64_t)(uint32_t)y0 * g_vgpu.width + (uint64_t)(uint32_t)x0) *
        sizeof(uint32_t);
    xfer.resource_id = g_vgpu.resource_id;
    struct vgpu_resource_flush fl;
    vgpu_zero(&fl, sizeof(fl));
    fl.hdr.type = VIRTIO_GPU_CMD_RESOURCE_FLUSH;
    fl.r = xfer.r;
    fl.resource_id = g_vgpu.resource_id;
    if (submit_ctrl_pair_sync(&xfer, sizeof(xfer), sizeof(struct vgpu_ctrl_hdr),
                              &fl, sizeof(fl), sizeof(struct vgpu_ctrl_hdr)) != 0) {
      /* Release slot before returning so caller fallback never sees stuck state. */
      (void)capy_surf_release_display(&g_vgpu.slot, gen);
      return;
    }
  }
  (void)capy_surf_release_display(&g_vgpu.slot, gen);
}

#ifdef UNIT_TEST
void virtio_gpu_test_bind(uint32_t *backing, uint32_t w, uint32_t h) {
  vgpu_zero(&g_vgpu, sizeof(g_vgpu));
  g_vgpu.backing = backing;
  g_vgpu.width = w;
  g_vgpu.height = h;
  g_vgpu.active = (backing && w && h) ? 1 : 0;
  if (g_vgpu.active) (void)capy_surf_resize_reset(&g_vgpu.slot, w, h, w * 4u);
}
void virtio_gpu_test_set_state(uint32_t st) { g_vgpu.slot.state = st; }
#endif

void virtio_gpu_shutdown(void) {
  g_vgpu.active = 0;
  if (g_vgpu.common_cfg) mmio_w8(g_vgpu.common_cfg, 0x14u, 0u);
  if (g_vgpu.backing_phys && g_vgpu.backing_pages) {
    pmm_free_pages(g_vgpu.backing_phys, g_vgpu.backing_pages);
  }
  if (g_vgpu.q_phys && g_vgpu.q_pages) {
    pmm_free_pages(g_vgpu.q_phys, g_vgpu.q_pages);
  }
  if (g_vgpu.cmd_phys) pmm_free_pages(g_vgpu.cmd_phys, 1u);
  g_vgpu.backing = NULL;
  g_vgpu.backing_phys = 0u;
  g_vgpu.q_phys = 0u;
  g_vgpu.cmd_phys = 0u;
  vgpu_zero(&g_vgpu.slot, sizeof(g_vgpu.slot));
}

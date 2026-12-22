#include "drivers/gpu/vmware_svga.h"
#include "arch/x86_64/timebase.h"
#include "drivers/pcie.h"
#include "kernel/log/klog.h"
#include "memory/vmm.h"

#include <stddef.h>

#define VMWARE_VENDOR_ID         0x15ADu
#define VMWARE_SVGA2_DEVICE_ID   0x0405u

#define SVGA_MAGIC               0x90000000u
#define SVGA_ID_2                (SVGA_MAGIC | 2u)

#define SVGA_REG_ID              0u
#define SVGA_REG_ENABLE          1u
#define SVGA_REG_WIDTH           2u
#define SVGA_REG_HEIGHT          3u
#define SVGA_REG_MAX_WIDTH       4u
#define SVGA_REG_MAX_HEIGHT      5u
#define SVGA_REG_BITS_PER_PIXEL  7u
#define SVGA_REG_BYTES_PER_LINE  12u
#define SVGA_REG_FB_START        13u
#define SVGA_REG_FB_OFFSET       14u
#define SVGA_REG_FB_SIZE         15u
#define SVGA_REG_VRAM_SIZE       16u
#define SVGA_REG_CAPABILITIES    17u
#define SVGA_REG_MEM_START       18u
#define SVGA_REG_MEM_SIZE        19u
#define SVGA_REG_CONFIG_DONE     20u
#define SVGA_REG_SYNC            21u
#define SVGA_REG_BUSY            22u

#define SVGA_CAP_EXTENDED_FIFO   0x00008000u
#define SVGA_FIFO_MIN            0u
#define SVGA_FIFO_MAX            1u
#define SVGA_FIFO_NEXT_CMD       2u
#define SVGA_FIFO_STOP           3u
#define SVGA_FIFO_NUM_REGS       293u
#define SVGA_CMD_UPDATE          1u

#define SVGA_FB_MAP_LIMIT        (16u * 1024u * 1024u)
#define SVGA_FIFO_MAP_LIMIT      (256u * 1024u)

struct vmware_svga_state {
  int probed;
  int detected;
  int active;
  int fifo_ready;
  uint16_t io_base;
  uint32_t caps;
  uint32_t max_w;
  uint32_t max_h;
  uint64_t fb_phys;
  uint32_t fb_size;
  size_t fb_map_bytes;
  uint8_t *fb_map;
  uint32_t fb_offset;
  uint32_t pitch;
  uint32_t width;
  uint32_t height;
  uint64_t fifo_phys;
  uint32_t fifo_size;
  size_t fifo_map_bytes;
  volatile uint32_t *fifo;
};

static struct vmware_svga_state g_svga;

static inline void svga_outl(uint16_t port, uint32_t val) {
  __asm__ volatile("outl %0, %1" : : "a"(val), "Nd"(port));
}

static inline uint32_t svga_inl(uint16_t port) {
  uint32_t val;
  __asm__ volatile("inl %1, %0" : "=a"(val) : "Nd"(port));
  return val;
}

static uint32_t svga_reg_read(uint32_t reg) {
  svga_outl(g_svga.io_base, reg);
  return svga_inl((uint16_t)(g_svga.io_base + 1u));
}

static void svga_reg_write(uint32_t reg, uint32_t val) {
  svga_outl(g_svga.io_base, reg);
  svga_outl((uint16_t)(g_svga.io_base + 1u), val);
}

static void svga_sync_wait(void) {
  if (!g_svga.detected) return;
  svga_reg_write(SVGA_REG_SYNC, 1u);
  uint64_t t0 = x64_timebase_now_us();
  while (svga_reg_read(SVGA_REG_BUSY) != 0u) {
    __asm__ volatile("pause" ::: "memory");
    if (x64_timebase_now_us() - t0 > 20000u) break;
  }
}

static int svga_ensure_mappings(void) {
  if (!g_svga.fb_map && g_svga.fb_phys && g_svga.fb_size >= 4096u) {
    size_t sz = (size_t)g_svga.fb_size;
    if (sz > SVGA_FB_MAP_LIMIT) sz = SVGA_FB_MAP_LIMIT;
    g_svga.fb_map = (uint8_t *)vmm_map_device(g_svga.fb_phys, sz);
    if (!g_svga.fb_map) return -1;
    g_svga.fb_map_bytes = sz;
  }
  if (!g_svga.fb_map) return -1;

  if (!g_svga.fifo && g_svga.fifo_phys && g_svga.fifo_size >= 4096u) {
    size_t fsz = (size_t)g_svga.fifo_size;
    if (fsz > SVGA_FIFO_MAP_LIMIT) fsz = SVGA_FIFO_MAP_LIMIT;
    g_svga.fifo = (volatile uint32_t *)vmm_map_device(g_svga.fifo_phys, fsz);
    if (g_svga.fifo) g_svga.fifo_map_bytes = fsz;
  }

  if (g_svga.fifo && !g_svga.fifo_ready && g_svga.fifo_map_bytes >= 4096u) {
    uint32_t min_off =
        (g_svga.caps & SVGA_CAP_EXTENDED_FIFO) ? (SVGA_FIFO_NUM_REGS * 4u) : 16u;
    if (min_off + 256u <= g_svga.fifo_map_bytes) {
      g_svga.fifo[SVGA_FIFO_MIN] = min_off;
      g_svga.fifo[SVGA_FIFO_MAX] = (uint32_t)g_svga.fifo_map_bytes;
      g_svga.fifo[SVGA_FIFO_NEXT_CMD] = min_off;
      g_svga.fifo[SVGA_FIFO_STOP] = min_off;
      __asm__ volatile("mfence" ::: "memory");
      svga_reg_write(SVGA_REG_CONFIG_DONE, 1u);
      g_svga.fifo_ready = 1;
    }
  }
  return 0;
}

int vmware_svga_probe(void) {
  if (g_svga.probed) return g_svga.detected ? 0 : -1;
  g_svga.probed = 1;

  for (uint16_t bus = 0u; bus < PCI_MAX_BUS; ++bus) {
    for (uint8_t dev = 0u; dev < PCI_MAX_DEV; ++dev) {
      for (uint8_t func = 0u; func < PCI_MAX_FUNC; ++func) {
        uint32_t id = pci_config_read32((uint8_t)bus, dev, func, 0u);
        if (id == 0xFFFFFFFFu) continue;
        uint16_t ven = (uint16_t)(id & 0xFFFFu);
        uint16_t devid = (uint16_t)(id >> 16);
        if (ven != VMWARE_VENDOR_ID || devid != VMWARE_SVGA2_DEVICE_ID) continue;

        uint32_t bar0 = pci_config_read32((uint8_t)bus, dev, func, 0x10u);
        if (!(bar0 & 1u) || (bar0 & ~3u) == 0u) return -1;

        uint16_t cmd = pci_config_read16((uint8_t)bus, dev, func, PCI_COMMAND);
        cmd |= (uint16_t)(PCI_CMD_IO_SPACE | PCI_CMD_MEMORY_SPACE |
                          PCI_CMD_BUS_MASTER);
        pci_config_write16((uint8_t)bus, dev, func, PCI_COMMAND, cmd);

        g_svga.io_base = (uint16_t)(bar0 & ~3u);
        svga_reg_write(SVGA_REG_ID, SVGA_ID_2);
        if (svga_reg_read(SVGA_REG_ID) != SVGA_ID_2) {
          return -1;
        }
        g_svga.max_w = svga_reg_read(SVGA_REG_MAX_WIDTH);
        g_svga.max_h = svga_reg_read(SVGA_REG_MAX_HEIGHT);
        g_svga.fb_phys = (uint64_t)svga_reg_read(SVGA_REG_FB_START);
        g_svga.fb_size = svga_reg_read(SVGA_REG_FB_SIZE);
        g_svga.caps = svga_reg_read(SVGA_REG_CAPABILITIES);
        g_svga.fifo_phys = (uint64_t)svga_reg_read(SVGA_REG_MEM_START);
        g_svga.fifo_size = svga_reg_read(SVGA_REG_MEM_SIZE);
        if (g_svga.max_w == 0u) g_svga.max_w = 1920u;
        if (g_svga.max_h == 0u) g_svga.max_h = 1080u;
        g_svga.detected = 1;
        klog(KLOG_INFO, "[vmware-svga] SVGA II detected.");
        return 0;
      }
    }
  }
  return -1;
}

int vmware_svga_is_available(void) {
  return g_svga.detected ? 1 : 0;
}

int vmware_svga_is_active(void) {
  return g_svga.active ? 1 : 0;
}

void vmware_svga_get_limits(uint32_t *out_max_w, uint32_t *out_max_h) {
  if (out_max_w) *out_max_w = g_svga.detected ? g_svga.max_w : 0u;
  if (out_max_h) *out_max_h = g_svga.detected ? g_svga.max_h : 0u;
}

int vmware_svga_set_mode(uint32_t width, uint32_t height) {
  if (!g_svga.detected && vmware_svga_probe() != 0) return -1;
  if (width < 640u || height < 480u || width > g_svga.max_w ||
      height > g_svga.max_h) {
    return -1;
  }
  if (svga_ensure_mappings() != 0) return -1;
  if ((uint64_t)width * (uint64_t)height * 4u > (uint64_t)g_svga.fb_map_bytes) {
    return -1;
  }

  svga_reg_write(SVGA_REG_WIDTH, width);
  svga_reg_write(SVGA_REG_HEIGHT, height);
  svga_reg_write(SVGA_REG_BITS_PER_PIXEL, 32u);
  svga_reg_write(SVGA_REG_ENABLE, 1u);

  uint32_t pitch = svga_reg_read(SVGA_REG_BYTES_PER_LINE);
  uint32_t off = svga_reg_read(SVGA_REG_FB_OFFSET);
  if (pitch < width * 4u) pitch = width * 4u;
  if ((uint64_t)off + (uint64_t)height * (uint64_t)pitch >
      (uint64_t)g_svga.fb_map_bytes) {
    return -1;
  }

  g_svga.width = width;
  g_svga.height = height;
  g_svga.pitch = pitch;
  g_svga.fb_offset = off;
  g_svga.active = 1;
  return 0;
}

static void svga_fifo_push(uint32_t word) {
  uint32_t min_b = g_svga.fifo[SVGA_FIFO_MIN];
  uint32_t max_b = g_svga.fifo[SVGA_FIFO_MAX];
  uint32_t next_b = g_svga.fifo[SVGA_FIFO_NEXT_CMD];
  uint32_t next2 = next_b + 4u;
  if (next2 >= max_b) next2 = min_b;
  if (next2 == g_svga.fifo[SVGA_FIFO_STOP]) svga_sync_wait();
  g_svga.fifo[next_b >> 2] = word;
  __asm__ volatile("mfence" ::: "memory");
  g_svga.fifo[SVGA_FIFO_NEXT_CMD] = next2;
}

void vmware_svga_present_rects(const struct gui_rect *rects, uint32_t count) {
  if (!g_svga.active || !g_svga.fifo || !g_svga.fifo_ready || !rects ||
      count == 0u) {
    return;
  }
  for (uint32_t i = 0u; i < count; ++i) {
    int32_t x0 = rects[i].x < 0 ? 0 : rects[i].x;
    int32_t y0 = rects[i].y < 0 ? 0 : rects[i].y;
    int64_t x1 = (int64_t)rects[i].x + (int64_t)rects[i].width;
    int64_t y1 = (int64_t)rects[i].y + (int64_t)rects[i].height;
    if (x1 > (int64_t)g_svga.width) x1 = (int64_t)g_svga.width;
    if (y1 > (int64_t)g_svga.height) y1 = (int64_t)g_svga.height;
    if (x0 >= x1 || y0 >= y1) continue;
    svga_fifo_push(SVGA_CMD_UPDATE);
    svga_fifo_push((uint32_t)x0);
    svga_fifo_push((uint32_t)y0);
    svga_fifo_push((uint32_t)(x1 - x0));
    svga_fifo_push((uint32_t)(y1 - y0));
  }
  svga_sync_wait();
}

uint32_t *vmware_svga_fb(void) {
  if (!g_svga.active || !g_svga.fb_map) return NULL;
  return (uint32_t *)(void *)(g_svga.fb_map + g_svga.fb_offset);
}

uint32_t vmware_svga_pitch(void) {
  return g_svga.pitch;
}

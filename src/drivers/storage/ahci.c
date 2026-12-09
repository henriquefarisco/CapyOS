#include "drivers/storage/ahci.h"

#include <stddef.h>
#include <stdint.h>

#include "drivers/pcie.h"
#include "drivers/timer/pit.h"
#include "drivers/storage/ahci_commands.h"
#include "drivers/storage/ahci_dispatch.h"
#include "drivers/storage/ahci_slot_allocator.h"
#include "drivers/storage/ata_status.h"
#include "drivers/storage/block_error.h"
#include "drivers/storage/storage_smoke.h"
#include "fs/block.h"
#include "kernel/log/klog.h"
#include "kernel/spinlock.h"

extern void *kmalloc_aligned(uint64_t size, uint64_t alignment);
extern void kfree_aligned(void *ptr);

#define AHCI_MAX_PORTS 32
#define AHCI_GHC_AE (1u << 31)
#define AHCI_PORT_CMD_ST (1u << 0)
#define AHCI_PORT_CMD_FRE (1u << 4)
#define AHCI_PORT_CMD_FR (1u << 14)
#define AHCI_PORT_CMD_CR (1u << 15)
#define AHCI_PORT_TFD_ERR 0x01u
#define AHCI_PORT_TFD_DRQ 0x08u
#define AHCI_PORT_TFD_BSY 0x80u
#define AHCI_PORT_IS_TFES (1u << 30)
#define AHCI_PORT_SIG_ATA 0x00000101u
#define AHCI_PX_SSTS_DET_MASK 0x0Fu
#define AHCI_PX_SSTS_DET_PRESENT 0x03u
#define AHCI_PX_SSTS_IPM_MASK 0x0F00u
#define AHCI_PX_SSTS_IPM_ACTIVE 0x0100u

#define ATA_CMD_IDENTIFY_DEVICE 0xECu
#define ATA_CMD_READ_DMA_EXT 0x25u
#define ATA_CMD_WRITE_DMA_EXT 0x35u

/* AHCI_FIS_TYPE_REG_H2D moved to include/drivers/storage/ahci_commands.h
 * (shared with host tests). */
#define AHCI_TIMEOUT_SPINS 2000000u

/* Etapa 3 — Slice 3E.3: the runtime still owns a single command
 * table per port, so the allocator is configured for one slot.
 * When Slice 3F (or a future async dispatch) provisions N command
 * tables, switch this to the controller-reported CAP.NCS value. */
#define AHCI_RUNTIME_SLOT_COUNT 1u

struct ahci_hba_port {
  uint32_t clb;
  uint32_t clbu;
  uint32_t fb;
  uint32_t fbu;
  uint32_t is;
  uint32_t ie;
  uint32_t cmd;
  uint32_t rsv0;
  uint32_t tfd;
  uint32_t sig;
  uint32_t ssts;
  uint32_t sctl;
  uint32_t serr;
  uint32_t sact;
  uint32_t ci;
  uint32_t sntf;
  uint32_t fbs;
  uint32_t devslp;
  uint32_t rsv1[10];
  uint32_t vendor[4];
} __attribute__((packed));

struct ahci_hba_mem {
  uint32_t cap;
  uint32_t ghc;
  uint32_t is;
  uint32_t pi;
  uint32_t vs;
  uint32_t ccc_ctl;
  uint32_t ccc_pts;
  uint32_t em_loc;
  uint32_t em_ctl;
  uint32_t cap2;
  uint32_t bohc;
  uint8_t rsv[0xA0 - 0x2C];
  uint8_t vendor[0x100 - 0xA0];
  struct ahci_hba_port ports[AHCI_MAX_PORTS];
} __attribute__((packed));

/* struct ahci_cmd_header, ahci_prdt_entry, ahci_cmd_table moved to
 * include/drivers/storage/ahci_commands.h so host tests can exercise
 * the builders without including the runtime driver. */

struct ahci_port_ctx {
  struct ahci_hba_port *port;
  uint32_t port_no;
  uint64_t lba_count;
  struct block_device dev;
  struct ahci_cmd_header *cmd_list;
  uint8_t *rfis;
  struct ahci_cmd_table *cmd_table;
  uint16_t *identify_data;
  uint8_t *io_bounce;
  enum ata_flush_command flush_command;
  int flush_quarantined;
  int recovery_required;
  struct mutex op_lock;
  int initialized;
  /* Etapa 3 — Slice 3E.3: per-port slot allocator. Initialised to
   * AHCI_RUNTIME_SLOT_COUNT until we provision N command tables. */
  struct ahci_slot_allocator slot_alloc;
};

static struct ahci_hba_mem *g_ahci_hba = NULL;
static struct pci_device g_ahci_pci_dev;
static int g_ahci_pci_valid = 0;
static uint32_t g_ahci_pci_bar5 = 0;
static struct ahci_port_ctx g_ahci_ports[AHCI_MAX_PORTS];
static int g_ahci_count = 0;
static int g_ahci_scanned = 0;

/* Slice 3E.4.B (alpha.253) — local `dbg_puts`/`dbg_hex*` helpers
 * were removed in favor of `klog(level, ...)` / `klog_hex(...)`.
 * Output now lives in the in-memory klog ring (recoverable via
 * `klog_dump` and persisted by the kernel logger service)
 * instead of the QEMU-only port 0xE9 debug console. */

static inline void cpu_relax(void) { __asm__ volatile("pause" ::: "memory"); }

static inline void ahci_wait_poll_pause(uint32_t spin) {
  if (spin >= 16u && (spin & 3u) == 0u) {
    block_device_yield();
  } else {
    cpu_relax();
  }
}

static void ahci_copy_bytes(void *dst, const void *src, uint32_t bytes) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  uint32_t i = 0u;
  if ((((uintptr_t)d ^ (uintptr_t)s) & 7u) == 0u) {
    while (i < bytes && (((uintptr_t)(d + i)) & 7u) != 0u) {
      d[i] = s[i];
      ++i;
    }
    while (i + 8u <= bytes) {
      *(uint64_t *)(void *)(d + i) = *(const uint64_t *)(const void *)(s + i);
      i += 8u;
    }
  }
  for (; i < bytes; ++i)
    d[i] = s[i];
}
static inline void ahci_mb(void) { __asm__ volatile("mfence" ::: "memory"); }

static inline uint32_t mmio_read32(volatile void *addr) {
  return *(volatile uint32_t *)addr;
}

static inline void mmio_write32(volatile void *addr, uint32_t value) {
  *(volatile uint32_t *)addr = value;
}

static int ahci_port_wait_idle(struct ahci_hba_port *port) {
  for (uint32_t spin = 0; spin < AHCI_TIMEOUT_SPINS; ++spin) {
    uint32_t tfd = mmio_read32(&port->tfd);
    if ((tfd & (AHCI_PORT_TFD_BSY | AHCI_PORT_TFD_DRQ)) == 0u) {
      return 0;
    }
    ahci_wait_poll_pause(spin);
  }
  return -1;
}

static int ahci_port_stop(struct ahci_hba_port *port) {
  uint32_t cmd = mmio_read32(&port->cmd);
  cmd &= ~(AHCI_PORT_CMD_ST | AHCI_PORT_CMD_FRE);
  mmio_write32(&port->cmd, cmd);

  for (uint32_t spin = 0; spin < AHCI_TIMEOUT_SPINS; ++spin) {
    uint32_t cur = mmio_read32(&port->cmd);
    if ((cur & (AHCI_PORT_CMD_CR | AHCI_PORT_CMD_FR)) == 0u) {
      return 0;
    }
    cpu_relax();
  }
  return -1;
}

static int ahci_port_start(struct ahci_hba_port *port) {
  for (uint32_t spin = 0; spin < AHCI_TIMEOUT_SPINS; ++spin) {
    if ((mmio_read32(&port->cmd) & AHCI_PORT_CMD_CR) == 0u) {
      uint32_t cmd = mmio_read32(&port->cmd);
      cmd |= AHCI_PORT_CMD_FRE;
      mmio_write32(&port->cmd, cmd);
      cmd |= AHCI_PORT_CMD_ST;
      mmio_write32(&port->cmd, cmd);
      return 0;
    }
    cpu_relax();
  }
  return -1;
}

static int ahci_port_present(struct ahci_hba_port *port) {
  uint32_t ssts = mmio_read32(&port->ssts);
  uint32_t det = ssts & AHCI_PX_SSTS_DET_MASK;
  uint32_t ipm = ssts & AHCI_PX_SSTS_IPM_MASK;
  return det == AHCI_PX_SSTS_DET_PRESENT && ipm == AHCI_PX_SSTS_IPM_ACTIVE;
}

/* ahci_build_h2d_fis moved to src/drivers/storage/ahci_commands.c
 * (pure builder, host-testable). */

static enum block_io_error_class ahci_exec_classified(
    struct ahci_port_ctx *ctx, uint8_t command, uint64_t lba,
    uint16_t sector_count, void *buffer, uint32_t byte_count, int write) {
  struct ahci_hba_port *port = NULL;
  struct ahci_cmd_header *header = NULL;
  struct ahci_cmd_table *table = NULL;

  if (!ctx || !ctx->initialized || !buffer || sector_count == 0 ||
      byte_count == 0) {
    return BLOCK_IO_ERR_PERMANENT;
  }

  port = ctx->port;
  if (!port) {
    return BLOCK_IO_ERR_PERMANENT;
  }
  if (!ahci_port_present(port)) {
    return BLOCK_IO_ERR_DEVICE_GONE;
  }
  if (ahci_port_wait_idle(port) != 0) {
    klog(KLOG_WARN, "[ahci] port not idle");
    klog_hex(KLOG_WARN, "[ahci] port.tfd=", mmio_read32(&port->tfd));
    klog_hex(KLOG_WARN, "[ahci] port.cmd=", mmio_read32(&port->cmd));
    ctx->recovery_required = 1;
    return BLOCK_IO_ERR_TIMEOUT;
  }

  mmio_write32(&port->is, 0xFFFFFFFFu);
  mmio_write32(&port->serr, 0xFFFFFFFFu);

  /* Etapa 3 — Slice 3E.3: pick a slot from the allocator. The
   * runtime currently provisions only one command table so the
   * allocator returns slot 0; the call exercises the lifecycle so
   * that the multi-table dispatch in a future slice is a drop-in
   * change. */
  int slot = ahci_slot_alloc(&ctx->slot_alloc);
  if (slot < 0) {
    return BLOCK_IO_ERR_TRANSIENT;
  }
  header = &ctx->cmd_list[slot];
  table = ctx->cmd_table;

  /* Etapa 3 — Slice 3E.1: command header, FIS and PRDT are built
   * via the host-testable helpers in ahci_commands.c. */
  for (uint32_t i = 0; i < sizeof(*table); ++i) {
    ((uint8_t *)table)[i] = 0;
  }

  (void)ahci_build_command_header(header, (uint64_t)(uintptr_t)table,
                                  AHCI_H2D_FIS_LEN_DW, 1u, write);
  (void)ahci_build_h2d_fis(table->cfis, command, lba, sector_count);
  (void)ahci_build_prdt_entry(&table->prdt[0], (uint64_t)(uintptr_t)buffer,
                              byte_count, /*interrupt_on_complete=*/1);

  ahci_mb();
  mmio_write32(&port->ci, 1u << slot);

  for (uint32_t spin = 0; spin < AHCI_TIMEOUT_SPINS; ++spin) {
    uint32_t ci = mmio_read32(&port->ci);
    uint32_t is = mmio_read32(&port->is);
    uint32_t tfd = mmio_read32(&port->tfd);
    /* Slice 3F initial extraction: the three-way precedence
     * (COMPLETED beats ABORTED beats INFLIGHT) lives in the pure
     * `ahci_dispatch_classify_tick` helper so host tests can lock
     * the bit semantics without an MMIO emulator. The downstream
     * `block_io_classify_ahci` still reads the same IS/TFD bits
     * to assign an error class. */
    enum ahci_dispatch_observation obs =
        ahci_dispatch_classify_tick(ci, is, tfd, 1u << slot);
    if (obs == AHCI_DISPATCH_COMPLETED) {
      ahci_mb();
      /* Etapa 3 — Slice 3E.2: classify the outcome so callers (and
       * smoke logs) see a stable taxonomy. The legacy 0/-1 return
       * contract is preserved; the classifier is currently used to
       * annotate the diagnostic log only. Recoverable retry +
       * COMRESET escalation is deferred to Slice 3E.2.B. */
      enum block_io_error_class cls = block_io_classify_ahci(
          is, tfd, /*timed_out=*/0, ahci_port_present(port));
      if (cls != BLOCK_IO_OK) {
        klog(KLOG_WARN, "[ahci] command failed");
        klog(KLOG_WARN, block_io_error_class_name(cls));
        klog_hex(KLOG_WARN, "[ahci] port.is=", is);
        klog_hex(KLOG_WARN, "[ahci] port.tfd=", tfd);
      }
      (void)ahci_slot_release(&ctx->slot_alloc, slot);
      return cls;
    }
    if (obs == AHCI_DISPATCH_ABORTED) {
      enum block_io_error_class cls = block_io_classify_ahci(
          is, tfd, /*timed_out=*/0, ahci_port_present(port));
      klog(KLOG_WARN, "[ahci] command aborted");
      klog(KLOG_WARN, block_io_error_class_name(cls));
      klog_hex(KLOG_WARN, "[ahci] port.is=", is);
      klog_hex(KLOG_WARN, "[ahci] port.tfd=", tfd);
      ctx->recovery_required = 1;
      return BLOCK_IO_ERR_TIMEOUT;
    }
    ahci_wait_poll_pause(spin);
  }

  {
    uint32_t is_final = mmio_read32(&port->is);
    uint32_t tfd_final = mmio_read32(&port->tfd);
    enum block_io_error_class cls = block_io_classify_ahci(
        is_final, tfd_final, /*timed_out=*/1, ahci_port_present(port));
    klog(KLOG_WARN, "[ahci] command timeout");
    klog(KLOG_WARN, block_io_error_class_name(cls));
    klog_hex(KLOG_WARN, "[ahci] port.ci=", mmio_read32(&port->ci));
    klog_hex(KLOG_WARN, "[ahci] port.is=", is_final);
    klog_hex(KLOG_WARN, "[ahci] port.tfd=", tfd_final);
    /* Slot stays inflight on the controller side until COMRESET
     * recovery; the upper retry loop will call ahci_reset which
     * resets the allocator. We do NOT release here. */
    ctx->recovery_required = 1;
    return cls;
  }
}

/* Legacy 0/-1 wrapper retained for the internal callers (identify,
 * read_block, write_block) that have not yet been converted to the
 * extended ABI. */
static enum block_io_error_class ahci_exec_nodata_classified(
    struct ahci_port_ctx *ctx, uint8_t command) {
  struct ahci_hba_port *port;
  struct ahci_cmd_header *header;
  struct ahci_cmd_table *table;
  int slot;
  if (!ctx || !ctx->initialized || ctx->flush_quarantined)
    return BLOCK_IO_ERR_PERMANENT;
  port = ctx->port;
  if (!port)
    return BLOCK_IO_ERR_PERMANENT;
  if (!ahci_port_present(port))
    return BLOCK_IO_ERR_DEVICE_GONE;
  if (ahci_port_wait_idle(port) != 0) {
    ctx->flush_quarantined = 1;
    return BLOCK_IO_ERR_TIMEOUT;
  }
  mmio_write32(&port->is, 0xFFFFFFFFu);
  mmio_write32(&port->serr, 0xFFFFFFFFu);
  slot = ahci_slot_alloc(&ctx->slot_alloc);
  if (slot < 0)
    return BLOCK_IO_ERR_TRANSIENT;
  header = &ctx->cmd_list[slot];
  table = ctx->cmd_table;
  for (uint32_t i = 0u; i < sizeof(*table); ++i)
    ((uint8_t *)table)[i] = 0u;
  if (ahci_build_command_header(header, (uint64_t)(uintptr_t)table,
                                AHCI_H2D_FIS_LEN_DW, 0u, 0) != 0 ||
      ahci_build_h2d_fis(table->cfis, command, 0u, 0u) != 0) {
    (void)ahci_slot_release(&ctx->slot_alloc, slot);
    return BLOCK_IO_ERR_PERMANENT;
  }
  ahci_mb();
  mmio_write32(&port->ci, 1u << slot);
  for (uint32_t spin = 0u; spin < AHCI_TIMEOUT_SPINS; ++spin) {
    uint32_t ci = mmio_read32(&port->ci);
    uint32_t is = mmio_read32(&port->is);
    uint32_t tfd = mmio_read32(&port->tfd);
    enum ahci_dispatch_observation obs =
        ahci_dispatch_classify_tick(ci, is, tfd, 1u << slot);
    if (obs == AHCI_DISPATCH_COMPLETED) {
      enum block_io_error_class cls;
      ahci_mb();
      if ((tfd & (AHCI_PORT_TFD_BSY | AHCI_PORT_TFD_DRQ)) != 0u) {
        ahci_wait_poll_pause(spin);
        continue;
      }
      cls = block_io_classify_ahci(is, tfd, 0, ahci_port_present(port));
      (void)ahci_slot_release(&ctx->slot_alloc, slot);
      return cls;
    }
    if (obs == AHCI_DISPATCH_ABORTED) {
      ctx->flush_quarantined = 1;
      return BLOCK_IO_ERR_TIMEOUT;
    }
    ahci_wait_poll_pause(spin);
  }
  ctx->flush_quarantined = 1;
  return BLOCK_IO_ERR_TIMEOUT;
}

static int ahci_exec(struct ahci_port_ctx *ctx, uint8_t command, uint64_t lba,
                     uint16_t sector_count, void *buffer, uint32_t byte_count,
                     int write) {
  return ahci_exec_classified(ctx, command, lba, sector_count, buffer,
                              byte_count, write) == BLOCK_IO_OK
             ? 0
             : -1;
}

static int ahci_identify(struct ahci_port_ctx *ctx) {
  uint64_t lba48 = 0;
  uint32_t lba28 = 0;

  if (!ctx || !ctx->identify_data) {
    return -1;
  }
  if (ahci_exec(ctx, ATA_CMD_IDENTIFY_DEVICE, 0, 1, ctx->identify_data, 512u,
                0) != 0) {
    return -1;
  }

  lba28 = ((uint32_t)ctx->identify_data[61] << 16) | ctx->identify_data[60];
  lba48 = ((uint64_t)ctx->identify_data[103] << 48) |
          ((uint64_t)ctx->identify_data[102] << 32) |
          ((uint64_t)ctx->identify_data[101] << 16) |
          (uint64_t)ctx->identify_data[100];
  klog_hex(KLOG_INFO, "[ahci] identify lba28=", lba28);
  klog_hex(KLOG_INFO, "[ahci] identify lba48=", lba48);
  if (!ata_identify_supports_lba48_dma(ctx->identify_data) || lba48 == 0u)
    return -1;
  ctx->lba_count = lba48;
  ctx->flush_command = ata_identify_flush_command(ctx->identify_data);
  return 0;
}

/* Etapa 3 — Slice 3E.4 (alpha.250) + alpha.252 audit fix BUG #1.
 *
 * The first OK completion across the whole storage stack fires
 * `[smoke] storage-stack ready` on COM1 + klog INFO. The latch
 * lives in `src/drivers/storage/storage_smoke.c` (global) so the
 * marker is emitted exactly once per boot regardless of which
 * controller wins the race. */
static void ahci_smoke_signal_ok(void) {
  if (storage_smoke_try_latch_global(STORAGE_SMOKE_SRC_AHCI)) {
    storage_smoke_emit_marker();
  }
}

static void ahci_operation_end(struct ahci_port_ctx *ctx) {
  if (ctx)
    mutex_unlock(&ctx->op_lock);
}

static int ahci_operation_begin(struct ahci_port_ctx *ctx) {
  if (!ctx || ctx->flush_quarantined || ctx->recovery_required)
    return 0;
  mutex_lock(&ctx->op_lock);
  if (ctx->flush_quarantined || ctx->recovery_required) {
    ahci_operation_end(ctx);
    return 0;
  }
  return 1;
}

#define AHCI_READ_RUN_MAX 128u
#define AHCI_SECTOR_BYTES 512u

static enum block_io_error_class ahci_read_run_ex(void *opaque,
                                                  uint32_t block_no,
                                                  uint32_t blocks,
                                                  void *buffer) {
  struct ahci_port_ctx *ctx = (struct ahci_port_ctx *)opaque;
  enum block_io_error_class cls;
  if (!ctx || !buffer || ctx->flush_quarantined || !blocks ||
      blocks > AHCI_READ_RUN_MAX || (uint64_t)block_no + blocks > ctx->lba_count ||
      !ctx->io_bounce)
    return BLOCK_IO_ERR_PERMANENT;
  if (ctx->recovery_required)
    return BLOCK_IO_ERR_TIMEOUT;
  if (!ahci_operation_begin(ctx))
    return ctx->recovery_required ? BLOCK_IO_ERR_TIMEOUT
                                  : BLOCK_IO_ERR_PERMANENT;
  const uint32_t bytes = blocks * AHCI_SECTOR_BYTES;
  cls = ahci_exec_classified(ctx, ATA_CMD_READ_DMA_EXT, (uint64_t)block_no,
                             (uint16_t)blocks, ctx->io_bounce, bytes, 0);
  if (cls == BLOCK_IO_OK) {
    ahci_copy_bytes(buffer, ctx->io_bounce, bytes);
    ahci_smoke_signal_ok();
  }
  ahci_operation_end(ctx);
  return cls;
}

static enum block_io_error_class ahci_read_block_ex(void *opaque,
                                                    uint32_t block_no,
                                                    void *buffer) {
  return ahci_read_run_ex(opaque, block_no, 1u, buffer);
}

static enum block_io_error_class ahci_write_run_ex(void *opaque,
                                                   uint32_t block_no,
                                                   uint32_t blocks,
                                                   const void *buffer) {
  struct ahci_port_ctx *ctx = (struct ahci_port_ctx *)opaque;
  enum block_io_error_class cls;
  if (!ctx || !buffer || ctx->flush_quarantined || !blocks ||
      blocks > AHCI_READ_RUN_MAX || (uint64_t)block_no + blocks > ctx->lba_count ||
      !ctx->io_bounce)
    return BLOCK_IO_ERR_PERMANENT;
  if (ctx->recovery_required)
    return BLOCK_IO_ERR_TIMEOUT;
  if (!ahci_operation_begin(ctx))
    return ctx->recovery_required ? BLOCK_IO_ERR_TIMEOUT
                                  : BLOCK_IO_ERR_PERMANENT;
  const uint32_t bytes = blocks * AHCI_SECTOR_BYTES;
  ahci_copy_bytes(ctx->io_bounce, buffer, bytes);
  cls = ahci_exec_classified(ctx, ATA_CMD_WRITE_DMA_EXT, (uint64_t)block_no,
                             (uint16_t)blocks, ctx->io_bounce, bytes, 1);
  if (cls == BLOCK_IO_OK)
    ahci_smoke_signal_ok();
  ahci_operation_end(ctx);
  return cls;
}

static enum block_io_error_class ahci_write_block_ex(void *opaque,
                                                     uint32_t block_no,
                                                     const void *buffer) {
  return ahci_write_run_ex(opaque, block_no, 1u, buffer);
}

/* Legacy 0/-1 ops, used by callers that still go through
 * `block_device_read`/`block_device_write` directly without
 * inspecting the classifier. */
static enum block_io_error_class ahci_flush_ex(void *opaque) {
  struct ahci_port_ctx *ctx = (struct ahci_port_ctx *)opaque;
  enum block_io_error_class cls;
  if (!ctx || ctx->flush_command == ATA_FLUSH_NONE || ctx->flush_quarantined)
    return BLOCK_IO_ERR_PERMANENT;
  if (ctx->recovery_required)
    return BLOCK_IO_ERR_TIMEOUT;
  if (!ahci_operation_begin(ctx))
    return ctx->recovery_required ? BLOCK_IO_ERR_TIMEOUT
                                  : BLOCK_IO_ERR_PERMANENT;
  cls = ahci_exec_nodata_classified(ctx, (uint8_t)ctx->flush_command);
  ahci_operation_end(ctx);
  return cls;
}

static int ahci_read_block(void *opaque, uint32_t block_no, void *buffer) {
  return ahci_read_block_ex(opaque, block_no, buffer) == BLOCK_IO_OK ? 0 : -1;
}

static int ahci_write_block(void *opaque, uint32_t block_no,
                            const void *buffer) {
  return ahci_write_block_ex(opaque, block_no, buffer) == BLOCK_IO_OK ? 0 : -1;
}

/* Etapa 3 — Slice 3E.2.B: COMRESET-based port reset triggered by the
 * unified retry loop when it observes BLOCK_IO_ERR_TIMEOUT. The
 * sequence follows AHCI 1.3.1 §10.4.2:
 *  1. Stop the port (PxCMD.ST=0, PxCMD.FRE=0).
 *  2. PxSCTL.DET=1 (start COMRESET).
 *  3. Wait ≥ 1 ms (we use a coarse spin since we have no msleep
 *     primitive in this path).
 *  4. PxSCTL.DET=0 (release COMRESET).
 *  5. Wait for PxSSTS.DET=3 (device detected, PHY ready) before
 *     restarting the port.
 *  6. Clear PxSERR and restart.
 *
 * Returns 0 if the port is usable for one retry, -1 if the device
 * never came back. In the latter case the retry loop surfaces the
 * timeout as PERMANENT and the caller can mark the device removed. */
static int ahci_port_comreset(struct ahci_port_ctx *ctx) {
  struct ahci_hba_port *port;
  uint32_t sctl;
  uint32_t ssts;
  if (!ctx || !ctx->initialized || !ctx->port || ctx->flush_quarantined) {
    return -1;
  }
  port = ctx->port;
  klog(KLOG_INFO, "[ahci] COMRESET begin");
  if (ahci_port_stop(port) != 0) {
    ctx->recovery_required = 1;
    return -1;
  }
  /* DET field is bits [3:0] of PxSCTL. */
  sctl = mmio_read32(&port->sctl);
  mmio_write32(&port->sctl, (sctl & ~0x0Fu) | 0x01u);
  {
    uint64_t start_tick = pit_ticks();
    if (start_tick != 0u) {
      while (pit_ticks() == start_tick)
        cpu_relax();
    } else {
      for (uint32_t i = 0; i < 1000000u; ++i)
        cpu_relax();
    }
  }
  mmio_write32(&port->sctl, sctl & ~0x0Fu);
  for (uint32_t spin = 0; spin < AHCI_TIMEOUT_SPINS; ++spin) {
    ssts = mmio_read32(&port->ssts);
    if ((ssts & AHCI_PX_SSTS_DET_MASK) == AHCI_PX_SSTS_DET_PRESENT) {
      break;
    }
    cpu_relax();
  }
  ssts = mmio_read32(&port->ssts);
  if ((ssts & AHCI_PX_SSTS_DET_MASK) != AHCI_PX_SSTS_DET_PRESENT ||
      mmio_read32(&port->ci) != 0u || mmio_read32(&port->sact) != 0u) {
    klog_hex(KLOG_ERROR, "[ahci] COMRESET no device, ssts=", ssts);
    return -1;
  }
  mmio_write32(&port->serr, 0xFFFFFFFFu);
  ahci_slot_allocator_reset(&ctx->slot_alloc);
  if (ahci_port_start(port) != 0) {
    klog(KLOG_ERROR, "[ahci] COMRESET restart failed");
    ctx->recovery_required = 1;
    return -1;
  }
  ctx->recovery_required = 0;
  klog(KLOG_INFO, "[ahci] COMRESET ok");
  return 0;
}

static int ahci_reset(void *opaque) {
  struct ahci_port_ctx *ctx = (struct ahci_port_ctx *)opaque;
  int rc;
  if (!ctx || ctx->flush_quarantined || !mutex_trylock(&ctx->op_lock))
    return -1;
  rc = ahci_port_comreset(ctx);
  ahci_operation_end(ctx);
  return rc;
}

static const struct block_device_ops g_ahci_block_ops = {
    .read_block = ahci_read_block,
    .write_block = ahci_write_block,
    .read_block_ex = ahci_read_block_ex,
    .write_block_ex = ahci_write_block_ex,
    .reset = ahci_reset,
    .read_run_ex = ahci_read_run_ex,
    .read_run_max = AHCI_READ_RUN_MAX,
    .write_run_ex = ahci_write_run_ex,
    .write_run_max = AHCI_READ_RUN_MAX,
};

static const struct block_device_ops g_ahci_block_flush_ops = {
    .read_block = ahci_read_block,
    .write_block = ahci_write_block,
    .read_block_ex = ahci_read_block_ex,
    .write_block_ex = ahci_write_block_ex,
    .reset = ahci_reset,
    .flush_ex = ahci_flush_ex,
    .read_run_ex = ahci_read_run_ex,
    .read_run_max = AHCI_READ_RUN_MAX,
    .write_run_ex = ahci_write_run_ex,
    .write_run_max = AHCI_READ_RUN_MAX,
};

static void ahci_free_port_buffers(struct ahci_port_ctx *ctx) {
  if (!ctx) return;
  if (ctx->io_bounce) { kfree_aligned(ctx->io_bounce); ctx->io_bounce = NULL; }
  if (ctx->identify_data) { kfree_aligned(ctx->identify_data); ctx->identify_data = NULL; }
  if (ctx->cmd_table) { kfree_aligned(ctx->cmd_table); ctx->cmd_table = NULL; }
  if (ctx->rfis) { kfree_aligned(ctx->rfis); ctx->rfis = NULL; }
  if (ctx->cmd_list) { kfree_aligned(ctx->cmd_list); ctx->cmd_list = NULL; }
}

static int ahci_setup_port(struct ahci_port_ctx *ctx) {
  struct ahci_hba_port *port = NULL;

  if (!ctx || !ctx->port) {
    return -1;
  }

  port = ctx->port;
  klog_hex(KLOG_INFO, "[ahci] setup port=", ctx->port_no);
  klog_hex(KLOG_INFO, "[ahci] setup sig=", mmio_read32(&port->sig));
  klog_hex(KLOG_INFO, "[ahci] setup ssts=", mmio_read32(&port->ssts));
  klog_hex(KLOG_INFO, "[ahci] setup cmd=", mmio_read32(&port->cmd));
  if (ahci_port_stop(port) != 0) {
    klog(KLOG_ERROR, "[ahci] port stop timeout");
    klog_hex(KLOG_ERROR, "[ahci] port.cmd=", mmio_read32(&port->cmd));
    return -1;
  }

  /* Etapa 3 — Slice 3E.3: prime the per-port slot allocator. The
   * controller exposes CAP.NCS slots, but we only allocate one
   * command table for now, so we cap the allocator at 1. The
   * remaining slots become live when Slice 3F (or a future async
   * dispatch) provisions N command tables. */
  ahci_slot_allocator_init(&ctx->slot_alloc, AHCI_RUNTIME_SLOT_COUNT);

  ctx->cmd_list = (struct ahci_cmd_header *)kmalloc_aligned(1024u, 1024u);
  ctx->rfis = (uint8_t *)kmalloc_aligned(256u, 256u);
  ctx->cmd_table =
      (struct ahci_cmd_table *)kmalloc_aligned(sizeof(struct ahci_cmd_table), 128u);
  ctx->identify_data = (uint16_t *)kmalloc_aligned(512u, 512u);
  const size_t bounce_bytes = AHCI_READ_RUN_MAX * AHCI_SECTOR_BYTES;
  ctx->io_bounce = (uint8_t *)kmalloc_aligned(bounce_bytes, 4096u);
  if (!ctx->cmd_list || !ctx->rfis || !ctx->cmd_table || !ctx->identify_data ||
      !ctx->io_bounce) {
    ahci_free_port_buffers(ctx);
    return -1;
  }

  for (uint32_t i = 0; i < 1024u; ++i) {
    ((uint8_t *)ctx->cmd_list)[i] = 0;
  }
  for (uint32_t i = 0; i < 256u; ++i) {
    ctx->rfis[i] = 0;
  }

  mmio_write32(&port->clb, (uint32_t)(uintptr_t)ctx->cmd_list);
  mmio_write32(&port->clbu, (uint32_t)((uint64_t)(uintptr_t)ctx->cmd_list >> 32));
  mmio_write32(&port->fb, (uint32_t)(uintptr_t)ctx->rfis);
  mmio_write32(&port->fbu, (uint32_t)((uint64_t)(uintptr_t)ctx->rfis >> 32));
  mmio_write32(&port->ie, 0u);
  mmio_write32(&port->is, 0xFFFFFFFFu);
  mmio_write32(&port->serr, 0xFFFFFFFFu);

  if (ahci_port_start(port) != 0) {
    klog(KLOG_ERROR, "[ahci] port start timeout");
    klog_hex(KLOG_ERROR, "[ahci] port.cmd=", mmio_read32(&port->cmd));
    ahci_free_port_buffers(ctx);
    return -1;
  }

  ctx->flush_command = ATA_FLUSH_NONE;
  ctx->flush_quarantined = 0;
  ctx->recovery_required = 0;
  mutex_init(&ctx->op_lock);
  ctx->initialized = 1;
  if (ahci_identify(ctx) != 0) {
    klog(KLOG_ERROR, "[ahci] identify failed");
    ctx->initialized = 0;
    if (ahci_port_stop(port) != 0) {
      ctx->recovery_required = 1;
      return -1;
    }
    mmio_write32(&port->clb, 0u);
    mmio_write32(&port->clbu, 0u);
    mmio_write32(&port->fb, 0u);
    mmio_write32(&port->fbu, 0u);
    ahci_free_port_buffers(ctx);
    return -1;
  }

  ctx->dev.name = "ahci0";
  ctx->dev.block_size = 512u;
  ctx->dev.block_count =
      ctx->lba_count > 0xFFFFFFFFULL ? 0xFFFFFFFFu : (uint32_t)ctx->lba_count;
  ctx->dev.ctx = ctx;
  ctx->dev.ops = ctx->flush_command == ATA_FLUSH_NONE
                     ? &g_ahci_block_ops
                     : &g_ahci_block_flush_ops;
  return 0;
}

int ahci_init(void) {
  struct pci_device pci_dev;
  uint16_t cmd = 0;
  uint64_t abar = 0;
  uint32_t implemented = 0;

  if (g_ahci_scanned && g_ahci_count > 0) {
    return 0;
  }
  g_ahci_scanned = 1;
  g_ahci_count = 0;
  g_ahci_hba = NULL;

  pci_init();
  if (pci_find_device(PCI_CLASS_STORAGE, PCI_SUBCLASS_SATA, &pci_dev) != 0) {
    klog(KLOG_INFO, "[ahci] no SATA controller found");
    g_ahci_scanned = 0;
    return -1;
  }
  if (pci_dev.prog_if != 0x01u) {
    klog(KLOG_WARN, "[ahci] SATA controller is not AHCI");
    g_ahci_scanned = 0;
    return -1;
  }

  cmd = pci_config_read16(pci_dev.bus, pci_dev.device, pci_dev.function,
                          PCI_COMMAND);
  cmd |= PCI_CMD_MEMORY_SPACE | PCI_CMD_BUS_MASTER;
  pci_config_write16(pci_dev.bus, pci_dev.device, pci_dev.function, PCI_COMMAND,
                     cmd);
  g_ahci_pci_dev = pci_dev;
  g_ahci_pci_valid = 1;
  g_ahci_pci_bar5 = pci_config_read32(pci_dev.bus, pci_dev.device,
                                      pci_dev.function, PCI_BAR5);

  abar = pci_read_bar64(pci_dev.bus, pci_dev.device, pci_dev.function, 5);
  if (abar == 0 || (abar & 0x1u) != 0u) {
    klog(KLOG_ERROR, "[ahci] invalid ABAR");
    g_ahci_scanned = 0;
    return -1;
  }

  g_ahci_hba = (struct ahci_hba_mem *)(uintptr_t)(abar & ~0xFULL);
  mmio_write32(&g_ahci_hba->ghc, mmio_read32(&g_ahci_hba->ghc) | AHCI_GHC_AE);

  implemented = mmio_read32(&g_ahci_hba->pi);
  klog_hex(KLOG_INFO, "[ahci] controller found, ABAR=", abar & ~0xFULL);
  klog_hex(KLOG_INFO, "[ahci] controller found, PI=", implemented);

  for (uint32_t port_no = 0; port_no < AHCI_MAX_PORTS; ++port_no) {
    struct ahci_port_ctx *ctx = NULL;
    if ((implemented & (1u << port_no)) == 0u) {
      continue;
    }
    ctx = &g_ahci_ports[g_ahci_count];
    ctx->port = &g_ahci_hba->ports[port_no];
    ctx->port_no = port_no;
    ctx->initialized = 0;
    if (!ahci_port_present(ctx->port) ||
        mmio_read32(&ctx->port->sig) != AHCI_PORT_SIG_ATA) {
      continue;
    }
    if (ahci_setup_port(ctx) != 0) {
      klog_hex(KLOG_ERROR, "[ahci] port setup failed, port=", port_no);
      continue;
    }
    g_ahci_count++;
    klog_hex(KLOG_INFO, "[ahci] SATA device ready, port=", port_no);
    klog_hex(KLOG_INFO, "[ahci] SATA device ready, sectors=", ctx->lba_count);
    if (g_ahci_count >= AHCI_MAX_PORTS) {
      break;
    }
  }

  if (g_ahci_count <= 0) {
    g_ahci_scanned = 0;
    klog(KLOG_WARN, "[ahci] no SATA device ready; retry allowed");
    return -1;
  }

  return 0;
}

int ahci_resume(void) {
  if (!g_ahci_hba || g_ahci_count <= 0) {
    return 0;
  }
  if (g_ahci_pci_valid) {
    if (g_ahci_pci_bar5 != 0u) {
      pci_config_write32(g_ahci_pci_dev.bus, g_ahci_pci_dev.device,
                         g_ahci_pci_dev.function, PCI_BAR5, g_ahci_pci_bar5);
    }
    uint16_t cmd = pci_config_read16(g_ahci_pci_dev.bus, g_ahci_pci_dev.device,
                                     g_ahci_pci_dev.function, PCI_COMMAND);
    cmd |= PCI_CMD_MEMORY_SPACE | PCI_CMD_BUS_MASTER;
    pci_config_write16(g_ahci_pci_dev.bus, g_ahci_pci_dev.device,
                       g_ahci_pci_dev.function, PCI_COMMAND, cmd);
  }
  mmio_write32(&g_ahci_hba->ghc, mmio_read32(&g_ahci_hba->ghc) | AHCI_GHC_AE);
  for (int i = 0; i < g_ahci_count; ++i) {
    struct ahci_port_ctx *ctx = &g_ahci_ports[i];
    if (!ctx->initialized || !ctx->port) continue;
    struct ahci_hba_port *port = ctx->port;
    if (ahci_port_stop(port) != 0) {
      ctx->recovery_required = 1;
      continue;
    }
    mmio_write32(&port->clb, (uint32_t)(uintptr_t)ctx->cmd_list);
    mmio_write32(&port->clbu, (uint32_t)((uint64_t)(uintptr_t)ctx->cmd_list >> 32));
    mmio_write32(&port->fb, (uint32_t)(uintptr_t)ctx->rfis);
    mmio_write32(&port->fbu, (uint32_t)((uint64_t)(uintptr_t)ctx->rfis >> 32));
    mmio_write32(&port->ie, 0u);
    mmio_write32(&port->is, 0xFFFFFFFFu);
    mmio_write32(&port->serr, 0xFFFFFFFFu);
    ahci_slot_allocator_reset(&ctx->slot_alloc);
    if (ahci_port_start(port) != 0) {
      ctx->recovery_required = 1;
    } else if (!ahci_port_present(port)) {
      (void)ahci_port_comreset(ctx);
    } else {
      ctx->recovery_required = 0;
    }
  }
  return 0;
}

int ahci_device_count(void) { return g_ahci_count; }

struct block_device *ahci_get_block_device(int index) {
  if (index < 0 || index >= g_ahci_count) {
    return NULL;
  }
  return &g_ahci_ports[index].dev;
}

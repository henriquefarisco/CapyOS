/* NVMe driver implementation for CAPYOS x86_64.
 * Minimal implementation supporting single namespace read/write.
 */
#include "arch/x86_64/smp.h"
#include "drivers/nvme.h"
#include "drivers/nvme/nvme_commands.h"
#include "drivers/nvme/nvme_queues.h"
#include "drivers/nvme/nvme_reset.h"
#include "drivers/pcie.h"
#include "drivers/storage/block_error.h"
#include "drivers/storage/storage_smoke.h"
#include "fs/block.h"
#include "kernel/log/klog.h"
#include "memory/vmm.h"
#include <stddef.h>
#include <stdint.h>

/* Slice 3E.4.B (alpha.253) — local `dbg_puts`/`dbg_hex*` helpers
 * were removed in favor of `klog(level, ...)` / `klog_hex(...)`.
 * As a side-effect this also closes a latent undefined-reference
 * to `dbg_label_hex32` (alpha.248 introduced two call sites in
 * `nvme_controller_reset` that referenced ahci.c's local helper). */

static inline void cpu_relax(void) { __asm__ volatile("pause" ::: "memory"); }

static inline void nvme_poll_pause(int spin) {
  if (spin >= 16 && (spin & 3) == 0) {
    block_device_yield();
  } else {
    cpu_relax();
  }
}

static void nvme_copy_bytes(void *dst, const void *src, uint32_t bytes) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  uint32_t i = 0u;
  if ((((uintptr_t)d ^ (uintptr_t)s) & 7u) == 0u) {
    while (i + 8u <= bytes) {
      *(uint64_t *)(void *)(d + i) = *(const uint64_t *)(const void *)(s + i);
      i += 8u;
    }
  }
  for (; i < bytes; ++i)
    d[i] = s[i];
}

/* Memory barrier */
static inline void mb(void) { __asm__ volatile("mfence" ::: "memory"); }

/* MMIO read/write */
static inline uint32_t mmio_read32(volatile void *addr) {
  return *(volatile uint32_t *)addr;
}
static inline void mmio_write32(volatile void *addr, uint32_t val) {
  *(volatile uint32_t *)addr = val;
  mb();
}
static inline __attribute__((unused)) uint64_t
mmio_read64(volatile void *addr) {
  volatile uint32_t *p = (volatile uint32_t *)addr;
  uint64_t lo = p[0];
  uint64_t hi = p[1];
  return lo | (hi << 32);
}
static inline void mmio_write64(volatile void *addr, uint64_t val) {
  volatile uint32_t *p = (volatile uint32_t *)addr;
  p[0] = (uint32_t)val;
  mb();
  p[1] = (uint32_t)(val >> 32);
  mb();
}

/* Static buffers for admin queue + identify (I/O queues live in nvme_queues.c) */
#define NVME_READY_TIMEOUT_SPINS 5000000
#define NVME_ADMIN_TIMEOUT_SPINS 20000000
#define NVME_IO_TIMEOUT_SPINS 20000000

static struct nvme_sqe g_admin_sq[NVME_QUEUE_DEPTH]
    __attribute__((aligned(4096)));
static struct nvme_cqe g_admin_cq[NVME_QUEUE_DEPTH]
    __attribute__((aligned(4096)));
static uint8_t g_identify_buf[4096] __attribute__((aligned(4096)));

static struct nvme_device g_nvme_dev;
static int g_nvme_initialized = 0;

/* Wait for controller ready */
static int nvme_wait_ready(struct nvme_device *dev, int expected) {
  volatile uint8_t *base = dev->bar;
  for (int i = 0; i < NVME_READY_TIMEOUT_SPINS; i++) {
    uint32_t csts = mmio_read32(base + NVME_CSTS);
    if (((csts & NVME_CSTS_RDY) != 0) == expected) {
      return 0;
    }
    if (csts & NVME_CSTS_CFS) {
      klog(KLOG_ERROR, "[nvme] controller fatal status");
      return -1;
    }
    cpu_relax();
  }
  klog(KLOG_ERROR, "[nvme] timeout waiting for ready");
  return -1;
}

/* Ring doorbell for submission queue */
static void nvme_ring_sq_doorbell(struct nvme_device *dev, int qid,
                                  uint16_t tail) {
  uint32_t offset = 0x1000 + (qid * 2) * dev->doorbell_stride;
  mmio_write32(dev->bar + offset, tail);
}

/* Ring doorbell for completion queue head */
static void nvme_ring_cq_doorbell(struct nvme_device *dev, int qid,
                                  uint16_t head) {
  uint32_t offset = 0x1000 + (qid * 2 + 1) * dev->doorbell_stride;
  mmio_write32(dev->bar + offset, head);
}

/* Submit admin command and wait for completion */
static int nvme_admin_cmd(struct nvme_device *dev, struct nvme_sqe *cmd,
                          struct nvme_cqe *cqe) {
  uint16_t expected_cid;
  /* Set command ID */
  expected_cid = dev->next_cid++;
  cmd->cid = expected_cid;

  /* Copy command to submission queue */
  dev->admin_sq[dev->admin_sq_tail] = *cmd;
  dev->admin_sq_tail = (dev->admin_sq_tail + 1) % NVME_QUEUE_DEPTH;
  mb();

  /* Ring doorbell */
  nvme_ring_sq_doorbell(dev, 0, dev->admin_sq_tail);

  /* Poll for completion */
  for (int i = 0; i < NVME_ADMIN_TIMEOUT_SPINS; i++) {
    volatile struct nvme_cqe *entry = &dev->admin_cq[dev->admin_cq_head];
    uint16_t status = entry->status;
    int phase = status & 1;

    if (phase == dev->admin_cq_phase) {
      mb();
      if (!nvme_io_completion_matches(expected_cid, 0u, entry->cid,
                                      entry->sq_id))
        return -1;
      /* Completion received */
      if (cqe)
        *cqe = *entry;

      dev->admin_cq_head = (dev->admin_cq_head + 1) % NVME_QUEUE_DEPTH;
      if (dev->admin_cq_head == 0) {
        dev->admin_cq_phase ^= 1;
      }
      nvme_ring_cq_doorbell(dev, 0, dev->admin_cq_head);

      /* Etapa 3 — Slice 3E.2: classify the completion so logs
       * carry a stable taxonomy. Legacy 0/-1 return preserved. */
      enum block_io_error_class cls =
          block_io_classify_nvme(status, /*timed_out=*/0);
      if (cls != BLOCK_IO_OK) {
        uint16_t sc = (status >> 1) & 0x7FF;
        klog(KLOG_ERROR, "[nvme] admin cmd failed");
        klog(KLOG_ERROR, block_io_error_class_name(cls));
        klog_hex(KLOG_ERROR, "[nvme] admin cmd sc=", sc);
        return -1;
      }
      return 0;
    }
    nvme_poll_pause(i);
  }

  {
    enum block_io_error_class cls =
        block_io_classify_nvme(0, /*timed_out=*/1);
    klog(KLOG_ERROR, "[nvme] admin cmd timeout");
    klog(KLOG_ERROR, block_io_error_class_name(cls));
  }
  return -1;
}

/* Initialize NVMe controller */
static int nvme_init_controller(struct nvme_device *dev, uint64_t bar_addr) {
  /* PCI BARs are physical addresses. Firmware may place a 64-bit BAR
   * above the kernel's identity map. Read CAP through a device mapping
   * before deriving the extent up to the I/O queue 1 completion doorbell. */
  volatile uint8_t *cap = vmm_map_device(bar_addr, 8);
  if (!cap) {
    klog(KLOG_ERROR, "[nvme] CAP mapping failed");
    return -1;
  }
  klog_hex(KLOG_INFO, "[nvme] BAR0=", bar_addr);
  dev->cap_lo = mmio_read32(cap + NVME_CAP);
  dev->cap_hi = mmio_read32(cap + NVME_CAP + 4);
  uint32_t dstrd = dev->cap_hi & 0xF;
  dev->doorbell_stride = 4u << dstrd;
  size_t extent = (size_t)nvme_queues_bar0_required_bytes(NVME_MAX_IO_QUEUES,
                                                         dev->doorbell_stride);
  dev->bar = vmm_map_device(bar_addr, extent);
  if (!dev->bar) {
    klog(KLOG_ERROR, "[nvme] register mapping failed");
    return -1;
  }

  klog_hex(KLOG_INFO, "[nvme] CAP_hi=", dev->cap_hi);
  klog_hex(KLOG_INFO, "[nvme] CAP_lo=", dev->cap_lo);
  klog_hex(KLOG_INFO, "[nvme] DSTRD=", dstrd);

  /* Disable controller */
  mmio_write32(dev->bar + NVME_CC, 0);
  if (nvme_wait_ready(dev, 0) != 0) {
    return -1;
  }

  /* Initialize queues */
  dev->admin_sq = g_admin_sq;
  dev->admin_cq = g_admin_cq;
  dev->admin_sq_tail = 0;
  dev->admin_cq_head = 0;
  dev->admin_cq_phase = 1;

  /* Zero queues */
  for (int i = 0; i < NVME_QUEUE_DEPTH; i++) {
    __builtin_memset(&g_admin_sq[i], 0, sizeof(struct nvme_sqe));
    __builtin_memset(&g_admin_cq[i], 0, sizeof(struct nvme_cqe));
  }

  /* Set admin queue addresses */
  uint64_t asq_addr = (uint64_t)(uintptr_t)dev->admin_sq;
  uint64_t acq_addr = (uint64_t)(uintptr_t)dev->admin_cq;

  mmio_write64(dev->bar + NVME_ASQ, asq_addr);
  mmio_write64(dev->bar + NVME_ACQ, acq_addr);

  /* Set admin queue attributes: size = NVME_QUEUE_DEPTH (0-based) */
  uint32_t aqa = ((NVME_QUEUE_DEPTH - 1) << 16) | (NVME_QUEUE_DEPTH - 1);
  mmio_write32(dev->bar + NVME_AQA, aqa);

  /* Enable controller */
  uint32_t cc = NVME_CC_EN | NVME_CC_CSS_NVM | NVME_CC_MPS(0) | NVME_CC_IOSQES |
                NVME_CC_IOCQES;
  mmio_write32(dev->bar + NVME_CC, cc);

  if (nvme_wait_ready(dev, 1) != 0) {
    return -1;
  }

  klog(KLOG_INFO, "[nvme] controller enabled");
  dev->next_cid = 1;
  dev->abandoned_cid = 0u;
  dev->io_queue_count = 1u;
  dev->io_queue_quarantined = 0u;
  dev->flush_indeterminate = 0u;
  dev->io_busy = 0;
  mutex_init(&dev->op_lock);
  mutex_init(&dev->reset_lock);
  nvme_queues_init_all();

  return 0;
}

/* Identify controller */
static int nvme_identify(struct nvme_device *dev) {
  struct nvme_sqe cmd;
  struct nvme_cqe cqe;

  /* Etapa 3 — Slice 3E.1: command-word construction lives in
   * src/drivers/nvme/nvme_commands.c so host tests can exercise the
   * exact layout without driving doorbells. */
  if (nvme_build_identify_ctrl_cmd(&cmd, g_identify_buf) != 0) {
    return -1;
  }

  if (nvme_admin_cmd(dev, &cmd, &cqe) != 0) {
    return -1;
  }

  struct nvme_identify_ctrl *ctrl = (struct nvme_identify_ctrl *)g_identify_buf;
  klog_hex(KLOG_INFO, "[nvme] VID=", ctrl->vid);
  klog_hex(KLOG_INFO, "[nvme] MDTS=", ctrl->mdts);

  return 0;
}

/* Identify namespace and get geometry */
static int nvme_identify_ns(struct nvme_device *dev, uint32_t nsid) {
  struct nvme_sqe cmd;
  struct nvme_cqe cqe;

  if (nvme_build_identify_ns_cmd(&cmd, g_identify_buf, nsid) != 0) {
    return -1;
  }

  if (nvme_admin_cmd(dev, &cmd, &cqe) != 0) {
    return -1;
  }

  /* Parse namespace data */
  uint64_t *ns_data = (uint64_t *)g_identify_buf;
  dev->lba_count = ns_data[0]; /* NSZE (offset 0) */

  /* Get LBA format (offset 0x1A) */
  uint8_t nlbaf = g_identify_buf[25];
  uint8_t flbas_raw = g_identify_buf[26];
  uint8_t flbas = flbas_raw & 0x0F;
  uint32_t *lbaf;
  uint8_t lba_ds;
  if (dev->lba_count == 0u || dev->lba_count > UINT32_MAX || nlbaf > 15u ||
      flbas > nlbaf || (flbas_raw & 0xF0u) != 0u)
    return -1;
  lbaf = (uint32_t *)(g_identify_buf + 128 + flbas * 4u);
  lba_ds = (uint8_t)((*lbaf >> 16) & 0xFFu);
  if ((*lbaf & 0xFFFFu) != 0u || lba_ds < 9u || lba_ds > 12u)
    return -1;
  dev->block_size = 1u << lba_ds;

  dev->nsid = nsid;

  klog_hex(KLOG_INFO, "[nvme] NS=", nsid);
  klog_hex(KLOG_INFO, "[nvme] NS LBA_COUNT=", dev->lba_count);
  klog_hex(KLOG_INFO, "[nvme] NS BLOCK_SIZE=", dev->block_size);

  return 0;
}

/* Create I/O completion queue */
static int nvme_create_io_cq(struct nvme_device *dev, uint16_t qid) {
  struct nvme_sqe cmd;
  struct nvme_cqe cqe;
  struct nvme_io_queue_slot *slot = nvme_queues_slot(qid);
  if (!slot) return -1;
  __builtin_memset(slot->cq, 0, sizeof(slot->cq));
  slot->cq_head = 0u;
  slot->cq_phase = 1u;
  if (qid == 1u) {
    dev->io_cq = slot->cq;
    dev->io_cq_head = 0u;
    dev->io_cq_phase = 1u;
  }
  if (nvme_build_create_cq_cmd(&cmd, slot->cq, qid,
                               (uint16_t)NVME_QUEUE_DEPTH) != 0) {
    return -1;
  }
  return nvme_admin_cmd(dev, &cmd, &cqe);
}

/* Create I/O submission queue */
static int nvme_create_io_sq(struct nvme_device *dev, uint16_t qid,
                             uint16_t cqid) {
  struct nvme_sqe cmd;
  struct nvme_cqe cqe;
  struct nvme_io_queue_slot *slot = nvme_queues_slot(qid);
  if (!slot) return -1;
  __builtin_memset(slot->sq, 0, sizeof(slot->sq));
  slot->sq_tail = 0u;
  if (qid == 1u) {
    dev->io_sq = slot->sq;
    dev->io_sq_tail = 0u;
  }
  if (nvme_build_create_sq_cmd(&cmd, slot->sq, qid,
                               (uint16_t)NVME_QUEUE_DEPTH, cqid) != 0) {
    return -1;
  }
  return nvme_admin_cmd(dev, &cmd, &cqe);
}

static uint32_t nvme_negotiate_io_queues(struct nvme_device *dev) {
  struct nvme_sqe cmd;
  struct nvme_cqe cqe;
  uint32_t cpus = smp_online_count();
  uint32_t want = cpus > NVME_MAX_IO_QUEUES ? NVME_MAX_IO_QUEUES
                                            : (cpus ? cpus : 1u);
  if (want <= 1u) return 1u;
  if (nvme_build_set_features_num_queues_cmd(&cmd, (uint16_t)(want - 1u),
                                             (uint16_t)(want - 1u)) != 0 ||
      nvme_admin_cmd(dev, &cmd, &cqe) != 0) {
    return 1u;
  }
  uint16_t gsq = 1u, gcq = 1u;
  nvme_parse_num_queues_completion(cqe.result, &gsq, &gcq);
  return nvme_queues_clamp_count(want, gsq, gcq);
}

static enum block_io_error_class nvme_queue_cmd_classified(
    struct nvme_device *dev, struct nvme_io_queue_slot *slot,
    struct nvme_sqe *cmd, struct nvme_cqe *cqe) {
  if (!dev || !slot || !cmd || dev->io_queue_quarantined || slot->quarantined) {
    return BLOCK_IO_ERR_PERMANENT;
  }
  uint16_t expected_cid = slot->next_cid++;
  cmd->cid = expected_cid;

  slot->sq[slot->sq_tail] = *cmd;
  slot->sq_tail = (uint16_t)((slot->sq_tail + 1u) % NVME_QUEUE_DEPTH);
  mb();
  nvme_ring_sq_doorbell(dev, slot->qid, slot->sq_tail);

  for (int i = 0; i < NVME_IO_TIMEOUT_SPINS; i++) {
    volatile struct nvme_cqe *entry = &slot->cq[slot->cq_head];
    uint16_t status = entry->status;
    int phase = status & 1;

    if (phase == slot->cq_phase) {
      mb();
      if (!nvme_io_completion_matches(expected_cid, slot->qid, entry->cid,
                                      entry->sq_id)) {
        slot->quarantined = 1u;
        slot->abandoned_cid = expected_cid;
        dev->io_queue_quarantined = 1u;
        dev->abandoned_cid = expected_cid;
        if (cmd->opcode == NVME_CMD_FLUSH) dev->flush_indeterminate = 1u;
        return BLOCK_IO_ERR_TIMEOUT;
      }
      if (cqe) *cqe = *entry;
      slot->cq_head = (uint16_t)((slot->cq_head + 1u) % NVME_QUEUE_DEPTH);
      if (slot->cq_head == 0u) slot->cq_phase ^= 1u;
      nvme_ring_cq_doorbell(dev, slot->qid, slot->cq_head);

      enum block_io_error_class cls =
          block_io_classify_nvme(status, /*timed_out=*/0);
      if (cls == BLOCK_IO_OK) {
        slot->ops_completed++;
      } else {
        klog_hex(KLOG_WARN, "[nvme] I/O cmd sc=", (status >> 1) & 0x7FFu);
      }
      return cls;
    }
    nvme_poll_pause(i);
  }
  klog(KLOG_WARN, "[nvme] I/O cmd timeout");
  slot->quarantined = 1u;
  slot->abandoned_cid = expected_cid;
  dev->io_queue_quarantined = 1u;
  dev->abandoned_cid = expected_cid;
  return block_io_classify_nvme(0, /*timed_out=*/1);
}

static uint32_t nvme_run_max_blocks(const struct nvme_device *dev);
static enum block_io_error_class nvme_rw_run_ex(struct nvme_device *dev,
                                                uint8_t opcode,
                                                uint32_t block_no,
                                                uint32_t blocks, void *rw_buf);

static int nvme_rw_blocks_range(struct nvme_device *dev, uint8_t opcode,
                                uint64_t lba, uint32_t count, void *buffer) {
  uint8_t *ptr = (uint8_t *)buffer;
  uint32_t done = 0u;
  uint32_t max_b = nvme_run_max_blocks(dev);
  while (done < count) {
    uint32_t chunk = count - done;
    if (chunk > max_b)
      chunk = max_b;
    if (nvme_rw_run_ex(dev, opcode, (uint32_t)(lba + done), chunk, ptr) !=
        BLOCK_IO_OK)
      return -1;
    ptr += chunk * dev->block_size;
    done += chunk;
  }
  return 0;
}

int nvme_read_blocks(struct nvme_device *dev, uint64_t lba, uint32_t count,
                     void *buffer) {
  return (!dev || !buffer || !count)
             ? -1
             : nvme_rw_blocks_range(dev, NVME_CMD_READ, lba, count, buffer);
}

int nvme_write_blocks(struct nvme_device *dev, uint64_t lba, uint32_t count,
                      const void *buffer) {
  return (!dev || !buffer || !count)
             ? -1
             : nvme_rw_blocks_range(dev, NVME_CMD_WRITE, lba, count,
                                    (void *)(uintptr_t)buffer);
}

/* Block device interface */
static int nvme_block_read(void *ctx, uint32_t block_no, void *buffer) {
  struct nvme_device *dev = (struct nvme_device *)ctx;
  return nvme_read_blocks(dev, block_no, 1, buffer);
}

static int nvme_block_write(void *ctx, uint32_t block_no, const void *buffer) {
  struct nvme_device *dev = (struct nvme_device *)ctx;
  return nvme_write_blocks(dev, block_no, 1, buffer);
}

/* Slice 3E.2.B — extended I/O returning the classifier. We issue a
 * single-block command, mirroring the loop that nvme_read_blocks /
 * nvme_write_blocks already perform internally; doing it here lets
 * us surface the exact class instead of collapsing to -1. */
/* Etapa 3 — Slice 3E.4 (alpha.250) + alpha.252 audit fix BUG #1.
 * The latch lives in `storage_smoke.c` (global, shared with AHCI)
 * so the marker is emitted exactly once per boot. */
static void nvme_smoke_signal_ok(void) {
  if (storage_smoke_try_latch_global(STORAGE_SMOKE_SRC_NVME)) {
    storage_smoke_emit_marker();
  }
}

static struct nvme_io_queue_slot *nvme_acquire_current_queue(
    struct nvme_device *dev) {
  if (!dev || dev->io_queue_quarantined) return NULL;
  struct cpu_info *ci = smp_current_cpu();
  uint32_t cpu_idx = ci ? ci->cpu_index : 0u;
  uint16_t qid = nvme_queues_select_qid(cpu_idx, dev->io_queue_count);
  struct nvme_io_queue_slot *slot = nvme_queues_slot(qid);
  if (!slot) slot = nvme_queues_slot(1u);
  if (!slot || slot->quarantined) return NULL;
  mutex_lock(&slot->lock);
  if (dev->io_queue_quarantined || slot->quarantined) {
    mutex_unlock(&slot->lock);
    return NULL;
  }
  return slot;
}

static uint32_t nvme_run_max_blocks(const struct nvme_device *dev) {
  uint32_t bs = (dev && dev->block_size) ? dev->block_size : 512u;
  uint32_t max_b = NVME_RUN_BUF_BYTES / bs;
  return max_b ? (max_b > 128u ? 128u : max_b) : 1u;
}

static enum block_io_error_class nvme_rw_run_ex(struct nvme_device *dev,
                                                uint8_t opcode,
                                                uint32_t block_no,
                                                uint32_t blocks, void *rw_buf) {
  struct nvme_sqe cmd;
  struct nvme_cqe cqe;
  enum block_io_error_class cls;
  struct nvme_io_queue_slot *slot;
  uint64_t prp1 = 0u, prp2 = 0u;
  uint32_t bytes;
  if (!dev || !rw_buf || dev->io_queue_quarantined || !blocks ||
      blocks > nvme_run_max_blocks(dev) ||
      (uint64_t)block_no + blocks > dev->lba_count)
    return BLOCK_IO_ERR_PERMANENT;
  slot = nvme_acquire_current_queue(dev);
  if (!slot) return BLOCK_IO_ERR_PERMANENT;
  bytes = blocks * dev->block_size;
  if (opcode == NVME_CMD_WRITE) nvme_copy_bytes(slot->bounce, rw_buf, bytes);
  nvme_queues_prepare_prp(slot, bytes, &prp1, &prp2);
  if (nvme_build_rw_run_cmd(&cmd, opcode, dev->nsid, (uint64_t)block_no,
                            blocks, prp1, prp2) != 0) {
    mutex_unlock(&slot->lock);
    return BLOCK_IO_ERR_PERMANENT;
  }
  cls = nvme_queue_cmd_classified(dev, slot, &cmd, &cqe);
  if (cls == BLOCK_IO_OK) {
    if (opcode == NVME_CMD_READ) nvme_copy_bytes(rw_buf, slot->bounce, bytes);
    nvme_smoke_signal_ok();
  }
  mutex_unlock(&slot->lock);
  return cls;
}

static enum block_io_error_class nvme_block_read_run_ex(void *opaque,
                                                        uint32_t block_no,
                                                        uint32_t blocks,
                                                        void *buffer) {
  return nvme_rw_run_ex((struct nvme_device *)opaque, NVME_CMD_READ, block_no,
                        blocks, buffer);
}

static enum block_io_error_class nvme_block_write_run_ex(void *opaque,
                                                         uint32_t block_no,
                                                         uint32_t blocks,
                                                         const void *buffer) {
  return nvme_rw_run_ex((struct nvme_device *)opaque, NVME_CMD_WRITE,
                        block_no, blocks, (void *)(uintptr_t)buffer);
}

static enum block_io_error_class nvme_block_read_ex(void *opaque,
                                                    uint32_t block_no,
                                                    void *buffer) {
  return nvme_block_read_run_ex(opaque, block_no, 1u, buffer);
}

static enum block_io_error_class nvme_block_write_ex(void *opaque,
                                                     uint32_t block_no,
                                                     const void *buffer) {
  return nvme_block_write_run_ex(opaque, block_no, 1u, buffer);
}

static enum block_io_error_class nvme_block_flush_ex(void *opaque) {
  struct nvme_device *dev = (struct nvme_device *)opaque;
  struct nvme_sqe cmd;
  enum block_io_error_class cls;
  struct nvme_io_queue_slot *slot;
  if (!dev || dev->nsid == 0u || dev->io_queue_quarantined)
    return BLOCK_IO_ERR_PERMANENT;
  slot = nvme_acquire_current_queue(dev);
  if (!slot) return BLOCK_IO_ERR_PERMANENT;
  if (nvme_build_flush_cmd(&cmd, dev->nsid) != 0) {
    mutex_unlock(&slot->lock);
    return BLOCK_IO_ERR_PERMANENT;
  }
  cls = nvme_queue_cmd_classified(dev, slot, &cmd, NULL);
  if (cls == BLOCK_IO_ERR_TIMEOUT || dev->io_queue_quarantined)
    dev->flush_indeterminate = 1u;
  mutex_unlock(&slot->lock);
  return cls;
}

/* Slice 3E.2.B — Controller Level Reset triggered by the unified
 * retry loop when it observes BLOCK_IO_ERR_TIMEOUT.
 *
 * Strategy: toggle CC.EN=0, wait for CSTS.RDY=0, then CC.EN=1 and
 * wait for CSTS.RDY=1. This is the heaviest recovery NVMe offers
 * short of NSSR; it loses in-flight commands by design, which is
 * acceptable because we only reach it after a TIMEOUT (the
 * controller already wedged).
 *
 * Per NVMe 2.0 §3.5.4 / 1.4 §7.3.1: across CC.EN toggle the
 * controller discards all I/O queue mappings. The DRAM buffers
 * (`g_admin_sq`, `g_admin_cq`, `g_io_sq`, `g_io_cq`) survive but
 * the controller's view of them does NOT — the host MUST reissue
 * Create I/O CQ + Create I/O SQ before the next I/O command, or
 * the retry will pend forever. This was alpha.251 audit BUG #2,
 * fixed in alpha.252 by calling `nvme_create_io_cq` /
 * `nvme_create_io_sq` here as part of the reset path.
 *
 * Admin queues survive because their base addresses live in the
 * AQA register, which is preserved across CC.EN unless the host
 * explicitly clears it; we do not touch AQA so the admin path is
 * usable for the Create I/O CQ/SQ commands themselves.
 *
 * Returns 0 if the controller came back ready AND the I/O queues
 * were re-registered, -1 if any step failed. */
static int nvme_controller_reset(struct nvme_device *dev) {
  uint32_t cc;
  uint32_t csts;
  struct nvme_reset_queue_state qs;
  struct nvme_reset_progress progress = {0u, 0u};
  if (!dev || !dev->bar) {
    return -1;
  }
  klog(KLOG_INFO, "[nvme] controller reset begin");
  cc = mmio_read32(dev->bar + NVME_CC);
  mmio_write32(dev->bar + NVME_CC, cc & ~NVME_CC_EN);
  /* Stage 2 spin: wait for CSTS.RDY=0 after CC.EN=0. Bail early
   * on CSTS.CFS (Controller Fatal Status) so a wedged controller
   * does not burn the full 1M-iteration budget — the host can
   * surface the failure to the upper retry loop immediately. */
  for (uint32_t spin = 0; spin < 1000000u; ++spin) {
    csts = mmio_read32(dev->bar + NVME_CSTS);
    if (nvme_reset_csts_fatal(csts)) {
      klog_hex(KLOG_ERROR, "[nvme] reset CSTS.CFS during disable, csts=",
               csts);
      return -1;
    }
    if (nvme_reset_csts_rdy_cleared(csts)) {
      break;
    }
    cpu_relax();
  }
  csts = mmio_read32(dev->bar + NVME_CSTS);
  if (nvme_reset_csts_fatal(csts)) {
    klog_hex(KLOG_ERROR, "[nvme] reset CSTS.CFS after disable, csts=", csts);
    return -1;
  }
  if (!nvme_reset_csts_rdy_cleared(csts)) {
    klog_hex(KLOG_ERROR, "[nvme] reset CSTS still RDY=", csts);
    return -1;
  }
  for (uint32_t i = 0u; i < NVME_QUEUE_DEPTH; ++i) {
    __builtin_memset(&g_admin_sq[i], 0, sizeof(g_admin_sq[i]));
    __builtin_memset(&g_admin_cq[i], 0, sizeof(g_admin_cq[i]));
  }
  dev->admin_sq = g_admin_sq;
  dev->admin_cq = g_admin_cq;
  dev->admin_sq_tail = 0u;
  dev->admin_cq_head = 0u;
  dev->admin_cq_phase = 1u;
  mmio_write32(dev->bar + NVME_AQA,
               ((NVME_QUEUE_DEPTH - 1u) << 16) | (NVME_QUEUE_DEPTH - 1u));
  mmio_write64(dev->bar + NVME_ASQ, (uint64_t)(uintptr_t)dev->admin_sq);
  mmio_write64(dev->bar + NVME_ACQ, (uint64_t)(uintptr_t)dev->admin_cq);
  mmio_write32(dev->bar + NVME_CC, cc | NVME_CC_EN);
  /* Stage 4 spin: wait for CSTS.RDY=1 after CC.EN=1. Same CFS
   * early-exit applies; a controller that comes back with CFS=1
   * means the reset itself failed and the host must escalate
   * (likely a hardware-level reset path that this driver does
   * not implement). */
  for (uint32_t spin = 0; spin < 1000000u; ++spin) {
    csts = mmio_read32(dev->bar + NVME_CSTS);
    if (nvme_reset_csts_fatal(csts)) {
      klog_hex(KLOG_ERROR, "[nvme] reset CSTS.CFS during enable, csts=",
               csts);
      return -1;
    }
    if (nvme_reset_csts_rdy_set(csts)) {
      break;
    }
    cpu_relax();
  }
  csts = mmio_read32(dev->bar + NVME_CSTS);
  if (nvme_reset_csts_fatal(csts)) {
    klog_hex(KLOG_ERROR, "[nvme] reset CSTS.CFS after enable, csts=", csts);
    return -1;
  }
  if (!nvme_reset_csts_rdy_set(csts)) {
    klog_hex(KLOG_ERROR, "[nvme] reset RDY never came back, csts=", csts);
    return -1;
  }
  /* Reprime queue tracking through the pure helper so the host
   * tests can observe the exact baseline the controller expects
   * after the CC.EN toggle (heads/tails=0, phases=1). */
  nvme_queues_reset_state();
  nvme_reset_reprime_queue_state(&qs);
  dev->admin_sq_tail = qs.admin_sq_tail;
  dev->admin_cq_head = qs.admin_cq_head;
  dev->admin_cq_phase = qs.admin_cq_phase;
  dev->io_sq_tail = qs.io_sq_tail;
  dev->io_cq_head = qs.io_cq_head;
  dev->io_cq_phase = qs.io_cq_phase;
  dev->io_queue_count = nvme_negotiate_io_queues(dev);
  for (;;) {
    enum nvme_reset_admin_action action =
        nvme_reset_next_admin_action(&progress);
    if (action == NVME_RESET_ADMIN_DONE) {
      break;
    }
    if (action == NVME_RESET_ADMIN_CREATE_IO_CQ) {
      if (nvme_create_io_cq(dev, 1) != 0) {
        klog(KLOG_ERROR,
             "[nvme] controller reset: failed to recreate I/O CQ");
        return -1;
      }
      progress.io_cq_recreated = 1u;
      continue;
    }
    if (action == NVME_RESET_ADMIN_CREATE_IO_SQ) {
      if (nvme_create_io_sq(dev, 1, 1) != 0) {
        klog(KLOG_ERROR,
             "[nvme] controller reset: failed to recreate I/O SQ");
        return -1;
      }
      progress.io_sq_recreated = 1u;
      continue;
    }
    klog(KLOG_ERROR,
         "[nvme] controller reset: unknown admin action from planner");
    return -1;
  }
  for (uint32_t q = 2u; q <= dev->io_queue_count && q <= NVME_MAX_IO_QUEUES;
       ++q) {
    if (nvme_create_io_cq(dev, (uint16_t)q) != 0 ||
        nvme_create_io_sq(dev, (uint16_t)q, (uint16_t)q) != 0) {
      dev->io_queue_count = q - 1u;
      break;
    }
  }
  klog(KLOG_INFO, "[nvme] controller reset ok (I/O queues restored)");
  return 0;
}

static int nvme_reset_op(void *opaque) {
  struct nvme_device *dev = (struct nvme_device *)opaque;
  int rc;
  if (!dev || dev->flush_indeterminate || !mutex_trylock(&dev->reset_lock))
    return -1;
  dev->io_queue_quarantined = 1u;
  mb();
  for (uint16_t q = 1u; q <= NVME_MAX_IO_QUEUES; ++q) {
    struct nvme_io_queue_slot *s = nvme_queues_slot(q);
    if (s) mutex_lock(&s->lock);
  }
  rc = nvme_controller_reset(dev);
  if (rc == 0) {
    dev->io_queue_quarantined = 0u;
    dev->abandoned_cid = 0u;
  }
  for (uint16_t q = NVME_MAX_IO_QUEUES; q >= 1u; --q) {
    struct nvme_io_queue_slot *s = nvme_queues_slot(q);
    if (s) mutex_unlock(&s->lock);
  }
  mutex_unlock(&dev->reset_lock);
  return rc;
}

static struct block_device_ops nvme_block_ops = {
    .read_block = nvme_block_read,
    .write_block = nvme_block_write,
    .read_block_ex = nvme_block_read_ex,
    .write_block_ex = nvme_block_write_ex,
    .reset = nvme_reset_op,
    .flush_ex = nvme_block_flush_ex,
    .read_run_ex = nvme_block_read_run_ex,
    .read_run_max = 128u,
    .write_run_ex = nvme_block_write_run_ex,
    .write_run_max = 128u,
};

static struct block_device g_nvme_block_dev;

int nvme_init(void) {
  struct pci_device pci_dev;

  klog(KLOG_INFO, "[nvme] scanning for NVMe controller...");

  pci_init();

  if (pci_find_nvme(&pci_dev) != 0) {
    klog(KLOG_INFO, "[nvme] no NVMe controller found");
    return -1;
  }

  klog_hex(KLOG_INFO, "[nvme] found NVMe bus=", pci_dev.bus);
  klog_hex(KLOG_INFO, "[nvme] found NVMe device=", pci_dev.device);
  klog_hex(KLOG_INFO, "[nvme] found NVMe function=", pci_dev.function);

  uint32_t raw = pci_config_read32(pci_dev.bus, pci_dev.device,
                                   pci_dev.function, PCI_BAR0);
  if ((raw & 7u) != 0 && (raw & 7u) != 4u) {
    klog(KLOG_ERROR, "[nvme] BAR0 is not a 32/64-bit memory resource");
    return -1;
  }
  uint64_t bar0 =
      pci_read_bar64(pci_dev.bus, pci_dev.device, pci_dev.function, 0);
  if (!bar0 || (bar0 & (NVME_PAGE_SIZE - 1u))) {
    klog(KLOG_ERROR, "[nvme] invalid BAR0 address");
    return -1;
  }

  uint16_t cmd = pci_config_read16(pci_dev.bus, pci_dev.device,
                                   pci_dev.function, PCI_COMMAND);
  pci_config_write16(pci_dev.bus, pci_dev.device, pci_dev.function, PCI_COMMAND,
                     cmd | PCI_CMD_MEMORY_SPACE | PCI_CMD_BUS_MASTER);

  /* Initialize controller */
  if (nvme_init_controller(&g_nvme_dev, bar0) != 0) {
    return -1;
  }

  /* Identify controller */
  if (nvme_identify(&g_nvme_dev) != 0) {
    return -1;
  }

  /* Identify namespace 1 */
  if (nvme_identify_ns(&g_nvme_dev, 1) != 0) {
    return -1;
  }

  /* Negotiate and create per-CPU I/O queues (fallback cleanly to 1 queue). */
  g_nvme_dev.io_queue_count = nvme_negotiate_io_queues(&g_nvme_dev);
  if (nvme_create_io_cq(&g_nvme_dev, 1) != 0 ||
      nvme_create_io_sq(&g_nvme_dev, 1, 1) != 0) {
    klog(KLOG_ERROR, "[nvme] failed to create primary I/O queue");
    return -1;
  }
  for (uint32_t q = 2u;
       q <= g_nvme_dev.io_queue_count && q <= NVME_MAX_IO_QUEUES; ++q) {
    if (nvme_create_io_cq(&g_nvme_dev, (uint16_t)q) != 0 ||
        nvme_create_io_sq(&g_nvme_dev, (uint16_t)q, (uint16_t)q) != 0) {
      g_nvme_dev.io_queue_count = q - 1u;
      break;
    }
  }
  klog_hex(KLOG_INFO, "[nvme] I/O queues active=", g_nvme_dev.io_queue_count);

  /* Setup block device */
  nvme_block_ops.read_run_max = nvme_run_max_blocks(&g_nvme_dev);
  nvme_block_ops.write_run_max = nvme_block_ops.read_run_max;
  g_nvme_block_dev.name = "nvme0n1";
  g_nvme_block_dev.block_size = g_nvme_dev.block_size;
  g_nvme_block_dev.block_count =
      (uint32_t)g_nvme_dev.lba_count; /* Truncate for 32-bit interface */
  g_nvme_block_dev.ctx = &g_nvme_dev;
  g_nvme_block_dev.ops = &nvme_block_ops;

  g_nvme_initialized = 1;
  klog(KLOG_INFO, "[nvme] init complete");

  return 0;
}

int nvme_device_count(void) { return g_nvme_initialized ? 1 : 0; }

struct block_device *nvme_get_block_device(int index) {
  if (index != 0 || !g_nvme_initialized) {
    return NULL;
  }
  return &g_nvme_block_dev;
}

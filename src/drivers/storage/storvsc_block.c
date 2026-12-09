#include "drivers/storage/storvsc_block.h"

#include "arch/x86_64/timebase.h"
#include "drivers/hyperv/hyperv.h"
#include "kernel/log/klog.h"

#ifndef UNIT_TEST
#include "kernel/scheduler.h"
#include "kernel/spinlock.h"
#include "kernel/task.h"
extern void *kmalloc_aligned(uint64_t size, uint64_t alignment);
extern void kfree_aligned(void *ptr);
#endif

#define STORVSC_DMA_BOUNCE_BYTES \
  (STORVSC_IO_GPA_DIRECT_MAX_PFNS * STORVSC_IO_PAGE_BYTES)
#define STORVSC_BLOCK_RUN_MAX 128u

#define STORVSC_WIRE_HDR_SIZE 12u
#define STORVSC_WIRE_UNION_OFFSET 28u /* 12B vstor hdr + 16B vmscsi hdr */
#define STORVSC_WIRE_WIN8_EXT_OFFSET 48u
#define STORVSC_SRB_SIMPLE_TAG_REQUEST 0x20u
#define STORVSC_SRB_FLAGS_DISABLE_SYNCH 0x00000008u
#define STORVSC_SRB_FLAGS_DATA_IN 0x00000040u
#define STORVSC_SRB_FLAGS_DATA_OUT 0x00000080u
#define STORVSC_SRB_TIMEOUT_SEC 60u

#define STORVSC_SENSE_KEY_ILLEGAL_REQUEST 0x05u
#define STORVSC_SENSE_KEY_UNIT_ATTENTION 0x06u
#define STORVSC_SCSI_STATUS_CHECK_CONDITION 0x02u

struct storvsc_disk_entry {
  uint8_t valid;
  uint8_t path_id;
  uint8_t target_id;
  uint8_t lun;
  uint32_t phys_block_size;
  uint64_t phys_block_count;
  char name[12];
  struct block_device dev;
};

static struct storvsc_runtime_state *g_attached_runtime = NULL;
static struct storvsc_block_transport_ops g_active_ops = {NULL, NULL};
static uint16_t g_active_major_minor = STORVSP_PROTO_WIN10;
static int g_probed = 0;
static int g_disk_count = 0;
static struct storvsc_disk_entry g_disks[STORVSC_BLOCK_MAX_DISKS];
#ifndef UNIT_TEST
static uint64_t g_next_trans_id = 0x53544F5200000001ULL;
static uint8_t *g_dma_bounce = NULL;
static struct mutex g_vmbus_io_lock = MUTEX_INIT;

static void sblk_vmbus_lock(void) {
  if (scheduler_running() && task_current()) {
    mutex_lock(&g_vmbus_io_lock);
  }
}

static void sblk_vmbus_unlock(void) {
  if (__atomic_load_n(&g_vmbus_io_lock.locked, __ATOMIC_ACQUIRE) != 0u) {
    mutex_unlock(&g_vmbus_io_lock);
  }
}
#endif

static void sblk_zero(void *dst, size_t len) {
  uint8_t *b = (uint8_t *)dst;
  size_t i = 0u;
  if (!b) return;
  while (i + 8u <= len && (((uintptr_t)(b + i)) & 7u) == 0u) {
    *(uint64_t *)(void *)(b + i) = 0ULL;
    i += 8u;
  }
  for (; i < len; ++i) b[i] = 0u;
}

static void sblk_copy(void *dst, const void *src, size_t len) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  size_t i = 0u;
  if (!d || !s) return;
  if ((((uintptr_t)d ^ (uintptr_t)s) & 7u) == 0u) {
    while (i < len && (((uintptr_t)(d + i)) & 7u) != 0u) {
      d[i] = s[i];
      ++i;
    }
    while (i + 8u <= len) {
      *(uint64_t *)(void *)(d + i) = *(const uint64_t *)(const void *)(s + i);
      i += 8u;
    }
  }
  for (; i < len; ++i) d[i] = s[i];
}

static void sblk_put_le16(uint8_t *dst, uint16_t v) {
  dst[0] = (uint8_t)(v & 0xFFu);
  dst[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void sblk_put_le32(uint8_t *dst, uint32_t v) {
  dst[0] = (uint8_t)(v & 0xFFu);
  dst[1] = (uint8_t)((v >> 8) & 0xFFu);
  dst[2] = (uint8_t)((v >> 16) & 0xFFu);
  dst[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint16_t sblk_get_le16(const uint8_t *src) {
  return (uint16_t)((uint16_t)src[0] | ((uint16_t)src[1] << 8));
}

static uint32_t sblk_get_le32(const uint8_t *src) {
  return (uint32_t)src[0] | ((uint32_t)src[1] << 8) |
         ((uint32_t)src[2] << 16) | ((uint32_t)src[3] << 24);
}

#ifndef UNIT_TEST
static uint64_t sblk_get_le64(const uint8_t *src) {
  uint64_t v = 0u;
  for (uint8_t i = 0u; i < 8u; ++i) {
    v |= ((uint64_t)src[i]) << (i * 8u);
  }
  return v;
}
#endif

size_t storvsc_wire_build_srb(uint8_t *out, size_t cap,
                              uint16_t negotiated_major_minor,
                              const struct storvsc_io_request *req) {
  int use_win8 = (negotiated_major_minor >= STORVSP_PROTO_WIN8 ||
                  negotiated_major_minor == 0u)
                     ? 1
                     : 0;
  uint16_t srb_len =
      (uint16_t)(use_win8 ? STORVSC_WIRE_SRB_WIN8_LEN
                          : STORVSC_WIRE_SRB_WIN7_LEN);
  size_t pkt_len = (size_t)STORVSC_WIRE_HDR_SIZE + (size_t)srb_len;
  uint8_t *srb = NULL;

  if (!out || !req || cap < pkt_len || req->cdb_length == 0u ||
      req->cdb_length > STORVSC_SCSI_CDB_MAX ||
      (req->data_in != STORVSC_IO_DATA_OUT &&
       req->data_in != STORVSC_IO_DATA_IN &&
       req->data_in != STORVSC_IO_DATA_UNSPECIFIED)) {
    return 0u;
  }

  sblk_zero(out, pkt_len);
  sblk_put_le32(out + 0u, STORVSP_OPERATION_EXECUTE_SRB);
  sblk_put_le32(out + 4u, STORVSP_FLAG_REQUEST_COMPLETION);
  sblk_put_le32(out + 8u, STORVSP_STATUS_SUCCESS);

  srb = out + STORVSC_WIRE_HDR_SIZE;
  sblk_put_le16(srb + 0u, srb_len);
  srb[4u] = req->port_number;
  srb[5u] = req->path_id;
  srb[6u] = req->target_id;
  srb[7u] = req->lun;
  srb[8u] = req->cdb_length;
  srb[9u] = (uint8_t)(use_win8 ? STORVSC_WIRE_SENSE_MAX : STORVSC_IO_SENSE_BYTES);
  srb[10u] = req->data_in;
  sblk_put_le32(srb + 12u, req->data_transfer_length);
  sblk_copy(out + STORVSC_WIRE_UNION_OFFSET, req->cdb, req->cdb_length);

  if (use_win8) {
    uint32_t srb_flags = STORVSC_SRB_FLAGS_DISABLE_SYNCH;
    if (req->data_transfer_length != 0u) {
      if (req->data_in == STORVSC_IO_DATA_IN) {
        srb_flags |= STORVSC_SRB_FLAGS_DATA_IN;
      } else if (req->data_in == STORVSC_IO_DATA_OUT) {
        srb_flags |= STORVSC_SRB_FLAGS_DATA_OUT;
      }
    }
    out[STORVSC_WIRE_WIN8_EXT_OFFSET + 3u] = STORVSC_SRB_SIMPLE_TAG_REQUEST;
    sblk_put_le32(out + STORVSC_WIRE_WIN8_EXT_OFFSET + 4u, srb_flags);
    sblk_put_le32(out + STORVSC_WIRE_WIN8_EXT_OFFSET + 8u,
                  STORVSC_SRB_TIMEOUT_SEC);
  }
  return pkt_len;
}

int storvsc_wire_parse_srb_completion(const uint8_t *buf, size_t len,
                                      struct storvsc_wire_completion *out,
                                      int timed_out, int device_present) {
  const uint8_t *srb = NULL;
  uint8_t copy_sense = 0u;

  if (out) {
    sblk_zero(out, sizeof(*out));
    out->error_class =
        block_io_classify_scsi(0u, 0u, timed_out, device_present);
  }
  if (!buf || !out || len < (STORVSC_WIRE_HDR_SIZE + STORVSC_WIRE_SRB_WIN7_LEN)) {
    return -1;
  }

  out->operation = sblk_get_le32(buf + 0u);
  out->flags = sblk_get_le32(buf + 4u);
  out->status = sblk_get_le32(buf + 8u);
  if (out->operation != STORVSP_OPERATION_COMPLETE_IO &&
      out->operation != STORVSP_OPERATION_EXECUTE_SRB) {
    return -2;
  }

  srb = buf + STORVSC_WIRE_HDR_SIZE;
  out->request_length = sblk_get_le16(srb + 0u);
  out->srb_status = srb[2u];
  out->scsi_status = srb[3u];
  out->sense_info_length = srb[9u];
  out->data_in = srb[10u];
  out->data_transfer_length = sblk_get_le32(srb + 12u);

  if (out->request_length < STORVSC_WIRE_SRB_WIN7_LEN) {
    return -3;
  }
  copy_sense = out->sense_info_length;
  if (copy_sense > STORVSC_WIRE_SENSE_MAX) {
    copy_sense = STORVSC_WIRE_SENSE_MAX;
  }
  if ((size_t)STORVSC_WIRE_UNION_OFFSET + copy_sense > len) {
    copy_sense = (uint8_t)(len - STORVSC_WIRE_UNION_OFFSET);
  }
  sblk_copy(out->sense_data, buf + STORVSC_WIRE_UNION_OFFSET, copy_sense);
  out->sense_key =
      storvsc_scsi_extract_sense_key(out->sense_data, copy_sense);
  out->error_class = block_io_classify_scsi(out->scsi_status, out->srb_status,
                                            timed_out, device_present);
  if (out->status != STORVSP_STATUS_SUCCESS &&
      out->error_class == BLOCK_IO_OK) {
    out->error_class = BLOCK_IO_ERR_PERMANENT;
  }
  return 0;
}

#ifndef UNIT_TEST
static uint8_t *sblk_dma_buffer(void) {
  if (!g_dma_bounce) {
    g_dma_bounce = (uint8_t *)kmalloc_aligned(STORVSC_DMA_BOUNCE_BYTES, 4096u);
  }
  return g_dma_bounce;
}

static int sblk_vmbus_exec_srb_locked(void *ctx, uint16_t major_minor,
                                      const struct storvsc_io_request *req,
                                      void *data_buf, uint32_t data_len,
                                      struct storvsc_wire_completion *out_comp) {
  struct storvsc_runtime_state *rt = (struct storvsc_runtime_state *)ctx;
  struct vmbus_channel_runtime *channel = NULL;
  uint8_t srb_pkt[STORVSP_PACKET_SIZE];
  uint8_t gpa_pkt[256];
  uint8_t rx_pkt[256];
  uint8_t *dma = NULL;
  size_t srb_len = 0u;
  uint64_t trans_id = 0u;
  int send_rc = -1;

  if (!rt || !rt->backend.channel.opened || !req || !out_comp) {
    return -1;
  }
  if (data_len > STORVSC_DMA_BOUNCE_BYTES || (data_len != 0u && !data_buf)) {
    return -2;
  }

  channel = &rt->backend.channel;
  srb_len = storvsc_wire_build_srb(srb_pkt, sizeof(srb_pkt), major_minor, req);
  if (srb_len == 0u) {
    return -3;
  }

  trans_id = g_next_trans_id++;
  if (data_len != 0u) {
    struct storvsc_io_gpa_direct_request gpa_req;
    size_t gpa_len = 0u;
    dma = sblk_dma_buffer();
    if (!dma) {
      return -4;
    }
    if (req->data_in == STORVSC_IO_DATA_OUT) {
      sblk_copy(dma, data_buf, data_len);
    } else {
      sblk_zero(dma, data_len);
    }
    sblk_zero(&gpa_req, sizeof(gpa_req));
    gpa_req.payload = srb_pkt;
    gpa_req.payload_length = (uint32_t)srb_len;
    gpa_req.data_gpa = (uint64_t)(uintptr_t)dma;
    gpa_req.data_length = data_len;
    gpa_req.transaction_id = trans_id;
    gpa_req.flags = STORVSC_IO_VMBUS_FLAG_COMPLETION_REQUESTED;
    gpa_len =
        storvsc_io_build_gpa_direct_packet(gpa_pkt, sizeof(gpa_pkt), &gpa_req);
    if (gpa_len == 0u) {
      return -5;
    }
    send_rc = vmbus_channel_runtime_send_prebuilt(channel, gpa_pkt,
                                                  (uint32_t)gpa_len);
  } else {
    send_rc = vmbus_channel_runtime_send_inband(channel, srb_pkt,
                                                (uint32_t)srb_len, trans_id);
  }
  if (send_rc != 0) {
    return -6;
  }

  const uint64_t deadline_us = x64_timebase_now_us() + 5000000ULL;
  uint32_t polls = 0u;
  for (;;) {
    for (uint32_t drain = 0u; drain < 8u; ++drain) {
      uint32_t raw_len = 0u;
      const uint8_t *payload = NULL;
      uint32_t payload_len = 0u;
      uint16_t pkt_type = 0u;
      uint64_t pkt_trans = 0u;
      int rrc = vmbus_channel_runtime_read(channel, rx_pkt,
                                           (uint32_t)sizeof(rx_pkt), &raw_len);
      if (rrc < 0) {
        return -7;
      }
      if (rrc == 0) {
        break;
      }
      if (raw_len < 16u) {
        continue;
      }
      pkt_type = sblk_get_le16(rx_pkt);
      pkt_trans = sblk_get_le64(rx_pkt + 8u);
      if (vmbus_packet_extract_payload(rx_pkt, raw_len, &payload,
                                       &payload_len) <= 0 ||
          !payload) {
        continue;
      }
      if (pkt_type != 0xBu && pkt_trans != trans_id) {
        /* Unsolicited host notification (e.g. ENUMERATE_BUS); ignore. */
        continue;
      }
      if (pkt_trans != trans_id) {
        continue;
      }
      if (storvsc_wire_parse_srb_completion(payload, payload_len, out_comp, 0,
                                            1) != 0) {
        return -8;
      }
      if (data_len != 0u && req->data_in == STORVSC_IO_DATA_IN && dma) {
        sblk_copy(data_buf, dma, data_len);
      }
      return 0;
    }
    if (x64_timebase_now_us() >= deadline_us) {
      break;
    }
    if (polls < 4u) {
      x64_timebase_wait_us(5ULL);
    } else if (scheduler_running() && task_current()) {
      block_device_yield();
    } else {
      x64_timebase_wait_us(50ULL);
    }
    ++polls;
  }

  (void)storvsc_wire_parse_srb_completion(NULL, 0u, out_comp, 1, 1);
  return -9;
}

static int sblk_vmbus_exec_srb(void *ctx, uint16_t major_minor,
                               const struct storvsc_io_request *req,
                               void *data_buf, uint32_t data_len,
                               struct storvsc_wire_completion *out_comp) {
  int rc;
  sblk_vmbus_lock();
  rc = sblk_vmbus_exec_srb_locked(ctx, major_minor, req, data_buf, data_len,
                                  out_comp);
  sblk_vmbus_unlock();
  return rc;
}
#endif

static enum block_io_error_class sblk_run_scsi(
    uint8_t path_id, uint8_t target_id, uint8_t lun, const uint8_t *cdb,
    uint8_t cdb_len, uint8_t data_in, void *data_buf, uint32_t data_len,
    struct storvsc_wire_completion *out_comp) {
  struct storvsc_io_request req;
  struct storvsc_wire_completion local_comp;

  if (!g_active_ops.exec_srb || !cdb || cdb_len == 0u) {
    return BLOCK_IO_ERR_PERMANENT;
  }

  sblk_zero(&req, sizeof(req));
  req.path_id = path_id;
  req.target_id = target_id;
  req.lun = lun;
  req.cdb_length = cdb_len;
  req.data_in = data_in;
  req.data_transfer_length = data_len;
  sblk_copy(req.cdb, cdb, cdb_len);

  for (uint32_t attempt = 0u; attempt < 4u; ++attempt) {
    sblk_zero(&local_comp, sizeof(local_comp));
    int rc = g_active_ops.exec_srb(g_active_ops.ctx, g_active_major_minor, &req,
                                   data_buf, data_len, &local_comp);
    if (out_comp) {
      *out_comp = local_comp;
    }
    if (rc != 0) {
      return local_comp.error_class != BLOCK_IO_OK ? local_comp.error_class
                                                   : BLOCK_IO_ERR_TIMEOUT;
    }
    if (local_comp.error_class == BLOCK_IO_OK) {
      return BLOCK_IO_OK;
    }
    if (local_comp.scsi_status == STORVSC_SCSI_STATUS_CHECK_CONDITION &&
        local_comp.sense_key == STORVSC_SENSE_KEY_UNIT_ATTENTION) {
      continue;
    }
    if (local_comp.error_class == BLOCK_IO_ERR_TRANSIENT) {
      continue;
    }
    return local_comp.error_class;
  }
  return local_comp.error_class != BLOCK_IO_OK ? local_comp.error_class
                                               : BLOCK_IO_ERR_PERMANENT;
}

static enum block_io_error_class sblk_rw_phys_run(
    struct storvsc_disk_entry *disk, int write, uint64_t phys_lba,
    uint32_t phys_count, void *buf) {
  uint8_t cdb[STORVSC_SCSI_CDB_MAX];
  size_t cdb_len = 0u;
  uint64_t bytes64 = 0u;

  if (!disk || !disk->valid || !buf || phys_count == 0u ||
      phys_lba >= disk->phys_block_count ||
      (uint64_t)phys_count > disk->phys_block_count - phys_lba) {
    return BLOCK_IO_ERR_PERMANENT;
  }
  bytes64 = (uint64_t)phys_count * (uint64_t)disk->phys_block_size;
  if (bytes64 == 0u || bytes64 > STORVSC_DMA_BOUNCE_BYTES) {
    return BLOCK_IO_ERR_PERMANENT;
  }
  if (phys_lba <= 0xFFFFFFFFULL && phys_count <= 0xFFFFu) {
    cdb_len = storvsc_scsi_build_rw10(cdb, sizeof(cdb), write,
                                      (uint32_t)phys_lba,
                                      (uint16_t)phys_count);
  } else {
    cdb_len =
        storvsc_scsi_build_rw16(cdb, sizeof(cdb), write, phys_lba, phys_count);
  }
  if (cdb_len == 0u) {
    return BLOCK_IO_ERR_PERMANENT;
  }
  return sblk_run_scsi(disk->path_id, disk->target_id, disk->lun, cdb,
                       (uint8_t)cdb_len,
                       write ? STORVSC_IO_DATA_OUT : STORVSC_IO_DATA_IN, buf,
                       (uint32_t)bytes64, NULL);
}

static enum block_io_error_class sblk_rw_phys(struct storvsc_disk_entry *disk,
                                              int write, uint64_t phys_lba,
                                              void *buf) {
  return sblk_rw_phys_run(disk, write, phys_lba, 1u, buf);
}

static enum block_io_error_class storvsc_block_read_ex(void *ctx,
                                                       uint32_t block_no,
                                                       void *buffer) {
  struct storvsc_disk_entry *disk = (struct storvsc_disk_entry *)ctx;
  if (!disk || !disk->valid || !buffer || block_no >= disk->dev.block_count) {
    return BLOCK_IO_ERR_PERMANENT;
  }
  if (disk->phys_block_size == 512u) {
    return sblk_rw_phys(disk, 0, (uint64_t)block_no, buffer);
  }
  if (disk->phys_block_size == 4096u) {
    uint8_t sector4k[4096];
    uint64_t phys_lba = (uint64_t)block_no / 8ULL;
    uint32_t sub = block_no % 8u;
    enum block_io_error_class cls = sblk_rw_phys(disk, 0, phys_lba, sector4k);
    if (cls != BLOCK_IO_OK) {
      return cls;
    }
    sblk_copy(buffer, sector4k + (sub * 512u), 512u);
    return BLOCK_IO_OK;
  }
  return BLOCK_IO_ERR_PERMANENT;
}

static enum block_io_error_class storvsc_block_write_ex(void *ctx,
                                                        uint32_t block_no,
                                                        const void *buffer) {
  struct storvsc_disk_entry *disk = (struct storvsc_disk_entry *)ctx;
  if (!disk || !disk->valid || !buffer || block_no >= disk->dev.block_count) {
    return BLOCK_IO_ERR_PERMANENT;
  }
  if (disk->phys_block_size == 512u) {
    return sblk_rw_phys(disk, 1, (uint64_t)block_no, (void *)buffer);
  }
  if (disk->phys_block_size == 4096u) {
    uint8_t sector4k[4096];
    uint64_t phys_lba = (uint64_t)block_no / 8ULL;
    uint32_t sub = block_no % 8u;
    enum block_io_error_class cls = sblk_rw_phys(disk, 0, phys_lba, sector4k);
    if (cls != BLOCK_IO_OK) {
      return cls;
    }
    sblk_copy(sector4k + (sub * 512u), buffer, 512u);
    return sblk_rw_phys(disk, 1, phys_lba, sector4k);
  }
  return BLOCK_IO_ERR_PERMANENT;
}

static int storvsc_block_read(void *ctx, uint32_t block_no, void *buffer) {
  return storvsc_block_read_ex(ctx, block_no, buffer) == BLOCK_IO_OK ? 0 : -1;
}

static int storvsc_block_write(void *ctx, uint32_t block_no,
                               const void *buffer) {
  return storvsc_block_write_ex(ctx, block_no, buffer) == BLOCK_IO_OK ? 0 : -1;
}

static enum block_io_error_class storvsc_block_read_run_ex(void *ctx,
                                                           uint32_t first,
                                                           uint32_t count,
                                                           void *buffer) {
  struct storvsc_disk_entry *disk = (struct storvsc_disk_entry *)ctx;
  uint8_t *dst = (uint8_t *)buffer;
  if (!disk || !disk->valid || !dst || count == 0u ||
      count > STORVSC_BLOCK_RUN_MAX || first >= disk->dev.block_count ||
      count > disk->dev.block_count - first) {
    return BLOCK_IO_ERR_PERMANENT;
  }
  if (disk->phys_block_size == 512u) {
    return sblk_rw_phys_run(disk, 0, (uint64_t)first, count, dst);
  }
  if (disk->phys_block_size == 4096u) {
    uint32_t cur = first;
    uint32_t rem = count;
    if ((cur & 7u) == 0u && (rem & 7u) == 0u) {
      return sblk_rw_phys_run(disk, 0, (uint64_t)(cur >> 3), rem >> 3, dst);
    }
    while (rem > 0u && (cur & 7u) != 0u) {
      enum block_io_error_class cls = storvsc_block_read_ex(ctx, cur, dst);
      if (cls != BLOCK_IO_OK) return cls;
      cur++;
      rem--;
      dst += 512u;
    }
    if (rem >= 8u) {
      uint32_t aligned_phys = rem >> 3;
      enum block_io_error_class cls =
          sblk_rw_phys_run(disk, 0, (uint64_t)(cur >> 3), aligned_phys, dst);
      if (cls != BLOCK_IO_OK) return cls;
      cur += aligned_phys * 8u;
      rem -= aligned_phys * 8u;
      dst += (size_t)aligned_phys * 4096u;
    }
    while (rem > 0u) {
      enum block_io_error_class cls = storvsc_block_read_ex(ctx, cur, dst);
      if (cls != BLOCK_IO_OK) return cls;
      cur++;
      rem--;
      dst += 512u;
    }
    return BLOCK_IO_OK;
  }
  return BLOCK_IO_ERR_PERMANENT;
}

static enum block_io_error_class storvsc_block_write_run_ex(void *ctx,
                                                            uint32_t first,
                                                            uint32_t count,
                                                            const void *buffer) {
  struct storvsc_disk_entry *disk = (struct storvsc_disk_entry *)ctx;
  const uint8_t *src = (const uint8_t *)buffer;
  if (!disk || !disk->valid || !src || count == 0u ||
      count > STORVSC_BLOCK_RUN_MAX || first >= disk->dev.block_count ||
      count > disk->dev.block_count - first) {
    return BLOCK_IO_ERR_PERMANENT;
  }
  if (disk->phys_block_size == 512u) {
    return sblk_rw_phys_run(disk, 1, (uint64_t)first, count, (void *)src);
  }
  if (disk->phys_block_size == 4096u) {
    uint32_t cur = first;
    uint32_t rem = count;
    if ((cur & 7u) == 0u && (rem & 7u) == 0u) {
      return sblk_rw_phys_run(disk, 1, (uint64_t)(cur >> 3), rem >> 3,
                              (void *)src);
    }
    while (rem > 0u && (cur & 7u) != 0u) {
      enum block_io_error_class cls = storvsc_block_write_ex(ctx, cur, src);
      if (cls != BLOCK_IO_OK) return cls;
      cur++;
      rem--;
      src += 512u;
    }
    if (rem >= 8u) {
      uint32_t aligned_phys = rem >> 3;
      enum block_io_error_class cls = sblk_rw_phys_run(
          disk, 1, (uint64_t)(cur >> 3), aligned_phys, (void *)src);
      if (cls != BLOCK_IO_OK) return cls;
      cur += aligned_phys * 8u;
      rem -= aligned_phys * 8u;
      src += (size_t)aligned_phys * 4096u;
    }
    while (rem > 0u) {
      enum block_io_error_class cls = storvsc_block_write_ex(ctx, cur, src);
      if (cls != BLOCK_IO_OK) return cls;
      cur++;
      rem--;
      src += 512u;
    }
    return BLOCK_IO_OK;
  }
  return BLOCK_IO_ERR_PERMANENT;
}

static enum block_io_error_class storvsc_block_flush_ex(void *ctx) {
  struct storvsc_disk_entry *disk = (struct storvsc_disk_entry *)ctx;
  uint8_t cdb[10];
  struct storvsc_wire_completion comp;
  enum block_io_error_class cls;

  if (!disk || !disk->valid) {
    return BLOCK_IO_ERR_PERMANENT;
  }
  if (storvsc_scsi_build_sync_cache_10(cdb, sizeof(cdb)) == 0u) {
    return BLOCK_IO_ERR_PERMANENT;
  }
  cls = sblk_run_scsi(disk->path_id, disk->target_id, disk->lun, cdb, 10u,
                      STORVSC_IO_DATA_UNSPECIFIED, NULL, 0u, &comp);
  if (cls != BLOCK_IO_OK &&
      comp.scsi_status == STORVSC_SCSI_STATUS_CHECK_CONDITION &&
      comp.sense_key == STORVSC_SENSE_KEY_ILLEGAL_REQUEST) {
    return BLOCK_IO_OK;
  }
  return cls;
}

static const struct block_device_ops g_storvsc_block_ops = {
    .read_block = storvsc_block_read,
    .write_block = storvsc_block_write,
    .read_block_ex = storvsc_block_read_ex,
    .write_block_ex = storvsc_block_write_ex,
    .flush_ex = storvsc_block_flush_ex,
    .read_run_ex = storvsc_block_read_run_ex,
    .read_run_max = STORVSC_BLOCK_RUN_MAX,
    .write_run_ex = storvsc_block_write_run_ex,
    .write_run_max = STORVSC_BLOCK_RUN_MAX,
};

void storvsc_block_reset(void) {
  g_probed = 0;
  g_disk_count = 0;
  sblk_zero(g_disks, sizeof(g_disks));
}

int storvsc_block_attach_runtime(struct storvsc_runtime_state *runtime) {
  if (!runtime || !storvsc_backend_is_ready(&runtime->backend)) {
    return -1;
  }
  if (g_attached_runtime != runtime) {
    storvsc_block_reset();
    g_attached_runtime = runtime;
  }
  g_active_major_minor = runtime->backend.session.negotiated_major_minor
                             ? runtime->backend.session.negotiated_major_minor
                             : STORVSP_PROTO_WIN10;
#ifndef UNIT_TEST
  g_active_ops.exec_srb = sblk_vmbus_exec_srb;
  g_active_ops.ctx = runtime;
#endif
  return 0;
}

static int sblk_probe_lun(uint8_t path_id, uint8_t target_id, uint8_t lun) {
  uint8_t cdb[16];
  uint8_t inq[36];
  uint8_t cap16[32];
  uint8_t cap10[8];
  uint64_t last_lba = 0u;
  uint32_t blk_size = 0u;
  uint64_t logical_512_blocks = 0u;
  struct storvsc_disk_entry *slot = NULL;
  size_t cdb_len = 0u;

  if (g_disk_count >= (int)STORVSC_BLOCK_MAX_DISKS) {
    return 0;
  }

  sblk_zero(inq, sizeof(inq));
  cdb_len = storvsc_scsi_build_inquiry(cdb, sizeof(cdb), 0u, 0u, sizeof(inq));
  if (sblk_run_scsi(path_id, target_id, lun, cdb, (uint8_t)cdb_len,
                    STORVSC_IO_DATA_IN, inq, sizeof(inq), NULL) != BLOCK_IO_OK) {
    return 0;
  }
  /* Qualifier (bits 7..5) must be 000b (connected), type (bits 4..0) == 0x00
   * (Direct-Access Block Device; skips 0x05 CD/DVD ISO). */
  if (((inq[0] >> 5) & 0x07u) != 0u || (inq[0] & 0x1Fu) != 0x00u) {
    return 0;
  }

  cdb_len = storvsc_scsi_build_test_unit_ready(cdb, sizeof(cdb));
  (void)sblk_run_scsi(path_id, target_id, lun, cdb, (uint8_t)cdb_len,
                      STORVSC_IO_DATA_UNSPECIFIED, NULL, 0u, NULL);

  sblk_zero(cap16, sizeof(cap16));
  cdb_len = storvsc_scsi_build_read_capacity_16(cdb, sizeof(cdb), sizeof(cap16));
  if (sblk_run_scsi(path_id, target_id, lun, cdb, (uint8_t)cdb_len,
                    STORVSC_IO_DATA_IN, cap16, sizeof(cap16),
                    NULL) != BLOCK_IO_OK ||
      storvsc_scsi_parse_read_capacity_16(cap16, sizeof(cap16), &last_lba,
                                          &blk_size) != 0) {
    uint32_t last32 = 0u;
    sblk_zero(cap10, sizeof(cap10));
    cdb_len = storvsc_scsi_build_read_capacity_10(cdb, sizeof(cdb));
    if (sblk_run_scsi(path_id, target_id, lun, cdb, (uint8_t)cdb_len,
                      STORVSC_IO_DATA_IN, cap10, sizeof(cap10),
                      NULL) != BLOCK_IO_OK ||
        storvsc_scsi_parse_read_capacity_10(cap10, sizeof(cap10), &last32,
                                            &blk_size) != 0) {
      return 0;
    }
    last_lba = (uint64_t)last32;
  }

  if (blk_size != 512u && blk_size != 4096u) {
    return 0;
  }
  logical_512_blocks =
      (blk_size == 4096u) ? ((last_lba + 1ULL) * 8ULL) : (last_lba + 1ULL);
  if (logical_512_blocks == 0ULL) {
    return 0;
  }
  if (logical_512_blocks > 0xFFFFFFFFULL) {
    logical_512_blocks = 0xFFFFFFFFULL;
  }

  slot = &g_disks[g_disk_count];
  sblk_zero(slot, sizeof(*slot));
  slot->valid = 1u;
  slot->path_id = path_id;
  slot->target_id = target_id;
  slot->lun = lun;
  slot->phys_block_size = blk_size;
  slot->phys_block_count = last_lba + 1ULL;
  slot->name[0] = 's';
  slot->name[1] = 't';
  slot->name[2] = 'o';
  slot->name[3] = 'r';
  slot->name[4] = 'v';
  slot->name[5] = 's';
  slot->name[6] = 'c';
  slot->name[7] = (char)('0' + g_disk_count);
  slot->name[8] = '\0';

  slot->dev.name = slot->name;
  slot->dev.block_size = 512u;
  slot->dev.block_count = (uint32_t)logical_512_blocks;
  slot->dev.ctx = slot;
  slot->dev.ops = &g_storvsc_block_ops;
  g_disk_count++;
  klog_hex(KLOG_INFO, "[storvsc] disk attached blocks=", logical_512_blocks);
  return 1;
}

int storvsc_block_probe_with_ops(uint16_t negotiated_major_minor,
                                 const struct storvsc_block_transport_ops *ops) {
  if (!ops || !ops->exec_srb) {
    return -1;
  }
  storvsc_block_reset();
  g_active_major_minor =
      negotiated_major_minor ? negotiated_major_minor : STORVSP_PROTO_WIN10;
  g_active_ops = *ops;

  for (uint8_t path = 0u;
       path < 2u && g_disk_count < (int)STORVSC_BLOCK_MAX_DISKS; ++path) {
    for (uint8_t target = 0u;
         target < 2u && g_disk_count < (int)STORVSC_BLOCK_MAX_DISKS; ++target) {
      for (uint8_t lun = 0u;
           lun < 64u && g_disk_count < (int)STORVSC_BLOCK_MAX_DISKS; ++lun) {
        (void)sblk_probe_lun(path, target, lun);
      }
    }
  }
  g_probed = 1;
  return g_disk_count;
}

int storvsc_block_probe(void) {
  if (g_probed && g_disk_count > 0) {
    return g_disk_count;
  }
  if (!g_active_ops.exec_srb) {
    return -1;
  }
  return storvsc_block_probe_with_ops(g_active_major_minor, &g_active_ops);
}

int storvsc_block_device_count(void) { return g_disk_count; }

struct block_device *storvsc_block_get_device(int index) {
  if (index < 0 || index >= g_disk_count || !g_disks[index].valid) {
    return NULL;
  }
  return &g_disks[index].dev;
}

#include <stdio.h>
#include <string.h>

#include "drivers/storage/storvsc_block.h"
#include "drivers/storage/storvsc_session.h"

struct mock_stor_env {
  uint8_t disk512[8 * 512];
  uint8_t disk4k[16 * 4096];
  int inject_unit_attention;
  int sync_illegal_request;
  uint32_t sync_calls;
  uint32_t rw_calls;
};

static struct mock_stor_env g_stor_env;

static void put_be32(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)((v >> 24) & 0xFFu);
  p[1] = (uint8_t)((v >> 16) & 0xFFu);
  p[2] = (uint8_t)((v >> 8) & 0xFFu);
  p[3] = (uint8_t)(v & 0xFFu);
}

static void put_be64(uint8_t *p, uint64_t v) {
  for (int i = 0; i < 8; ++i) {
    p[7 - i] = (uint8_t)((v >> (i * 8)) & 0xFFu);
  }
}

static uint32_t get_be32(const uint8_t *p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
         ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void put_le16(uint8_t *p, uint16_t v) {
  p[0] = (uint8_t)(v & 0xFFu);
  p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void put_le32(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)(v & 0xFFu);
  p[1] = (uint8_t)((v >> 8) & 0xFFu);
  p[2] = (uint8_t)((v >> 16) & 0xFFu);
  p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static int mock_exec_srb(void *ctx, uint16_t major_minor,
                         const struct storvsc_io_request *req, void *data_buf,
                         uint32_t data_len,
                         struct storvsc_wire_completion *out_comp) {
  struct mock_stor_env *env = (struct mock_stor_env *)ctx;
  uint8_t op = req->cdb[0];
  (void)major_minor;

  memset(out_comp, 0, sizeof(*out_comp));
  out_comp->operation = STORVSP_OPERATION_COMPLETE_IO;
  out_comp->status = STORVSP_STATUS_SUCCESS;
  out_comp->request_length = STORVSC_WIRE_SRB_WIN8_LEN;
  out_comp->srb_status = 0x01u; /* SRB_STATUS_SUCCESS */
  out_comp->scsi_status = 0x00u;
  out_comp->error_class = BLOCK_IO_OK;

  /* Populate:
   * - (0,0,0): 512B disk (8 blocks)
   * - (0,0,1): DVD-ROM (0x05) -> must be skipped
   * - (1,1,12): 4096B disk at higher Hyper-V LUN + DATA_OVERRUN INQUIRY
   */
  int is_disk512 =
      (req->path_id == 0u && req->target_id == 0u && req->lun == 0u);
  int is_cdrom =
      (req->path_id == 0u && req->target_id == 0u && req->lun == 1u);
  int is_disk4k =
      (req->path_id == 1u && req->target_id == 1u && req->lun == 12u);

  if (!is_disk512 && !is_cdrom && !is_disk4k) {
    out_comp->srb_status = 0x20u; /* SRB_STATUS_INVALID_LUN */
    out_comp->error_class = BLOCK_IO_ERR_DEVICE_GONE;
    return 0;
  }

  if (env->inject_unit_attention && op != STORVSC_SCSI_OP_INQUIRY) {
    env->inject_unit_attention = 0;
    out_comp->srb_status = 0x04u;
    out_comp->scsi_status = 0x02u;
    out_comp->sense_key = 0x06u; /* UNIT ATTENTION */
    out_comp->error_class = BLOCK_IO_ERR_PERMANENT;
    return 0;
  }

  if (op == STORVSC_SCSI_OP_INQUIRY && data_buf && data_len >= 36u) {
    memset(data_buf, 0, data_len);
    ((uint8_t *)data_buf)[0] = is_cdrom ? 0x05u : 0x00u;
    if (is_disk4k) {
      /* Simulate Windows StorVSP DATA_OVERRUN (0x12) on 36B INQUIRY. */
      out_comp->srb_status = 0x12u;
      out_comp->error_class = block_io_classify_scsi(0x00u, 0x12u, 0, 1);
    }
    return 0;
  }
  if (op == STORVSC_SCSI_OP_TEST_UNIT_READY) {
    return 0;
  }
  if (op == STORVSC_SCSI_OP_READ_CAPACITY_16 && data_buf &&
      data_len >= 12u) {
    memset(data_buf, 0, data_len);
    if (is_disk512) {
      put_be64((uint8_t *)data_buf, 7ULL);
      put_be32((uint8_t *)data_buf + 8u, 512u);
    } else if (is_disk4k) {
      put_be64((uint8_t *)data_buf, 15ULL);
      put_be32((uint8_t *)data_buf + 8u, 4096u);
    }
    return 0;
  }
  if (op == STORVSC_SCSI_OP_READ_10 || op == STORVSC_SCSI_OP_WRITE_10) {
    uint32_t lba = get_be32(&req->cdb[2]);
    uint16_t cnt = (uint16_t)(((uint16_t)req->cdb[7] << 8) | req->cdb[8]);
    env->rw_calls++;
    if (is_disk512 && cnt > 0u && lba + cnt <= 8u &&
        data_len == (uint32_t)cnt * 512u && data_buf) {
      if (op == STORVSC_SCSI_OP_READ_10) {
        memcpy(data_buf, env->disk512 + lba * 512u, data_len);
      } else {
        memcpy(env->disk512 + lba * 512u, data_buf, data_len);
      }
      return 0;
    }
    if (is_disk4k && cnt > 0u && lba + cnt <= 16u &&
        data_len == (uint32_t)cnt * 4096u && data_buf) {
      if (op == STORVSC_SCSI_OP_READ_10) {
        memcpy(data_buf, env->disk4k + lba * 4096u, data_len);
      } else {
        memcpy(env->disk4k + lba * 4096u, data_buf, data_len);
      }
      return 0;
    }
    out_comp->error_class = BLOCK_IO_ERR_PERMANENT;
    return 0;
  }
  if (op == STORVSC_SCSI_OP_SYNCHRONIZE_CACHE_10) {
    env->sync_calls++;
    if (env->sync_illegal_request) {
      out_comp->scsi_status = 0x02u;
      out_comp->sense_key = 0x05u; /* ILLEGAL REQUEST */
      out_comp->error_class = BLOCK_IO_ERR_PERMANENT;
    }
    return 0;
  }
  out_comp->error_class = BLOCK_IO_ERR_PERMANENT;
  return 0;
}

int run_storvsc_block_tests(void) {
  int fails = 0;
  uint8_t srb_buf[128];
  struct storvsc_io_request req;
  struct storvsc_wire_completion comp;

  memset(&req, 0, sizeof(req));
  req.lun = 2u;
  req.cdb_length = 6u;
  req.data_in = STORVSC_IO_DATA_IN;
  req.data_transfer_length = 36u;
  req.cdb[0] = STORVSC_SCSI_OP_INQUIRY;

  if (storvsc_wire_build_srb(srb_buf, sizeof(srb_buf), STORVSP_PROTO_WIN10,
                             &req) != 64u ||
      srb_buf[12] != 52u || srb_buf[19] != 2u || srb_buf[21] != 20u ||
      srb_buf[51] != 0x20u) {
    printf("[storvsc_block] Win10 SRB wire format mismatch\n");
    fails++;
  }
  if (storvsc_wire_build_srb(srb_buf, sizeof(srb_buf), STORVSP_PROTO_WIN7,
                             &req) != 48u ||
      srb_buf[12] != 36u || srb_buf[21] != 18u) {
    printf("[storvsc_block] Win7 SRB wire format mismatch\n");
    fails++;
  }
  if (storvsc_wire_build_srb(NULL, sizeof(srb_buf), STORVSP_PROTO_WIN10,
                             &req) != 0u ||
      storvsc_wire_build_srb(srb_buf, 40u, STORVSP_PROTO_WIN10, &req) != 0u) {
    printf("[storvsc_block] SRB bounds check failed\n");
    fails++;
  }

  memset(srb_buf, 0, sizeof(srb_buf));
  put_le32(srb_buf + 0u, STORVSP_OPERATION_COMPLETE_IO);
  put_le32(srb_buf + 8u, STORVSP_STATUS_SUCCESS);
  put_le16(srb_buf + 12u, STORVSC_WIRE_SRB_WIN8_LEN);
  srb_buf[14] = 0x04u;
  srb_buf[15] = 0x02u; /* CHECK CONDITION */
  srb_buf[21] = 18u;
  srb_buf[28] = 0x70u;
  srb_buf[30] = 0x05u; /* ILLEGAL REQUEST */
  if (storvsc_wire_parse_srb_completion(srb_buf, 64u, &comp, 0, 1) != 0 ||
      comp.sense_key != 0x05u || comp.scsi_status != 0x02u) {
    printf("[storvsc_block] SRB completion sense parse failed\n");
    fails++;
  }

  /* Verify StorVSP version step-down fallback */
  {
    struct storvsc_session_state sstate;
    uint8_t pkt[STORVSP_PACKET_SIZE];
    storvsc_session_init(&sstate, STORVSP_PROTO_WIN10);
    (void)storvsc_session_build_next(&sstate, pkt, sizeof(pkt));
    put_le32(pkt + 0u, STORVSP_OPERATION_COMPLETE_IO);
    (void)storvsc_session_handle_response(&sstate, pkt, sizeof(pkt));
    (void)storvsc_session_build_next(&sstate, pkt, sizeof(pkt));
    put_le32(pkt + 0u, STORVSP_OPERATION_COMPLETE_IO);
    put_le32(pkt + 8u, STORVSP_STATUS_REVISION_MISMATCH);
    if (storvsc_session_handle_response(&sstate, pkt, sizeof(pkt)) != 1 ||
        sstate.phase != STORVSC_SESSION_WAIT_VERSION ||
        sstate.requested_major_minor != STORVSP_PROTO_WIN8_1) {
      printf("[storvsc_block] StorVSP protocol fallback failed\n");
      fails++;
    }
  }

  memset(&g_stor_env, 0, sizeof(g_stor_env));
  for (size_t i = 0; i < sizeof(g_stor_env.disk4k); ++i) {
    g_stor_env.disk4k[i] = (uint8_t)(i & 0xFFu);
  }
  {
    struct storvsc_block_transport_ops ops = {mock_exec_srb, &g_stor_env};
    uint8_t sec_in[512];
    uint8_t sec_out[512];

    if (storvsc_block_probe_with_ops(STORVSP_PROTO_WIN10, &ops) != 2) {
      printf("[storvsc_block] expected 2 disks (skipping CD-ROM)\n");
      fails++;
    }
    struct block_device *d512 = storvsc_block_get_device(0);
    struct block_device *d4k = storvsc_block_get_device(1);
    if (!d512 || !d4k || d512->block_count != 8u || d4k->block_count != 128u) {
      printf("[storvsc_block] probed geometry mismatch\n");
      fails++;
    } else {
      memset(sec_in, 0xA5, sizeof(sec_in));
      g_stor_env.inject_unit_attention = 1;
      if (block_device_write(d512, 3u, sec_in) != 0 ||
          block_device_read(d512, 3u, sec_out) != 0 ||
          memcmp(sec_in, sec_out, sizeof(sec_in)) != 0) {
        printf("[storvsc_block] 512B R/W or UNIT ATTENTION retry failed\n");
        fails++;
      }
      if (block_device_read(d512, 8u, sec_out) == 0) {
        printf("[storvsc_block] out-of-bounds LBA was not rejected\n");
        fails++;
      }

      /* 4096B read-modify-write on logical 512B block 11 (phys 1, sub 3) */
      memset(sec_in, 0x5A, sizeof(sec_in));
      if (block_device_write(d4k, 11u, sec_in) != 0 ||
          block_device_read(d4k, 11u, sec_out) != 0 ||
          memcmp(sec_in, sec_out, sizeof(sec_in)) != 0 ||
          block_device_read(d4k, 10u, sec_out) != 0 ||
          sec_out[0] != g_stor_env.disk4k[4096u + 2u * 512u]) {
        printf("[storvsc_block] 4096B RMW sub-sector isolation failed\n");
        fails++;
      }

      g_stor_env.sync_illegal_request = 1;
      if (block_device_flush_ex(d4k) != BLOCK_IO_OK ||
          block_device_flush(d4k) != 0 || g_stor_env.sync_calls != 2u) {
        printf("[storvsc_block] SYNCHRONIZE CACHE(10) flush handling failed\n");
        fails++;
      }

      /* Aligned 64 KiB CapyFS v3 extent (16 x 4096B via chunk_wrapper -> 128 x 512B):
       * verify exact VMBus SCSI SRB reduction vs legacy 512B sector RMW! */
      {
        static uint8_t ext_in[65536];
        static uint8_t ext_out[65536];
        for (size_t i = 0; i < sizeof(ext_in); ++i) {
          ext_in[i] = (uint8_t)((i * 13u + 7u) & 0xFFu);
        }
        memset(ext_out, 0, sizeof(ext_out));

        /* 1. Legacy unbatched 512B sector writes for 64 KiB (128 sectors):
         * each 512B write performs 1 READ_10(4K) + 1 WRITE_10(4K) = 256 SRBs
         * (and 512 SRBs when preceded by legacy v2 block zero-fill). */
        g_stor_env.rw_calls = 0u;
        for (uint32_t s = 0u; s < 128u; ++s) {
          if (block_device_write(d4k, s, ext_in + (size_t)s * 512u) != 0) {
            fails++;
            break;
          }
        }
        uint32_t unbatched_srbs = g_stor_env.rw_calls;
        if (unbatched_srbs != 256u) {
          printf("[storvsc_block] expected 256 legacy RMW SRBs for 64 KiB, got %u\n",
                 unbatched_srbs);
          fails++;
        }

        /* 2. CapyFS v3 64 KiB extent write through chunk_wrapper (4096 -> 512):
         * dispatches in 1 single 64 KiB WRITE_10 SRB (256x reduction per pass,
         * 512x vs legacy zero-fill + payload write)! */
        struct block_device *c4k = block_chunked_wrap(d4k, 4096u);
        if (!c4k || c4k->block_count != 16u) {
          printf("[storvsc_block] chunk_wrapper(4096) setup failed\n");
          fails++;
        } else {
          g_stor_env.rw_calls = 0u;
          if (block_device_write_run(c4k, 0u, 16u, ext_in) != 0 ||
              g_stor_env.rw_calls != 1u ||
              block_device_read_run(c4k, 0u, 16u, ext_out) != 0 ||
              g_stor_env.rw_calls != 2u ||
              memcmp(ext_in, ext_out, sizeof(ext_in)) != 0) {
            printf("[storvsc_block] 64 KiB chunk_wrapper -> 4K SRB coalescing failed (calls=%u)\n",
                   g_stor_env.rw_calls);
            fails++;
          }
        }
      }
    }
  }

  if (fails == 0) {
    printf("[tests] storvsc_block OK\n");
  }
  return fails;
}

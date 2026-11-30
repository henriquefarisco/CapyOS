#ifndef DRIVERS_STORAGE_STORVSC_BLOCK_H
#define DRIVERS_STORAGE_STORVSC_BLOCK_H

#include "drivers/storage/storvsc_io.h"
#include "drivers/storage/storvsc_runtime.h"
#include "fs/block.h"

#include <stddef.h>
#include <stdint.h>

#define STORVSC_BLOCK_MAX_DISKS 4u
#define STORVSC_WIRE_SENSE_MAX 20u
#define STORVSC_WIRE_SRB_WIN7_LEN 36u
#define STORVSC_WIRE_SRB_WIN8_LEN 52u

struct storvsc_wire_completion {
  uint32_t operation;
  uint32_t flags;
  uint32_t status;
  uint16_t request_length;
  uint8_t srb_status;
  uint8_t scsi_status;
  uint8_t sense_info_length;
  uint8_t sense_key;
  uint8_t data_in;
  uint32_t data_transfer_length;
  uint8_t sense_data[STORVSC_WIRE_SENSE_MAX];
  enum block_io_error_class error_class;
};

struct storvsc_block_transport_ops {
  int (*exec_srb)(void *ctx, uint16_t major_minor,
                  const struct storvsc_io_request *req, void *data_buf,
                  uint32_t data_len, struct storvsc_wire_completion *out_comp);
  void *ctx;
};

size_t storvsc_wire_build_srb(uint8_t *out, size_t cap,
                              uint16_t negotiated_major_minor,
                              const struct storvsc_io_request *req);
int storvsc_wire_parse_srb_completion(const uint8_t *buf, size_t len,
                                      struct storvsc_wire_completion *out,
                                      int timed_out, int device_present);

void storvsc_block_reset(void);
int storvsc_block_attach_runtime(struct storvsc_runtime_state *runtime);
int storvsc_block_probe_with_ops(uint16_t negotiated_major_minor,
                                 const struct storvsc_block_transport_ops *ops);
int storvsc_block_probe(void);
int storvsc_block_device_count(void);
struct block_device *storvsc_block_get_device(int index);

#endif /* DRIVERS_STORAGE_STORVSC_BLOCK_H */

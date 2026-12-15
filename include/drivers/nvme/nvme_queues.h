#ifndef DRIVERS_NVME_NVME_QUEUES_H
#define DRIVERS_NVME_NVME_QUEUES_H

#include <stdint.h>

#include "drivers/nvme.h"
#ifndef UNIT_TEST
#include "kernel/spinlock.h"
#endif

#define NVME_MAX_IO_QUEUES 4u
#define NVME_QUEUE_DEPTH 64u
#define NVME_PAGE_SIZE 4096u
#define NVME_RUN_BUF_BYTES 65536u

struct nvme_io_queue_slot {
  struct nvme_sqe sq[NVME_QUEUE_DEPTH] __attribute__((aligned(4096)));
  struct nvme_cqe cq[NVME_QUEUE_DEPTH] __attribute__((aligned(4096)));
  uint8_t bounce[NVME_RUN_BUF_BYTES] __attribute__((aligned(4096)));
  uint64_t prp_list[512] __attribute__((aligned(4096)));
  uint16_t qid;
  uint16_t sq_tail;
  uint16_t cq_head;
  uint8_t cq_phase;
  uint8_t quarantined;
  uint16_t next_cid;
  uint16_t abandoned_cid;
  uint64_t ops_completed;
#ifndef UNIT_TEST
  struct mutex lock;
#endif
};

uint32_t nvme_queues_clamp_count(uint32_t online_cpus, uint16_t granted_sq,
                                 uint16_t granted_cq);
uint16_t nvme_queues_select_qid(uint32_t cpu_index, uint32_t io_queue_count);
uint64_t nvme_queues_bar0_required_bytes(uint32_t io_queue_count,
                                         uint32_t doorbell_stride);

#ifndef UNIT_TEST
void nvme_queues_init_all(void);
void nvme_queues_reset_state(void);
struct nvme_io_queue_slot *nvme_queues_slot(uint16_t qid);
void nvme_queues_prepare_prp(struct nvme_io_queue_slot *slot, uint32_t bytes,
                             uint64_t *prp1, uint64_t *prp2);
#endif

#endif /* DRIVERS_NVME_NVME_QUEUES_H */

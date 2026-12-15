#include "drivers/nvme/nvme_queues.h"

#include <stddef.h>

uint32_t nvme_queues_clamp_count(uint32_t online_cpus, uint16_t granted_sq,
                                 uint16_t granted_cq) {
  uint32_t n = online_cpus;
  if (n == 0u) n = 1u;
  if (n > NVME_MAX_IO_QUEUES) n = NVME_MAX_IO_QUEUES;
  if (granted_sq > 0u && (uint32_t)granted_sq < n) n = granted_sq;
  if (granted_cq > 0u && (uint32_t)granted_cq < n) n = granted_cq;
  return n == 0u ? 1u : n;
}

uint16_t nvme_queues_select_qid(uint32_t cpu_index, uint32_t io_queue_count) {
  if (io_queue_count <= 1u) {
    return 1u;
  }
  uint32_t count =
      io_queue_count > NVME_MAX_IO_QUEUES ? NVME_MAX_IO_QUEUES : io_queue_count;
  return (uint16_t)(1u + (cpu_index % count));
}

uint64_t nvme_queues_bar0_required_bytes(uint32_t io_queue_count,
                                         uint32_t doorbell_stride) {
  uint32_t q = io_queue_count == 0u ? 1u : io_queue_count;
  uint64_t stride = doorbell_stride == 0u ? 4ULL : (uint64_t)doorbell_stride;
  return 0x1000ULL + (2ULL * (1ULL + (uint64_t)q)) * stride + 4ULL;
}

#ifndef UNIT_TEST
static struct nvme_io_queue_slot g_nvme_io_queues[NVME_MAX_IO_QUEUES];

void nvme_queues_reset_state(void) {
  for (uint32_t q = 0u; q < NVME_MAX_IO_QUEUES; ++q) {
    struct nvme_io_queue_slot *s = &g_nvme_io_queues[q];
    __builtin_memset(s->sq, 0, sizeof(s->sq));
    __builtin_memset(s->cq, 0, sizeof(s->cq));
    s->qid = (uint16_t)(q + 1u);
    s->sq_tail = 0u;
    s->cq_head = 0u;
    s->cq_phase = 1u;
    s->quarantined = 0u;
    s->next_cid = 1u;
    s->abandoned_cid = 0u;
    s->ops_completed = 0u;
  }
}

void nvme_queues_init_all(void) {
  nvme_queues_reset_state();
  for (uint32_t q = 0u; q < NVME_MAX_IO_QUEUES; ++q) {
    mutex_init(&g_nvme_io_queues[q].lock);
  }
}

struct nvme_io_queue_slot *nvme_queues_slot(uint16_t qid) {
  if (qid == 0u || qid > NVME_MAX_IO_QUEUES) return NULL;
  return &g_nvme_io_queues[qid - 1u];
}

void nvme_queues_prepare_prp(struct nvme_io_queue_slot *slot, uint32_t bytes,
                             uint64_t *prp1, uint64_t *prp2) {
  uint64_t base = (uint64_t)(uintptr_t)slot->bounce;
  uint32_t pages = (bytes + NVME_PAGE_SIZE - 1u) / NVME_PAGE_SIZE;
  *prp1 = base;
  if (pages <= 1u) {
    *prp2 = 0u;
  } else if (pages == 2u) {
    *prp2 = base + NVME_PAGE_SIZE;
  } else {
    for (uint32_t p = 1u; p < pages; ++p) {
      slot->prp_list[p - 1u] = base + (uint64_t)p * NVME_PAGE_SIZE;
    }
    *prp2 = (uint64_t)(uintptr_t)slot->prp_list;
  }
}
#endif

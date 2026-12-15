#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "drivers/nvme.h"
#include "drivers/nvme/nvme_commands.h"
#include "drivers/nvme/nvme_queues.h"

int main(void) {
  struct nvme_sqe cmd;

  /* 1. NULL cmd rejected cleanly. */
  assert(nvme_build_set_features_num_queues_cmd(NULL, 3u, 3u) != 0);

  /* 2. Set Features (FID=0x07 Number of Queues): 0-based nsqa/ncqa fields. */
  memset(&cmd, 0xAA, sizeof(cmd));
  assert(nvme_build_set_features_num_queues_cmd(&cmd, 0u, 0u) == 0);
  assert(cmd.opcode == NVME_ADMIN_SET_FEATURES_OP);
  assert(cmd.cdw10 == NVME_FEAT_NUM_QUEUES);
  assert(cmd.cdw11 == 0u);

  memset(&cmd, 0xAA, sizeof(cmd));
  assert(nvme_build_set_features_num_queues_cmd(&cmd, 3u, 3u) == 0);
  assert(cmd.opcode == NVME_ADMIN_SET_FEATURES_OP);
  assert(cmd.cdw10 == NVME_FEAT_NUM_QUEUES);
  assert(cmd.cdw11 == ((3u << 16) | 3u));

  /* 3. Completion parser decodes 0-based fields + NULL handling. */
  uint16_t sq = 0u, cq = 0u;
  nvme_parse_num_queues_completion(0u, &sq, &cq);
  assert(sq == 1u && cq == 1u);
  nvme_parse_num_queues_completion((5u << 16) | 3u, &sq, &cq);
  assert(sq == 4u && cq == 6u);
  cq = 99u;
  nvme_parse_num_queues_completion(0u, NULL, &cq);
  assert(cq == 1u);

  /* 4. Clamp count enforces NVME_MAX_IO_QUEUES (4) and min controller grant. */
  assert(nvme_queues_clamp_count(0u, 8u, 8u) == 1u);
  assert(nvme_queues_clamp_count(8u, 8u, 8u) == NVME_MAX_IO_QUEUES);
  assert(nvme_queues_clamp_count(4u, 2u, 6u) == 2u);
  assert(nvme_queues_clamp_count(4u, 6u, 3u) == 3u);

  /* 5. Per-CPU queue selection is deterministic round-robin 1..count. */
  assert(nvme_queues_select_qid(0u, 0u) == 1u);
  assert(nvme_queues_select_qid(3u, 1u) == 1u);
  assert(nvme_queues_select_qid(0u, 4u) == 1u);
  assert(nvme_queues_select_qid(1u, 4u) == 2u);
  assert(nvme_queues_select_qid(2u, 4u) == 3u);
  assert(nvme_queues_select_qid(3u, 4u) == 4u);
  assert(nvme_queues_select_qid(4u, 4u) == 1u);

  /* 6. BAR0 size covers all queue doorbells cleanly. */
  uint64_t b1 = nvme_queues_bar0_required_bytes(1u, 4u);
  uint64_t b4 = nvme_queues_bar0_required_bytes(4u, 4u);
  assert(b4 > b1);
  assert(b4 >= 0x1000u + 10u * 4u + 4u);

  puts("[ok] test_nvme_multiqueue");
  return 0;
}

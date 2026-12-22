#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "drivers/storage/ahci_commands.h"
#include "drivers/storage/ahci_dispatch.h"
#include "drivers/storage/ahci_ncq.h"

int main(void) {
  uint8_t cfis[64];

  /* 1. NCQ FIS builder checks invalid params and encodes Features=count, SC=tag<<3. */
  assert(ahci_build_ncq_fis(NULL, ATA_CMD_READ_FPDMA_QUEUED, 0ULL, 1u, 0u) != 0);
  assert(ahci_build_ncq_fis(cfis, ATA_CMD_READ_FPDMA_QUEUED, 0ULL, 1u, 32u) != 0);
  assert(ahci_build_ncq_fis(cfis, ATA_CMD_READ_FPDMA_QUEUED, 0ULL, 0u, 0u) != 0);

  memset(cfis, 0xFF, sizeof(cfis));
  assert(ahci_build_ncq_fis(cfis, ATA_CMD_WRITE_FPDMA_QUEUED,
                            0x001122334455ULL, 0x0208u, 5u) == 0);
  assert(cfis[0] == AHCI_FIS_TYPE_REG_H2D);
  assert(cfis[1] == 0x80u);
  assert(cfis[2] == ATA_CMD_WRITE_FPDMA_QUEUED);
  assert(cfis[3] == 0x08u);
  assert(cfis[11] == 0x02u);
  assert(cfis[4] == 0x55u && cfis[5] == 0x44u && cfis[6] == 0x33u);
  assert(cfis[7] == 0x40u);
  assert(cfis[8] == 0x22u && cfis[9] == 0x11u && cfis[10] == 0x00u);
  assert(cfis[12] == (uint8_t)(5u << 3));

  /* 2. NCQ dispatch tick requires both PxSACT and PxCI clear for completion. */
  uint32_t bit = (1u << 3);
  assert(ahci_dispatch_classify_ncq_tick(bit, 0u, 0u, 0u, bit) ==
         AHCI_DISPATCH_INFLIGHT);
  assert(ahci_dispatch_classify_ncq_tick(0u, bit, 0u, 0u, bit) ==
         AHCI_DISPATCH_INFLIGHT);
  assert(ahci_dispatch_classify_ncq_tick(bit, bit, (1u << 30), 0u, bit) ==
         AHCI_DISPATCH_ABORTED);
  assert(ahci_dispatch_classify_ncq_tick(bit, 0u, 0u, 0x01u, bit) ==
         AHCI_DISPATCH_ABORTED);
  assert(ahci_dispatch_classify_ncq_tick(0u, 0u, 0u, 0u, bit) ==
         AHCI_DISPATCH_COMPLETED);

  /* 3. NCQ depth negotiation obeys CAP.SNCQ, IDENTIFY word 76[8], and clamp 8. */
  uint16_t ident[256];
  memset(ident, 0, sizeof(ident));
  uint32_t cap_no_sncq = 31u; /* 32 slots, SNCQ=0 */
  uint32_t cap_sncq_32 = (1u << 30) | 31u;
  uint32_t cap_sncq_4 = (1u << 30) | 3u;
  assert(ahci_ncq_negotiate_depth(cap_no_sncq, ident) == 1u);
  assert(ahci_ncq_negotiate_depth(cap_sncq_32, NULL) == 1u);
  assert(ahci_ncq_negotiate_depth(cap_sncq_32, ident) == 1u);

  ident[76] = (1u << 8);
  ident[75] = 31u; /* device depth 32 -> clamped to AHCI_NCQ_MAX_SLOTS (8) */
  assert(ahci_ncq_negotiate_depth(cap_sncq_32, ident) == AHCI_NCQ_MAX_SLOTS);
  assert(ahci_ncq_is_enabled(AHCI_NCQ_MAX_SLOTS) == 1);
  assert(ahci_ncq_negotiate_depth(cap_sncq_4, ident) == 4u);
  ident[75] = 2u; /* device depth 3 */
  assert(ahci_ncq_negotiate_depth(cap_sncq_32, ident) == 3u);

  /* 4. Multi-slot command table pool alignment & preparation. */
  uint32_t stride = ahci_ncq_slot_table_stride();
  assert(stride >= sizeof(struct ahci_cmd_table));
  assert((stride & 127u) == 0u);
  uint8_t pool[AHCI_NCQ_MAX_SLOTS * 256u + 128u];
  uintptr_t aligned_base = ((uintptr_t)pool + 127u) & ~(uintptr_t)127u;
  struct ahci_cmd_header headers[AHCI_NCQ_MAX_SLOTS];
  struct ahci_cmd_table *t0 = ahci_ncq_slot_table((void *)aligned_base, 0u);
  struct ahci_cmd_table *t3 = ahci_ncq_slot_table((void *)aligned_base, 3u);
  assert((uint8_t *)t3 - (uint8_t *)t0 == 3 * stride);
  assert((((uintptr_t)t3) & 127u) == 0u);

  assert(ahci_ncq_prepare_command(&headers[3], (void *)aligned_base, 3u,
                                  ATA_CMD_READ_FPDMA_QUEUED, 100ULL, 16u,
                                  0x200000ULL, 8192u, 0) == 0);
  assert(headers[3].ctba == (uint32_t)((uint64_t)(uintptr_t)t3));
  assert(t3->cfis[2] == ATA_CMD_READ_FPDMA_QUEUED);
  assert(t3->cfis[12] == (uint8_t)(3u << 3));

  puts("[ok] test_ahci_ncq");
  return 0;
}

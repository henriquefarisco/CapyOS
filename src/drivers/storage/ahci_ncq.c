/* AHCI NCQ negotiation and multi-slot command-table preparation helpers. */

#include "drivers/storage/ahci_ncq.h"

#include <stddef.h>

#define AHCI_CAP_SNCQ (1u << 30)
#define AHCI_IDENT_SATA_CAP_WORD 76u
#define AHCI_IDENT_SATA_CAP_NCQ (1u << 8)
#define AHCI_IDENT_QUEUE_DEPTH_WORD 75u

uint32_t ahci_ncq_negotiate_depth(uint32_t hba_cap,
                                  const uint16_t *identify_data) {
  uint32_t cap_slots;
  uint32_t dev_depth;
  uint32_t depth;

  if ((hba_cap & AHCI_CAP_SNCQ) == 0u || identify_data == NULL) {
    return 1u;
  }
  if ((identify_data[AHCI_IDENT_SATA_CAP_WORD] & AHCI_IDENT_SATA_CAP_NCQ) ==
      0u) {
    return 1u;
  }

  cap_slots = (hba_cap & 0x1Fu) + 1u;
  dev_depth = ((uint32_t)identify_data[AHCI_IDENT_QUEUE_DEPTH_WORD] & 0x1Fu) +
              1u;
  depth = cap_slots < dev_depth ? cap_slots : dev_depth;
  if (depth > AHCI_NCQ_MAX_SLOTS) {
    depth = AHCI_NCQ_MAX_SLOTS;
  }
  return depth <= 1u ? 1u : depth;
}

int ahci_ncq_is_enabled(uint32_t negotiated_depth) {
  return negotiated_depth > 1u ? 1 : 0;
}

uint32_t ahci_ncq_slot_table_stride(void) {
  uint32_t raw = (uint32_t)sizeof(struct ahci_cmd_table);
  return (raw + 127u) & ~127u;
}

uint32_t ahci_ncq_pool_bytes(uint32_t slot_count) {
  if (slot_count == 0u) {
    return ahci_ncq_slot_table_stride();
  }
  return slot_count * ahci_ncq_slot_table_stride();
}

struct ahci_cmd_table *ahci_ncq_slot_table(void *table_pool, uint32_t slot) {
  if (table_pool == NULL || slot >= AHCI_NCQ_MAX_SLOTS) {
    return NULL;
  }
  return (struct ahci_cmd_table *)((uint8_t *)table_pool +
                                   (slot * ahci_ncq_slot_table_stride()));
}

int ahci_ncq_is_command(uint8_t command) {
  return (command == ATA_CMD_READ_FPDMA_QUEUED ||
          command == ATA_CMD_WRITE_FPDMA_QUEUED)
             ? 1
             : 0;
}

int ahci_ncq_prepare_command(struct ahci_cmd_header *header, void *table_pool,
                             uint32_t slot, uint8_t command, uint64_t lba,
                             uint16_t sector_count, uint64_t buffer,
                             uint32_t byte_count, int write) {
  struct ahci_cmd_table *table = ahci_ncq_slot_table(table_pool, slot);
  uint16_t prdt_len = byte_count != 0u ? 1u : 0u;
  uint32_t i;
  uint8_t *raw;

  if (header == NULL || table == NULL) {
    return -1;
  }

  raw = (uint8_t *)table;
  for (i = 0u; i < sizeof(*table); ++i) {
    raw[i] = 0u;
  }

  if (ahci_build_command_header(header, (uint64_t)(uintptr_t)table,
                                AHCI_H2D_FIS_LEN_DW, prdt_len, write) != 0) {
    return -1;
  }

  if (ahci_ncq_is_command(command)) {
    if (ahci_build_ncq_fis(table->cfis, command, lba, sector_count,
                           (uint8_t)slot) != 0) {
      return -1;
    }
  } else {
    if (ahci_build_h2d_fis(table->cfis, command, lba, sector_count) != 0) {
      return -1;
    }
  }

  if (prdt_len != 0u &&
      ahci_build_prdt_entry(&table->prdt[0], buffer, byte_count, 1) != 0) {
    return -1;
  }
  return 0;
}

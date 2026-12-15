#ifndef DRIVERS_STORAGE_AHCI_NCQ_H
#define DRIVERS_STORAGE_AHCI_NCQ_H

#include <stdint.h>

#include "drivers/storage/ahci_commands.h"

/* Maximum number of per-port AHCI NCQ command slots provisioned in runtime. */
#define AHCI_NCQ_MAX_SLOTS 8u

/* Negotiate active NCQ queue depth from HBA CAP and IDENTIFY words.
 * Returns 1 when either host CAP.SNCQ or device SATA Cap[8] is absent. */
uint32_t ahci_ncq_negotiate_depth(uint32_t hba_cap,
                                  const uint16_t *identify_data);

/* Return 1 when negotiated depth enables FPDMA queued transfers. */
int ahci_ncq_is_enabled(uint32_t negotiated_depth);

/* Return 128-byte aligned per-slot command table stride in bytes. */
uint32_t ahci_ncq_slot_table_stride(void);

/* Return total pool allocation bytes needed for `slot_count` tables. */
uint32_t ahci_ncq_pool_bytes(uint32_t slot_count);

/* Index into the aligned per-port command table pool for `slot`. */
struct ahci_cmd_table *ahci_ncq_slot_table(void *table_pool, uint32_t slot);

/* Return 1 for ATA FPDMA queued read/write commands. */
int ahci_ncq_is_command(uint8_t command);

/* Zero slot table and build header, H2D/NCQ FIS, and optional PRDT entry. */
int ahci_ncq_prepare_command(struct ahci_cmd_header *header, void *table_pool,
                             uint32_t slot, uint8_t command, uint64_t lba,
                             uint16_t sector_count, uint64_t buffer,
                             uint32_t byte_count, int write);

#endif /* DRIVERS_STORAGE_AHCI_NCQ_H */

#ifndef CAPYOS_ACPI_S3_INTERNAL_H
#define CAPYOS_ACPI_S3_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

#include "boot/handoff.h"
#include "drivers/acpi/acpi_tables.h"

struct acpi_s3_runtime_ctx {
  struct acpi_power_info power;
  const struct boot_handoff *handoff;
  uint8_t acpi_ready;
  uint8_t s3_present;
  uint8_t slp_typa;
  uint8_t slp_typb;
};

void acpi_s3_get_runtime_ctx(struct acpi_s3_runtime_ctx *out);
uint8_t *acpi_s3_map_firmware_rw(uint64_t addr, size_t length);

#endif /* CAPYOS_ACPI_S3_INTERNAL_H */

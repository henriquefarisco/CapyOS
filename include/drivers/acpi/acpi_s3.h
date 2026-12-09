#ifndef CAPYOS_ACPI_S3_H
#define CAPYOS_ACPI_S3_H

#include <stddef.h>
#include <stdint.h>

#include "boot/handoff.h"
#include "drivers/acpi/acpi_aml.h"
#include "drivers/acpi/acpi_tables.h"

struct acpi_s3_status {
  uint8_t supported;
  uint8_t slp_typa;
  uint8_t slp_typb;
  uint32_t resume_count;
  uint64_t wake_phys;
  const char *reason;
};

struct acpi_s3_plan {
  uint64_t facs_address;
  uint64_t wake_phys;
  uint64_t kernel_cr3;
  uint16_t pm1a_control;
  uint16_t pm1b_control;
  uint16_t pm1a_event;
  uint16_t pm1b_event;
  uint8_t slp_typa;
  uint8_t slp_typb;
};

int acpi_s3_extract_slp_typ(const struct acpi_aml_ns *ns,
                            const struct acpi_aml_table_view *views,
                            uint8_t view_count, const struct acpi_aml_io *io,
                            uint8_t *out_typa, uint8_t *out_typb);

int acpi_s3_select_wake_page(const struct boot_handoff *handoff,
                             int (*is_writable)(uint64_t),
                             uint64_t *out_phys);

int acpi_s3_validate_plan(const struct acpi_power_info *info,
                          uint8_t s3_present, uint8_t s3_typa, uint8_t s3_typb,
                          uint64_t wake_phys, uint64_t kernel_cr3,
                          uint32_t runtime_flags, int tables_active,
                          struct acpi_s3_plan *out, const char **out_reason);

int acpi_s3_facs_set_wake_vector(uint8_t *facs, size_t facs_len,
                                 uint32_t wake_phys);

void acpi_s3_clear_tss_busy(uint64_t *gdt_tss_low);

int acpi_s3_get_status(struct acpi_s3_status *out);
int acpi_s3_suspend(void);

#endif /* CAPYOS_ACPI_S3_H */

#ifndef CAPYOS_ACPI_EC_H
#define CAPYOS_ACPI_EC_H

#include <stddef.h>
#include <stdint.h>
#include "drivers/acpi/acpi_aml.h"
#include "drivers/acpi/acpi_tables.h"

#define ACPI_EC_DEFAULT_MAX_POLLS 100000u

enum acpi_ec_source {
  ACPI_EC_SOURCE_NONE = 0,
  ACPI_EC_SOURCE_ECDT = 1,
  ACPI_EC_SOURCE_PNP0C09 = 2
};

struct acpi_ec_io {
  uint8_t (*in8)(void *ctx, uint16_t port);
  void (*out8)(void *ctx, uint16_t port, uint8_t value);
  void (*pause)(void *ctx);
  void *ctx;
};

struct acpi_ec_state {
  uint8_t present;
  uint8_t source;
  uint16_t data_port;
  uint16_t command_port;
  uint32_t max_polls;
};

int acpi_ec_parse_crs(const uint8_t *buf, size_t len,
                      uint16_t *out_data_port, uint16_t *out_cmd_port);

int acpi_ec_discover(const struct acpi_power_info *power_info,
                     const struct acpi_aml_ns *ns,
                     const struct acpi_aml_table_view *tables,
                     uint8_t table_count, const struct acpi_aml_io *io,
                     struct acpi_ec_state *out);

int acpi_ec_read8(const struct acpi_ec_state *ec, const struct acpi_ec_io *io,
                  uint8_t offset, uint8_t *out_value);

#endif /* CAPYOS_ACPI_EC_H */

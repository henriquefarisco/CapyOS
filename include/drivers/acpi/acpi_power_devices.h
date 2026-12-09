#ifndef CAPYOS_ACPI_POWER_DEVICES_H
#define CAPYOS_ACPI_POWER_DEVICES_H

#include <stddef.h>
#include <stdint.h>
#include "drivers/acpi/acpi_aml.h"
#include "drivers/acpi/acpi_ec.h"

#define ACPI_MAX_BATTERIES 2u
#define ACPI_MAX_THERMAL_ZONES 4u
#define ACPI_BATTERY_UNKNOWN 0xFFFFFFFFu

#define ACPI_BAT_STATE_DISCHARGING (1u << 0)
#define ACPI_BAT_STATE_CHARGING (1u << 1)
#define ACPI_BAT_STATE_CRITICAL (1u << 2)

struct acpi_battery_info {
  char name[5];
  uint8_t present;
  uint8_t info_valid;
  uint8_t status_valid;
  uint8_t power_unit_ma;
  uint8_t percent; /* 0..100, or 0xFF when unknown */
  uint32_t state;
  uint32_t design_capacity;
  uint32_t last_full_capacity;
  uint32_t design_voltage;
  uint32_t present_rate;
  uint32_t remaining_capacity;
  uint32_t present_voltage;
};

struct acpi_ac_info {
  char name[5];
  uint8_t present;
  uint8_t online_valid;
  uint8_t online;
};

struct acpi_thermal_info {
  char name[5];
  uint8_t valid;
  uint8_t crit_valid;
  uint8_t hot_valid;
  uint8_t psv_valid;
  uint32_t temp_dk;
  uint32_t crit_dk;
  uint32_t hot_dk;
  uint32_t psv_dk;
};

struct acpi_power_telemetry {
  uint8_t aml_ready;
  uint8_t ssdt_count;
  uint8_t ec_present;
  uint8_t ec_source;
  uint16_t ec_data_port;
  uint16_t ec_cmd_port;
  struct acpi_ac_info ac;
  uint8_t battery_count;
  struct acpi_battery_info batteries[ACPI_MAX_BATTERIES];
  uint8_t thermal_count;
  struct acpi_thermal_info thermal[ACPI_MAX_THERMAL_ZONES];
};

int acpi_power_devices_evaluate(const struct acpi_aml_ns *ns,
                                const struct acpi_aml_table_view *tables,
                                uint8_t table_count,
                                const struct acpi_ec_state *ec,
                                const struct acpi_aml_io *io,
                                struct acpi_power_telemetry *out);

int acpi_power_format_tray_badge(const struct acpi_power_telemetry *telemetry,
                                 char *out, size_t out_size);

/* Live kernel snapshot implemented in acpi.c; returns 0 on valid ACPI/AML. */
int acpi_power_telemetry_snapshot(struct acpi_power_telemetry *out);

#endif /* CAPYOS_ACPI_POWER_DEVICES_H */

#ifndef CAPYOS_ACPI_TABLES_H
#define CAPYOS_ACPI_TABLES_H

#include <stddef.h>
#include <stdint.h>

/* Internal, allocation-free discovery. map must reject unreadable physical
 * spans; returned views remain valid for the duration of the call. */
typedef const uint8_t *(*acpi_table_map_fn)(void *, uint64_t, size_t);
#define ACPI_TABLE_MAX_BYTES (1024u * 1024u)
#define ACPI_ROOT_MAX_ENTRIES 256u
#define ACPI_MAX_SSDTS 16u
#define ACPI_MADT_MAX_CPUS 16u
#define ACPI_MADT_MAX_IOAPICS 8u

struct acpi_ioapic {
  uint32_t address, gsi_base;
  uint8_t id;
};

struct acpi_madt_info {
  uint64_t lapic_address;
  uint32_t cpu_ids[ACPI_MADT_MAX_CPUS];
  struct acpi_ioapic ioapics[ACPI_MADT_MAX_IOAPICS];
  unsigned cpu_count, ioapic_count;
  int truncated;
};

struct acpi_table_span {
  uint64_t address;
  uint32_t length;
};

struct acpi_ecdt_info {
  uint8_t present;
  uint8_t gpe;
  uint16_t command_port;
  uint16_t data_port;
  uint32_t uid;
  char ec_id[64];
};

struct acpi_power_info {
  uint64_t dsdt_address;
  uint64_t facs_address;
  uint32_t dsdt_length;
  uint32_t flags;
  uint16_t pm1a_control, pm1b_control, timer_port, reset_port;
  uint16_t pm1a_event, pm1b_event;
  uint8_t revision, uses_xsdt, profile, timer_bits, reset_value;
  uint8_t facs_valid;
  uint8_t ssdt_count;
  uint8_t ssdt_truncated;
  uint8_t ssdt_rejected;
  struct acpi_table_span ssdts[ACPI_MAX_SSDTS];
  struct acpi_ecdt_info ecdt;
};

/* On any malformed required table, returns -1 and clears all output. An
 * advertised XSDT is authoritative: corruption never falls back to RSDT. */
int acpi_tables_discover(uint64_t rsdp, acpi_table_map_fn map, void *context,
                         struct acpi_power_info *out);
int acpi_madt_discover(uint64_t rsdp, acpi_table_map_fn map, void *context,
                       struct acpi_madt_info *out);
int acpi_madt_snapshot(struct acpi_madt_info *out);
struct boot_handoff;
void acpi_set_boot_context(const struct boot_handoff *handoff);
int acpi_power_snapshot(struct acpi_power_info *out);
int acpi_power_timer_read(uint32_t *value);

uint32_t acpi_pm_timer_delta(uint32_t before, uint32_t after, uint8_t bits);

#endif

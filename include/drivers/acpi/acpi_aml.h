#ifndef CAPYOS_ACPI_AML_H
#define CAPYOS_ACPI_AML_H

#include <stddef.h>
#include <stdint.h>
#include "drivers/acpi/acpi_tables.h"

#define ACPI_AML_MAX_NODES 1024u
#define ACPI_AML_MAX_TABLES 17u
#define ACPI_AML_MAX_SCOPE_DEPTH 16u
#define ACPI_AML_MAX_CALL_DEPTH 8u
#define ACPI_AML_MAX_STEPS 4096u
#define ACPI_AML_MAX_PKG_ELEMS 24u
#define ACPI_AML_MAX_BUF_BYTES 64u
#define ACPI_AML_MAX_STR_BYTES 48u
#define ACPI_AML_MAX_SCALAR_STR 32u

enum acpi_aml_node_kind {
  ACPI_AML_NODE_ROOT = 0,
  ACPI_AML_NODE_SCOPE,
  ACPI_AML_NODE_DEVICE,
  ACPI_AML_NODE_THERMAL_ZONE,
  ACPI_AML_NODE_METHOD,
  ACPI_AML_NODE_NAME,
  ACPI_AML_NODE_OPREGION,
  ACPI_AML_NODE_FIELD,
  ACPI_AML_NODE_INDEX_FIELD,
  ACPI_AML_NODE_ALIAS
};

enum acpi_aml_space_id {
  ACPI_AML_SPACE_SYSTEM_MEM = 0,
  ACPI_AML_SPACE_SYSTEM_IO = 1,
  ACPI_AML_SPACE_PCI_CONFIG = 2,
  ACPI_AML_SPACE_EMBEDDED_CONTROL = 3,
  ACPI_AML_SPACE_SMBUS = 4
};

enum acpi_aml_val_type {
  ACPI_AML_VAL_NONE = 0,
  ACPI_AML_VAL_INT,
  ACPI_AML_VAL_STRING,
  ACPI_AML_VAL_BUFFER,
  ACPI_AML_VAL_PACKAGE
};

struct acpi_aml_scalar {
  uint8_t type;
  uint8_t len;
  uint64_t integer;
  char str[ACPI_AML_MAX_SCALAR_STR];
};

struct acpi_aml_value {
  uint8_t type;
  uint8_t pkg_count;
  uint16_t len;
  uint64_t integer;
  char str[ACPI_AML_MAX_STR_BYTES];
  uint8_t buf[ACPI_AML_MAX_BUF_BYTES];
  struct acpi_aml_scalar pkg[ACPI_AML_MAX_PKG_ELEMS];
};

struct acpi_aml_node {
  uint8_t kind;
  uint8_t table_idx;
  uint8_t arg_count;
  uint8_t space_id;
  uint8_t access_bytes;
  uint8_t lock_rule;
  uint8_t update_rule;
  int16_t parent;
  int16_t ref_node;
  int16_t aux_node;
  char name[4];
  uint32_t body_offset;
  uint32_t body_length;
  uint64_t region_offset;
  uint64_t region_length;
  uint32_t bit_offset;
  uint16_t bit_width;
};

struct acpi_aml_ns {
  uint16_t node_count;
  uint8_t truncated;
  struct acpi_aml_node nodes[ACPI_AML_MAX_NODES];
};

struct acpi_aml_table_view {
  const uint8_t *data;
  uint32_t length;
};

struct acpi_aml_io {
  uint8_t (*io_read8)(void *ctx, uint16_t port);
  uint16_t (*io_read16)(void *ctx, uint16_t port);
  uint32_t (*io_read32)(void *ctx, uint16_t port);
  int (*ec_read8)(void *ctx, uint8_t offset, uint8_t *out_value);
  acpi_table_map_fn map_mem;
  void *io_ctx;
  void *ec_ctx;
  void *mem_ctx;
};

void acpi_aml_ns_init(struct acpi_aml_ns *ns);
int acpi_aml_index_table(struct acpi_aml_ns *ns, uint8_t table_idx,
                         const uint8_t *aml, uint32_t aml_len);
int16_t acpi_aml_find_child(const struct acpi_aml_ns *ns, int16_t parent,
                            const char name[4]);
int16_t acpi_aml_resolve_path(const struct acpi_aml_ns *ns, int16_t scope,
                              const char *path);
void acpi_aml_decode_eisa_id(uint32_t eisa_id, char out[8]);

int acpi_aml_eval_node(const struct acpi_aml_ns *ns,
                       const struct acpi_aml_table_view *tables,
                       uint8_t table_count, const struct acpi_aml_io *io,
                       int16_t node_idx, const uint64_t *args,
                       uint8_t arg_count, struct acpi_aml_value *out);

#endif /* CAPYOS_ACPI_AML_H */

#include "drivers/acpi/acpi_ec.h"

/* ACPI 6.6 §12.2 Embedded Controller Status Bits & Commands */
#define ACPI_EC_STATUS_OBF 0x01u
#define ACPI_EC_STATUS_IBF 0x02u
#define ACPI_EC_CMD_READ 0x80u

static int str_eq(const char *a, const char *b) {
  if (!a || !b) return 0;
  size_t i = 0u;
  while (a[i] && b[i]) {
    if (a[i] != b[i]) return 0;
    ++i;
  }
  return a[i] == '\0' && b[i] == '\0';
}

static void zero_ec(struct acpi_ec_state *ec) {
  uint8_t *p = (uint8_t *)ec;
  for (size_t i = 0u; i < sizeof(*ec); ++i) p[i] = 0u;
}

int acpi_ec_parse_crs(const uint8_t *buf, size_t len,
                      uint16_t *out_data_port, uint16_t *out_cmd_port) {
  if (!buf || !len || !out_data_port || !out_cmd_port) return -1;
  *out_data_port = 0u;
  *out_cmd_port = 0u;

  uint16_t ports[2] = {0u, 0u};
  size_t port_count = 0u;
  size_t pos = 0u;
  int found_end = 0;

  while (pos < len) {
    uint8_t tag = buf[pos];
    if ((tag & 0x80u) == 0u) {
      /* Small Resource Item: bits [6:3] name, bits [2:0] payload length */
      uint8_t item_name = (uint8_t)((tag >> 3) & 0x0Fu);
      size_t item_len = (size_t)(tag & 0x07u);
      if (pos + 1u + item_len > len) return -1;
      if (item_name == 0x0Fu) { /* End Tag (0x78 or 0x79) */
        found_end = 1;
        break;
      }
      if (item_name == 0x08u) { /* I/O Port Descriptor (0x47, len=7) */
        if (item_len != 7u) return -1;
        uint16_t min_base =
            (uint16_t)buf[pos + 2u] | ((uint16_t)buf[pos + 3u] << 8);
        uint8_t io_len = buf[pos + 7u];
        if (min_base != 0u && io_len >= 1u && port_count < 2u) {
          ports[port_count++] = min_base;
        }
      } else if (item_name == 0x09u) { /* Fixed I/O Port Descriptor (0x4B, len=3) */
        if (item_len != 3u) return -1;
        uint16_t base =
            (uint16_t)buf[pos + 1u] | ((uint16_t)buf[pos + 2u] << 8);
        uint8_t io_len = buf[pos + 3u];
        if (base != 0u && io_len >= 1u && port_count < 2u) {
          ports[port_count++] = base;
        }
      }
      pos += 1u + item_len;
    } else {
      /* Large Resource Item: 3-byte header + 16-bit length */
      if (pos + 3u > len) return -1;
      size_t item_len = (size_t)buf[pos + 1u] | ((size_t)buf[pos + 2u] << 8);
      if (pos + 3u + item_len > len) return -1;
      pos += 3u + item_len;
    }
  }

  if (!found_end || port_count < 2u || ports[0] == 0u || ports[1] == 0u ||
      ports[0] == ports[1]) {
    return -1;
  }
  *out_data_port = ports[0];
  *out_cmd_port = ports[1];
  return 0;
}

static int node_hid_is_pnp0c09(const struct acpi_aml_ns *ns,
                               const struct acpi_aml_table_view *tables,
                               uint8_t table_count,
                               const struct acpi_aml_io *io, int16_t dev_node) {
  const char hid_name[4] = {'_', 'H', 'I', 'D'};
  int16_t hid_node = acpi_aml_find_child(ns, dev_node, hid_name);
  if (hid_node < 0) return 0;

  struct acpi_aml_value val;
  if (acpi_aml_eval_node(ns, tables, table_count, io, hid_node, NULL, 0u, &val) !=
      0) {
    return 0;
  }
  if (val.type == ACPI_AML_VAL_STRING) {
    return str_eq(val.str, "PNP0C09");
  }
  if (val.type == ACPI_AML_VAL_INT && val.integer <= 0xFFFFFFFFULL) {
    char decoded[8];
    acpi_aml_decode_eisa_id((uint32_t)val.integer, decoded);
    return str_eq(decoded, "PNP0C09");
  }
  return 0;
}

static int device_is_enabled(const struct acpi_aml_ns *ns,
                             const struct acpi_aml_table_view *tables,
                             uint8_t table_count, const struct acpi_aml_io *io,
                             int16_t dev_node) {
  const char sta_name[4] = {'_', 'S', 'T', 'A'};
  int16_t sta_node = acpi_aml_find_child(ns, dev_node, sta_name);
  if (sta_node < 0) return 1; /* Per ACPI §6.3.7, absent _STA means present/enabled */
  struct acpi_aml_value val;
  if (acpi_aml_eval_node(ns, tables, table_count, io, sta_node, NULL, 0u, &val) !=
          0 ||
      val.type != ACPI_AML_VAL_INT) {
    return 0;
  }
  return (val.integer & 0x03ULL) == 0x03ULL;
}

int acpi_ec_discover(const struct acpi_power_info *power_info,
                     const struct acpi_aml_ns *ns,
                     const struct acpi_aml_table_view *tables,
                     uint8_t table_count, const struct acpi_aml_io *io,
                     struct acpi_ec_state *out) {
  if (!out) return -1;
  zero_ec(out);

  if (power_info && power_info->ecdt.present &&
      power_info->ecdt.data_port != 0u &&
      power_info->ecdt.command_port != 0u &&
      power_info->ecdt.data_port != power_info->ecdt.command_port) {
    out->present = 1u;
    out->source = ACPI_EC_SOURCE_ECDT;
    out->data_port = power_info->ecdt.data_port;
    out->command_port = power_info->ecdt.command_port;
    out->max_polls = ACPI_EC_DEFAULT_MAX_POLLS;
    return 0;
  }

  if (!ns || !tables || !table_count) return -1;
  const char crs_name[4] = {'_', 'C', 'R', 'S'};
  for (uint16_t i = 1u; i < ns->node_count; ++i) {
    if (ns->nodes[i].kind != ACPI_AML_NODE_DEVICE) continue;
    if (!node_hid_is_pnp0c09(ns, tables, table_count, io, (int16_t)i)) continue;
    if (!device_is_enabled(ns, tables, table_count, io, (int16_t)i)) continue;

    int16_t crs_node = acpi_aml_find_child(ns, (int16_t)i, crs_name);
    if (crs_node < 0) continue;

    struct acpi_aml_value crs_val;
    if (acpi_aml_eval_node(ns, tables, table_count, io, crs_node, NULL, 0u,
                           &crs_val) != 0 ||
        crs_val.type != ACPI_AML_VAL_BUFFER) {
      continue;
    }
    uint16_t data_p = 0u, cmd_p = 0u;
    if (acpi_ec_parse_crs(crs_val.buf, crs_val.len, &data_p, &cmd_p) == 0) {
      out->present = 1u;
      out->source = ACPI_EC_SOURCE_PNP0C09;
      out->data_port = data_p;
      out->command_port = cmd_p;
      out->max_polls = ACPI_EC_DEFAULT_MAX_POLLS;
      return 0;
    }
  }
  return -1;
}

static int wait_ec_status(const struct acpi_ec_state *ec,
                          const struct acpi_ec_io *io, uint8_t mask,
                          uint8_t expect) {
  uint32_t limit = ec->max_polls ? ec->max_polls : ACPI_EC_DEFAULT_MAX_POLLS;
  for (uint32_t i = 0u; i < limit; ++i) {
    uint8_t st = io->in8(io->ctx, ec->command_port);
    if (st == 0xFFu) return -1; /* Floating bus */
    if ((st & mask) == expect) return 0;
    if (io->pause) io->pause(io->ctx);
  }
  return -1;
}

int acpi_ec_read8(const struct acpi_ec_state *ec, const struct acpi_ec_io *io,
                  uint8_t offset, uint8_t *out_value) {
  if (!ec || !ec->present || !io || !io->in8 || !io->out8 || !out_value) {
    return -1;
  }
  *out_value = 0u;
  if (wait_ec_status(ec, io, ACPI_EC_STATUS_IBF, 0u) != 0) return -1;
  io->out8(io->ctx, ec->command_port, ACPI_EC_CMD_READ);
  if (wait_ec_status(ec, io, ACPI_EC_STATUS_IBF, 0u) != 0) return -1;
  io->out8(io->ctx, ec->data_port, offset);
  if (wait_ec_status(ec, io, ACPI_EC_STATUS_OBF, ACPI_EC_STATUS_OBF) != 0) {
    return -1;
  }
  *out_value = io->in8(io->ctx, ec->data_port);
  return 0;
}

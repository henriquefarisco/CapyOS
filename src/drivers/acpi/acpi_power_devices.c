#include "drivers/acpi/acpi_power_devices.h"

static void zero_mem(void *dst, size_t n) {
  uint8_t *p = (uint8_t *)dst;
  for (size_t i = 0u; i < n; ++i) p[i] = 0u;
}

static void copy_node_name(char out[5], const char name[4]) {
  for (size_t i = 0u; i < 4u; ++i) out[i] = name[i];
  out[4] = '\0';
}

static int str_eq(const char *a, const char *b) {
  if (!a || !b) return 0;
  size_t i = 0u;
  while (a[i] && b[i]) {
    if (a[i] != b[i]) return 0;
    ++i;
  }
  return a[i] == '\0' && b[i] == '\0';
}

static int device_hid_matches(const struct acpi_aml_ns *ns,
                              const struct acpi_aml_table_view *tables,
                              uint8_t table_count, const struct acpi_aml_io *io,
                              int16_t dev_node, const char *expected) {
  const char hid_name[4] = {'_', 'H', 'I', 'D'};
  int16_t hid_node = acpi_aml_find_child(ns, dev_node, hid_name);
  if (hid_node < 0) return 0;

  struct acpi_aml_value val;
  if (acpi_aml_eval_node(ns, tables, table_count, io, hid_node, NULL, 0u, &val) !=
      0) {
    return 0;
  }
  if (val.type == ACPI_AML_VAL_STRING) return str_eq(val.str, expected);
  if (val.type == ACPI_AML_VAL_INT && val.integer <= 0xFFFFFFFFULL) {
    char decoded[8];
    acpi_aml_decode_eisa_id((uint32_t)val.integer, decoded);
    return str_eq(decoded, expected);
  }
  return 0;
}

static int eval_int_child(const struct acpi_aml_ns *ns,
                          const struct acpi_aml_table_view *tables,
                          uint8_t table_count, const struct acpi_aml_io *io,
                          int16_t parent, const char name[4], uint64_t *out) {
  int16_t child = acpi_aml_find_child(ns, parent, name);
  if (child < 0) return -1;
  struct acpi_aml_value val;
  if (acpi_aml_eval_node(ns, tables, table_count, io, child, NULL, 0u, &val) !=
          0 ||
      val.type != ACPI_AML_VAL_INT) {
    return -1;
  }
  *out = val.integer;
  return 0;
}

static uint32_t clamp_u32(uint64_t v) {
  return v > 0xFFFFFFFFULL ? ACPI_BATTERY_UNKNOWN : (uint32_t)v;
}

static int parse_battery_info(const struct acpi_aml_ns *ns,
                              const struct acpi_aml_table_view *tables,
                              uint8_t table_count, const struct acpi_aml_io *io,
                              int16_t dev_node, struct acpi_battery_info *bat) {
  const char bix_name[4] = {'_', 'B', 'I', 'X'};
  const char bif_name[4] = {'_', 'B', 'I', 'F'};
  struct acpi_aml_value val;

  int16_t bix_node = acpi_aml_find_child(ns, dev_node, bix_name);
  if (bix_node >= 0 &&
      acpi_aml_eval_node(ns, tables, table_count, io, bix_node, NULL, 0u, &val) ==
          0 &&
      val.type == ACPI_AML_VAL_PACKAGE && val.pkg_count >= 20u &&
      val.pkg[1].type == ACPI_AML_VAL_INT &&
      val.pkg[2].type == ACPI_AML_VAL_INT &&
      val.pkg[3].type == ACPI_AML_VAL_INT &&
      val.pkg[5].type == ACPI_AML_VAL_INT) {
    bat->info_valid = 1u;
    bat->power_unit_ma = val.pkg[1].integer ? 1u : 0u;
    bat->design_capacity = clamp_u32(val.pkg[2].integer);
    bat->last_full_capacity = clamp_u32(val.pkg[3].integer);
    bat->design_voltage = clamp_u32(val.pkg[5].integer);
    return 0;
  }

  int16_t bif_node = acpi_aml_find_child(ns, dev_node, bif_name);
  if (bif_node >= 0 &&
      acpi_aml_eval_node(ns, tables, table_count, io, bif_node, NULL, 0u, &val) ==
          0 &&
      val.type == ACPI_AML_VAL_PACKAGE && val.pkg_count >= 13u &&
      val.pkg[0].type == ACPI_AML_VAL_INT &&
      val.pkg[1].type == ACPI_AML_VAL_INT &&
      val.pkg[2].type == ACPI_AML_VAL_INT &&
      val.pkg[4].type == ACPI_AML_VAL_INT) {
    bat->info_valid = 1u;
    bat->power_unit_ma = val.pkg[0].integer ? 1u : 0u;
    bat->design_capacity = clamp_u32(val.pkg[1].integer);
    bat->last_full_capacity = clamp_u32(val.pkg[2].integer);
    bat->design_voltage = clamp_u32(val.pkg[4].integer);
    return 0;
  }
  return -1;
}

static void eval_battery(const struct acpi_aml_ns *ns,
                         const struct acpi_aml_table_view *tables,
                         uint8_t table_count, const struct acpi_aml_io *io,
                         int16_t dev_node, struct acpi_battery_info *bat) {
  const char sta_name[4] = {'_', 'S', 'T', 'A'};
  const char bst_name[4] = {'_', 'B', 'S', 'T'};

  zero_mem(bat, sizeof(*bat));
  copy_node_name(bat->name, ns->nodes[dev_node].name);
  bat->percent = 0xFFu;
  bat->design_capacity = ACPI_BATTERY_UNKNOWN;
  bat->last_full_capacity = ACPI_BATTERY_UNKNOWN;
  bat->design_voltage = ACPI_BATTERY_UNKNOWN;
  bat->present_rate = ACPI_BATTERY_UNKNOWN;
  bat->remaining_capacity = ACPI_BATTERY_UNKNOWN;
  bat->present_voltage = ACPI_BATTERY_UNKNOWN;

  uint64_t sta = 0u;
  int have_sta = eval_int_child(ns, tables, table_count, io, dev_node, sta_name,
                                &sta) == 0;
  if (have_sta) {
    if ((sta & 0x03ULL) != 0x03ULL) return;
    if ((sta & 0x10ULL) == 0ULL) {
      bat->present = 0u;
      return;
    }
    bat->present = 1u;
  }

  (void)parse_battery_info(ns, tables, table_count, io, dev_node, bat);

  int16_t bst_node = acpi_aml_find_child(ns, dev_node, bst_name);
  struct acpi_aml_value bst;
  if (bst_node >= 0 &&
      acpi_aml_eval_node(ns, tables, table_count, io, bst_node, NULL, 0u, &bst) ==
          0 &&
      bst.type == ACPI_AML_VAL_PACKAGE && bst.pkg_count >= 4u &&
      bst.pkg[0].type == ACPI_AML_VAL_INT &&
      bst.pkg[1].type == ACPI_AML_VAL_INT &&
      bst.pkg[2].type == ACPI_AML_VAL_INT &&
      bst.pkg[3].type == ACPI_AML_VAL_INT) {
    uint32_t st = clamp_u32(bst.pkg[0].integer);
    /* ACPI §10.2.2.6: bits 0 (discharging) and 1 (charging) are mutually exclusive. */
    if ((st & (ACPI_BAT_STATE_DISCHARGING | ACPI_BAT_STATE_CHARGING)) !=
        (ACPI_BAT_STATE_DISCHARGING | ACPI_BAT_STATE_CHARGING)) {
      bat->present = 1u;
      bat->status_valid = 1u;
      bat->state = st & 0x07u;
      bat->present_rate = clamp_u32(bst.pkg[1].integer);
      bat->remaining_capacity = clamp_u32(bst.pkg[2].integer);
      bat->present_voltage = clamp_u32(bst.pkg[3].integer);

      uint32_t full = bat->last_full_capacity != ACPI_BATTERY_UNKNOWN
                          ? bat->last_full_capacity
                          : bat->design_capacity;
      if (bat->remaining_capacity != ACPI_BATTERY_UNKNOWN &&
          full != ACPI_BATTERY_UNKNOWN && full > 0u) {
        uint64_t pct =
            ((uint64_t)bat->remaining_capacity * 100ULL + (uint64_t)full / 2ULL) /
            (uint64_t)full;
        if (pct > 100ULL) pct = 100ULL;
        bat->percent = (uint8_t)pct;
      }
    }
  }
}

static void eval_ac(const struct acpi_aml_ns *ns,
                    const struct acpi_aml_table_view *tables,
                    uint8_t table_count, const struct acpi_aml_io *io,
                    int16_t dev_node, struct acpi_ac_info *ac) {
  const char sta_name[4] = {'_', 'S', 'T', 'A'};
  const char psr_name[4] = {'_', 'P', 'S', 'R'};
  uint64_t sta = 0u;
  if (eval_int_child(ns, tables, table_count, io, dev_node, sta_name, &sta) == 0 &&
      (sta & 0x03ULL) != 0x03ULL) {
    return;
  }
  copy_node_name(ac->name, ns->nodes[dev_node].name);
  ac->present = 1u;
  uint64_t psr = 0u;
  if (eval_int_child(ns, tables, table_count, io, dev_node, psr_name, &psr) == 0) {
    ac->online_valid = 1u;
    ac->online = psr ? 1u : 0u;
  }
}

static int valid_decikelvin(uint64_t v) {
  /* Reject sentinel/absurd values outside -100.0 C .. +200.0 C (1732..4732 dK). */
  return v >= 1732ULL && v <= 4732ULL;
}

static void eval_thermal_zone(const struct acpi_aml_ns *ns,
                              const struct acpi_aml_table_view *tables,
                              uint8_t table_count, const struct acpi_aml_io *io,
                              int16_t tz_node, struct acpi_thermal_info *tz) {
  const char tmp_name[4] = {'_', 'T', 'M', 'P'};
  const char crt_name[4] = {'_', 'C', 'R', 'T'};
  const char hot_name[4] = {'_', 'H', 'O', 'T'};
  const char psv_name[4] = {'_', 'P', 'S', 'V'};
  zero_mem(tz, sizeof(*tz));

  uint64_t tmp = 0u;
  if (eval_int_child(ns, tables, table_count, io, tz_node, tmp_name, &tmp) != 0 ||
      !valid_decikelvin(tmp)) {
    return;
  }
  copy_node_name(tz->name, ns->nodes[tz_node].name);
  tz->valid = 1u;
  tz->temp_dk = (uint32_t)tmp;

  uint64_t v = 0u;
  if (eval_int_child(ns, tables, table_count, io, tz_node, crt_name, &v) == 0 &&
      valid_decikelvin(v)) {
    tz->crit_valid = 1u;
    tz->crit_dk = (uint32_t)v;
  }
  if (eval_int_child(ns, tables, table_count, io, tz_node, hot_name, &v) == 0 &&
      valid_decikelvin(v)) {
    tz->hot_valid = 1u;
    tz->hot_dk = (uint32_t)v;
  }
  if (eval_int_child(ns, tables, table_count, io, tz_node, psv_name, &v) == 0 &&
      valid_decikelvin(v)) {
    tz->psv_valid = 1u;
    tz->psv_dk = (uint32_t)v;
  }
}

int acpi_power_devices_evaluate(const struct acpi_aml_ns *ns,
                                const struct acpi_aml_table_view *tables,
                                uint8_t table_count,
                                const struct acpi_ec_state *ec,
                                const struct acpi_aml_io *io,
                                struct acpi_power_telemetry *out) {
  if (!out) return -1;
  zero_mem(out, sizeof(*out));
  if (!ns || !tables || !table_count) return -1;

  out->aml_ready = 1u;
  out->ssdt_count = table_count > 1u ? (uint8_t)(table_count - 1u) : 0u;
  if (ec && ec->present) {
    out->ec_present = 1u;
    out->ec_source = ec->source;
    out->ec_data_port = ec->data_port;
    out->ec_cmd_port = ec->command_port;
  }

  for (uint16_t i = 1u; i < ns->node_count; ++i) {
    uint8_t kind = ns->nodes[i].kind;
    if (kind == ACPI_AML_NODE_DEVICE) {
      if (!out->ac.present &&
          device_hid_matches(ns, tables, table_count, io, (int16_t)i,
                             "ACPI0003")) {
        eval_ac(ns, tables, table_count, io, (int16_t)i, &out->ac);
      } else if (out->battery_count < ACPI_MAX_BATTERIES &&
                 device_hid_matches(ns, tables, table_count, io, (int16_t)i,
                                    "PNP0C0A")) {
        struct acpi_battery_info bat;
        eval_battery(ns, tables, table_count, io, (int16_t)i, &bat);
        if (bat.present || bat.info_valid || bat.status_valid) {
          out->batteries[out->battery_count++] = bat;
        }
      }
    } else if (kind == ACPI_AML_NODE_THERMAL_ZONE &&
               out->thermal_count < ACPI_MAX_THERMAL_ZONES) {
      struct acpi_thermal_info tz;
      eval_thermal_zone(ns, tables, table_count, io, (int16_t)i, &tz);
      if (tz.valid) out->thermal[out->thermal_count++] = tz;
    }
  }
  return 0;
}

int acpi_power_format_tray_badge(const struct acpi_power_telemetry *telemetry,
                                 char *out, size_t out_size) {
  if (!out || out_size == 0u) return 0;
  out[0] = '\0';
  if (!telemetry || telemetry->battery_count == 0u) return 0;

  const struct acpi_battery_info *bat = &telemetry->batteries[0];
  if (!bat->present || !bat->status_valid) return 0;

  char tmp[16];
  size_t len = 0u;
  tmp[len++] = 'b';
  tmp[len++] = 'a';
  tmp[len++] = 't';
  tmp[len++] = ':';
  if (bat->percent <= 100u) {
    uint8_t p = bat->percent;
    if (p == 100u) {
      tmp[len++] = '1';
      tmp[len++] = '0';
      tmp[len++] = '0';
    } else if (p >= 10u) {
      tmp[len++] = (char)('0' + (p / 10u));
      tmp[len++] = (char)('0' + (p % 10u));
    } else {
      tmp[len++] = (char)('0' + p);
    }
  } else {
    tmp[len++] = '-';
    tmp[len++] = '-';
  }
  tmp[len++] = '%';

  if (bat->state & ACPI_BAT_STATE_CRITICAL) {
    tmp[len++] = '!';
  } else if (bat->state & ACPI_BAT_STATE_CHARGING) {
    tmp[len++] = '+';
  } else if ((bat->state & ACPI_BAT_STATE_DISCHARGING) == 0u &&
             ((telemetry->ac.online_valid && telemetry->ac.online) ||
              bat->percent == 100u)) {
    tmp[len++] = '=';
  }
  tmp[len] = '\0';

  if (len + 1u > out_size) return 0;
  for (size_t i = 0u; i <= len; ++i) out[i] = tmp[i];
  return 1;
}

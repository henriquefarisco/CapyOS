#include "drivers/acpi/acpi_power_devices.h"
#include <stdio.h>
#include <string.h>

static int checks = 0, failures = 0;
#define CHECK(x) do { ++checks; if (!(x)) { \
  printf("[acpi-ec-bat] FAIL line %d: %s\n", __LINE__, #x); ++failures; \
} } while (0)

struct sim_ec {
  uint8_t status;
  uint8_t regs[256];
  uint8_t last_cmd;
  uint8_t pending_off;
  int phase; /* 0=idle, 1=expect_off, 2=data_ready */
  int stuck_ibf;
  int stuck_no_obf;
  int floating;
};

static uint8_t sim_ec_in8(void *ctx, uint16_t port) {
  struct sim_ec *ec = (struct sim_ec *)ctx;
  if (ec->floating) return 0xFFu;
  if (port == 0x66u) {
    if (ec->stuck_ibf) return 0x02u;
    if (ec->phase == 2 && !ec->stuck_no_obf) return 0x01u;
    return 0x00u;
  }
  if (port == 0x62u && ec->phase == 2) {
    ec->phase = 0;
    return ec->regs[ec->pending_off];
  }
  return 0u;
}

static void sim_ec_out8(void *ctx, uint16_t port, uint8_t val) {
  struct sim_ec *ec = (struct sim_ec *)ctx;
  if (port == 0x66u) {
    ec->last_cmd = val;
    if (val == 0x80u) ec->phase = 1;
  } else if (port == 0x62u && ec->phase == 1) {
    ec->pending_off = val;
    ec->phase = 2;
  }
}

struct aml_ec_bridge {
  const struct acpi_ec_state *ec;
  const struct acpi_ec_io *io;
};

static int bridge_ec_read8(void *ctx, uint8_t off, uint8_t *out) {
  struct aml_ec_bridge *b = (struct aml_ec_bridge *)ctx;
  return acpi_ec_read8(b->ec, b->io, off, out);
}

static size_t emit_pkg_len(uint8_t *buf, size_t len) {
  if (len + 1u <= 63u) {
    buf[0] = (uint8_t)(len + 1u);
    return 1u;
  }
  size_t total = len + 2u;
  buf[0] = (uint8_t)(0x40u | (total & 0x0Fu));
  buf[1] = (uint8_t)(total >> 4);
  return 2u;
}

static size_t wrap_block(uint8_t *out, uint8_t op, const char *name4,
                         const uint8_t *body, size_t body_len) {
  uint8_t tmp[768];
  size_t p = 0u;
  if (name4) { memcpy(tmp + p, name4, 4u); p += 4u; }
  if (body_len) { memcpy(tmp + p, body, body_len); p += body_len; }
  out[0] = op;
  size_t plen = emit_pkg_len(out + 1u, p);
  memcpy(out + 1u + plen, tmp, p);
  return 1u + plen + p;
}

static size_t emit_int(uint8_t *out, uint32_t v) {
  if (v == 0u) { out[0] = 0x00u; return 1u; }
  if (v == 1u) { out[0] = 0x01u; return 1u; }
  if (v <= 0xFFu) { out[0] = 0x0Au; out[1] = (uint8_t)v; return 2u; }
  if (v <= 0xFFFFu) {
    out[0] = 0x0Bu; out[1] = (uint8_t)v; out[2] = (uint8_t)(v >> 8);
    return 3u;
  }
  out[0] = 0x0Cu;
  out[1] = (uint8_t)v; out[2] = (uint8_t)(v >> 8);
  out[3] = (uint8_t)(v >> 16); out[4] = (uint8_t)(v >> 24);
  return 5u;
}

int main(void) {
  /* 1. _CRS parsing positive + malformed negative checks */
  uint8_t crs_ok[18] = {
      0x47u, 0x01u, 0x62u, 0x00u, 0x62u, 0x00u, 0x00u, 0x01u,
      0x47u, 0x01u, 0x66u, 0x00u, 0x66u, 0x00u, 0x00u, 0x01u,
      0x79u, 0x00u
  };
  uint16_t dp = 0u, cp = 0u;
  CHECK(acpi_ec_parse_crs(crs_ok, sizeof(crs_ok), &dp, &cp) == 0);
  CHECK(dp == 0x62u && cp == 0x66u);

  uint8_t crs_fixed[10] = {
      0x4Bu, 0x62u, 0x00u, 0x01u,
      0x4Bu, 0x66u, 0x00u, 0x01u,
      0x79u, 0x00u
  };
  CHECK(acpi_ec_parse_crs(crs_fixed, sizeof(crs_fixed), &dp, &cp) == 0);
  CHECK(dp == 0x62u && cp == 0x66u);
  CHECK(acpi_ec_parse_crs(crs_ok, sizeof(crs_ok) - 2u, &dp, &cp) == -1);

  /* 2. Build AML namespace with EC0(PNP0C09), AC0(ACPI0003), BAT0(PNP0C0A), TZ00 */
  uint8_t sb[1536];
  size_t sp = 0u;

  /* Device(EC0) { Name(_HID, EISA PNP0C09) Name(_CRS, Buffer{crs_ok})
   * OperationRegion(ECOR, EmbeddedControl, 0, 256)
   * Field(ECOR, ByteAcc, NoLock) { ACOL, 8, BSTA, 8, BSTT, 8, BREM, 16, BRAT, 16, BVOL, 16, TEMP, 16 } } */
  uint8_t ec_body[256];
  size_t ep = 0u;
  ec_body[ep++] = 0x08u; memcpy(ec_body + ep, "_HID", 4u); ep += 4u;
  ep += emit_int(ec_body + ep, 0x090CD041u);
  ec_body[ep++] = 0x08u; memcpy(ec_body + ep, "_CRS", 4u); ep += 4u;
  ec_body[ep++] = 0x11u; ec_body[ep++] = (uint8_t)(3u + sizeof(crs_ok));
  ec_body[ep++] = 0x0Au; ec_body[ep++] = (uint8_t)sizeof(crs_ok);
  memcpy(ec_body + ep, crs_ok, sizeof(crs_ok)); ep += sizeof(crs_ok);
  sb[sp++] = 0x5Bu;
  sp += wrap_block(sb + sp, 0x82u, "EC0_", ec_body, ep);

  /* OpRegion ECOR + Field at \_SB_ scope so AC0_/BAT0/TZ00 resolve fields via parent scope */
  sb[sp++] = 0x5Bu; sb[sp++] = 0x80u;
  memcpy(sb + sp, "ECOR", 4u); sp += 4u;
  sb[sp++] = 0x03u; sb[sp++] = 0x00u;
  sb[sp++] = 0x0Bu; sb[sp++] = 0x00u; sb[sp++] = 0x01u;
  uint8_t fl[64];
  size_t fp = 0u;
  memcpy(fl + fp, "ECOR", 4u); fp += 4u;
  fl[fp++] = 0x01u;
  memcpy(fl + fp, "ACOL", 4u); fp += 4u; fl[fp++] = 8u;
  memcpy(fl + fp, "BSTA", 4u); fp += 4u; fl[fp++] = 8u;
  memcpy(fl + fp, "BSTT", 4u); fp += 4u; fl[fp++] = 8u;
  memcpy(fl + fp, "BREM", 4u); fp += 4u; fl[fp++] = 16u;
  memcpy(fl + fp, "BRAT", 4u); fp += 4u; fl[fp++] = 16u;
  memcpy(fl + fp, "BVOL", 4u); fp += 4u; fl[fp++] = 16u;
  memcpy(fl + fp, "TEMP", 4u); fp += 4u; fl[fp++] = 16u;
  sb[sp++] = 0x5Bu; sb[sp++] = 0x81u;
  size_t fplen = emit_pkg_len(sb + sp, fp);
  sp += fplen;
  memcpy(sb + sp, fl, fp); sp += fp;

  /* Device(AC0) { Name(_HID, "ACPI0003") Method(_PSR) { Return(ACOL) } } */
  uint8_t ac_body[64];
  size_t ap = 0u;
  ac_body[ap++] = 0x08u; memcpy(ac_body + ap, "_HID", 4u); ap += 4u;
  ac_body[ap++] = 0x0Du; memcpy(ac_body + ap, "ACPI0003", 9u); ap += 9u;
  uint8_t m_psr[8] = {0x00u, 0xA4u, 'A', 'C', 'O', 'L'};
  ap += wrap_block(ac_body + ap, 0x14u, "_PSR", m_psr, 6u);
  sb[sp++] = 0x5Bu;
  sp += wrap_block(sb + sp, 0x82u, "AC0_", ac_body, ap);

  /* Device(BAT0) { Name(_HID, 0x0A0CD041) Method(_STA) { Return(BSTA) }
   * Name(_BIF, Package(13){0, 50000, 40000, 1, 11400, 2000, 500, 1, 1, "BAT", "1", "LION", "CAPY"})
   * Method(_BST) { Local0 = Package(4){0,0,0,0}; Store(BSTT, Index(Local0,0,0));
   *   Store(BRAT, Index(Local0,1,0)); Store(BREM, Index(Local0,2,0));
   *   Store(BVOL, Index(Local0,3,0)); Return(Local0) } } */
  uint8_t bat_body[256];
  size_t bp = 0u;
  bat_body[bp++] = 0x08u; memcpy(bat_body + bp, "_HID", 4u); bp += 4u;
  bp += emit_int(bat_body + bp, 0x0A0CD041u);
  uint8_t m_sta[8] = {0x00u, 0xA4u, 'B', 'S', 'T', 'A'};
  bp += wrap_block(bat_body + bp, 0x14u, "_STA", m_sta, 6u);
  uint8_t bif_pkg[128];
  size_t bifp = 0u;
  bif_pkg[bifp++] = 13u;
  bifp += emit_int(bif_pkg + bifp, 0u);
  bifp += emit_int(bif_pkg + bifp, 50000u);
  bifp += emit_int(bif_pkg + bifp, 40000u);
  bifp += emit_int(bif_pkg + bifp, 1u);
  bifp += emit_int(bif_pkg + bifp, 11400u);
  bifp += emit_int(bif_pkg + bifp, 2000u);
  bifp += emit_int(bif_pkg + bifp, 500u);
  bifp += emit_int(bif_pkg + bifp, 1u);
  bifp += emit_int(bif_pkg + bifp, 1u);
  for (int s = 0; s < 4; ++s) {
    bif_pkg[bifp++] = 0x0Du; bif_pkg[bifp++] = 'B'; bif_pkg[bifp++] = '\0';
  }
  bat_body[bp++] = 0x08u; memcpy(bat_body + bp, "_BIF", 4u); bp += 4u;
  bp += wrap_block(bat_body + bp, 0x12u, NULL, bif_pkg, bifp);

  uint8_t m_bst[64];
  size_t mp = 0u;
  m_bst[mp++] = 0x00u;
  m_bst[mp++] = 0x70u; m_bst[mp++] = 0x12u; m_bst[mp++] = 0x06u;
  m_bst[mp++] = 4u; m_bst[mp++] = 0u; m_bst[mp++] = 0u; m_bst[mp++] = 0u; m_bst[mp++] = 0u;
  m_bst[mp++] = 0x60u;
  const char *fnames[4] = {"BSTT", "BRAT", "BREM", "BVOL"};
  for (uint8_t idx = 0u; idx < 4u; ++idx) {
    m_bst[mp++] = 0x70u;
    memcpy(m_bst + mp, fnames[idx], 4u); mp += 4u;
    m_bst[mp++] = 0x88u; m_bst[mp++] = 0x60u;
    mp += emit_int(m_bst + mp, idx);
    m_bst[mp++] = 0x00u;
  }
  m_bst[mp++] = 0xA4u; m_bst[mp++] = 0x60u;
  bp += wrap_block(bat_body + bp, 0x14u, "_BST", m_bst, mp);
  sb[sp++] = 0x5Bu;
  sp += wrap_block(sb + sp, 0x82u, "BAT0", bat_body, bp);

  /* ThermalZone(TZ00) { Method(_TMP) { Return(TEMP) } Name(_CRT, 3732) } */
  uint8_t tz_body[32];
  size_t tp = 0u;
  uint8_t m_tmp[8] = {0x00u, 0xA4u, 'T', 'E', 'M', 'P'};
  tp += wrap_block(tz_body + tp, 0x14u, "_TMP", m_tmp, 6u);
  tz_body[tp++] = 0x08u; memcpy(tz_body + tp, "_CRT", 4u); tp += 4u;
  tp += emit_int(tz_body + tp, 3732u);
  sb[sp++] = 0x5Bu;
  sp += wrap_block(sb + sp, 0x85u, "TZ00", tz_body, tp);

  uint8_t aml[2048];
  aml[0] = 0x10u;
  size_t sblen = emit_pkg_len(aml + 1u, 5u + sp);
  memcpy(aml + 1u + sblen, "\\_SB_", 5u);
  memcpy(aml + 1u + sblen + 5u, sb, sp);
  uint32_t aml_len = (uint32_t)(1u + sblen + 5u + sp);

  struct acpi_aml_ns ns;
  acpi_aml_ns_init(&ns);
  CHECK(acpi_aml_index_table(&ns, 0u, aml, aml_len) == 0);

  struct sim_ec sim;
  memset(&sim, 0, sizeof(sim));
  /* EC offset map: 0=ACOL, 1=BSTA, 2=BSTT, 3..4=BREM, 5..6=BRAT, 7..8=BVOL, 9..10=TEMP */
  sim.regs[0] = 0u;         /* AC offline */
  sim.regs[1] = 0x1Fu;      /* present + battery inserted */
  sim.regs[2] = 0x01u;      /* discharging */
  sim.regs[3] = (uint8_t)(34000u & 0xFFu); sim.regs[4] = (uint8_t)(34000u >> 8); /* 85% */
  sim.regs[5] = (uint8_t)(8500u & 0xFFu);  sim.regs[6] = (uint8_t)(8500u >> 8);
  sim.regs[7] = (uint8_t)(11100u & 0xFFu); sim.regs[8] = (uint8_t)(11100u >> 8);
  sim.regs[9] = (uint8_t)(3182u & 0xFFu);  sim.regs[10] = (uint8_t)(3182u >> 8); /* 45.0 C */

  struct acpi_ec_io ec_io = {sim_ec_in8, sim_ec_out8, NULL, &sim};
  struct acpi_ec_state ec_state;
  struct aml_ec_bridge bridge = {&ec_state, &ec_io};
  struct acpi_aml_io aml_io = {NULL, NULL, NULL, bridge_ec_read8, NULL, NULL, &bridge, NULL};
  struct acpi_aml_table_view views[1] = {{aml, aml_len}};

  CHECK(acpi_ec_discover(NULL, &ns, views, 1u, &aml_io, &ec_state) == 0);
  CHECK(ec_state.present == 1u && ec_state.source == ACPI_EC_SOURCE_PNP0C09);
  CHECK(ec_state.data_port == 0x62u && ec_state.command_port == 0x66u);

  struct acpi_power_telemetry tel;
  char badge[24];
  CHECK(acpi_power_devices_evaluate(&ns, views, 1u, &ec_state, &aml_io, &tel) == 0);
  CHECK(tel.ac.present && tel.ac.online_valid && tel.ac.online == 0u);
  CHECK(tel.battery_count == 1u && tel.batteries[0].percent == 85u);
  CHECK(tel.thermal_count == 1u && tel.thermal[0].temp_dk == 3182u &&
        tel.thermal[0].crit_dk == 3732u);
  CHECK(acpi_power_format_tray_badge(&tel, badge, sizeof(badge)) == 1);
  CHECK(strcmp(badge, "bat:85%") == 0);

  /* Live dynamic update: battery drops to 84% */
  sim.regs[3] = (uint8_t)(33600u & 0xFFu); sim.regs[4] = (uint8_t)(33600u >> 8);
  CHECK(acpi_power_devices_evaluate(&ns, views, 1u, &ec_state, &aml_io, &tel) == 0);
  CHECK(tel.batteries[0].percent == 84u);
  CHECK(acpi_power_format_tray_badge(&tel, badge, sizeof(badge)) == 1);
  CHECK(strcmp(badge, "bat:84%") == 0);

  /* Charging + AC online */
  sim.regs[0] = 1u; sim.regs[2] = 0x02u;
  CHECK(acpi_power_devices_evaluate(&ns, views, 1u, &ec_state, &aml_io, &tel) == 0);
  CHECK(tel.ac.online == 1u && acpi_power_format_tray_badge(&tel, badge, sizeof(badge)) == 1);
  CHECK(strcmp(badge, "bat:84%+") == 0);

  /* Full + idle on AC */
  sim.regs[2] = 0x00u;
  sim.regs[3] = (uint8_t)(40000u & 0xFFu); sim.regs[4] = (uint8_t)(40000u >> 8);
  CHECK(acpi_power_devices_evaluate(&ns, views, 1u, &ec_state, &aml_io, &tel) == 0);
  CHECK(tel.batteries[0].percent == 100u);
  CHECK(acpi_power_format_tray_badge(&tel, badge, sizeof(badge)) == 1);
  CHECK(strcmp(badge, "bat:100%=") == 0);

  /* Critical */
  sim.regs[0] = 0u; sim.regs[2] = 0x05u;
  sim.regs[3] = (uint8_t)(3200u & 0xFFu); sim.regs[4] = (uint8_t)(3200u >> 8);
  CHECK(acpi_power_devices_evaluate(&ns, views, 1u, &ec_state, &aml_io, &tel) == 0);
  CHECK(tel.batteries[0].percent == 8u);
  CHECK(acpi_power_format_tray_badge(&tel, badge, sizeof(badge)) == 1);
  CHECK(strcmp(badge, "bat:8%!") == 0);

  /* Simultaneous charging + discharging (invalid ACPI state) -> rejected */
  sim.regs[2] = 0x03u;
  CHECK(acpi_power_devices_evaluate(&ns, views, 1u, &ec_state, &aml_io, &tel) == 0);
  CHECK(tel.battery_count == 1u && tel.batteries[0].status_valid == 0u);
  CHECK(acpi_power_format_tray_badge(&tel, badge, sizeof(badge)) == 0);
  sim.regs[2] = 0x01u;

  /* Empty bay (_STA bit 4 = 0) -> battery_count == 0 and no tray badge */
  sim.regs[1] = 0x0Fu;
  CHECK(acpi_power_devices_evaluate(&ns, views, 1u, &ec_state, &aml_io, &tel) == 0);
  CHECK(tel.battery_count == 0u);
  CHECK(acpi_power_format_tray_badge(&tel, badge, sizeof(badge)) == 0);
  sim.regs[1] = 0x1Fu;

  /* Out-of-range thermal sentinel -> rejected */
  sim.regs[9] = (uint8_t)(9999u & 0xFFu); sim.regs[10] = (uint8_t)(9999u >> 8);
  CHECK(acpi_power_devices_evaluate(&ns, views, 1u, &ec_state, &aml_io, &tel) == 0);
  CHECK(tel.thermal_count == 0u);

  /* EC timeout / stuck IBF / floating bus */
  uint8_t ec_val = 0u;
  ec_state.max_polls = 8u;
  sim.stuck_ibf = 1;
  CHECK(acpi_ec_read8(&ec_state, &ec_io, 0u, &ec_val) == -1);
  sim.stuck_ibf = 0; sim.stuck_no_obf = 1;
  CHECK(acpi_ec_read8(&ec_state, &ec_io, 0u, &ec_val) == -1);
  sim.stuck_no_obf = 0; sim.floating = 1;
  CHECK(acpi_ec_read8(&ec_state, &ec_io, 0u, &ec_val) == -1);

  printf("[acpi-ec-bat] %d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}

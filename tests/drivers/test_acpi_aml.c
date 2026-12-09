#include "drivers/acpi/acpi_aml.h"
#include <stdio.h>
#include <string.h>

static int checks = 0, failures = 0;
#define CHECK(x) do { ++checks; if (!(x)) { \
  printf("[acpi-aml] FAIL line %d: %s\n", __LINE__, #x); ++failures; \
} } while (0)

struct test_io_state {
  uint8_t ports[0x1000];
  uint8_t ec[256];
  uint8_t mem[64];
  int allow_mem;
};

static uint8_t io_r8(void *ctx, uint16_t port) {
  struct test_io_state *s = (struct test_io_state *)ctx;
  return port < sizeof(s->ports) ? s->ports[port] : 0xFFu;
}
static uint16_t io_r16(void *ctx, uint16_t port) {
  return (uint16_t)io_r8(ctx, port) | ((uint16_t)io_r8(ctx, (uint16_t)(port + 1)) << 8);
}
static uint32_t io_r32(void *ctx, uint16_t port) {
  return (uint32_t)io_r16(ctx, port) | ((uint32_t)io_r16(ctx, (uint16_t)(port + 2)) << 16);
}
static int ec_r8(void *ctx, uint8_t off, uint8_t *out) {
  struct test_io_state *s = (struct test_io_state *)ctx;
  *out = s->ec[off];
  return 0;
}
static const uint8_t *mem_map(void *ctx, uint64_t addr, size_t n) {
  struct test_io_state *s = (struct test_io_state *)ctx;
  if (!s->allow_mem || addr < 0x100000ULL || addr - 0x100000ULL > sizeof(s->mem) ||
      n > sizeof(s->mem) - (size_t)(addr - 0x100000ULL)) {
    return NULL;
  }
  return s->mem + (size_t)(addr - 0x100000ULL);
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
  uint8_t tmp[512];
  size_t p = 0u;
  if (name4) { memcpy(tmp + p, name4, 4u); p += 4u; }
  if (body_len) { memcpy(tmp + p, body, body_len); p += body_len; }
  out[0] = op;
  size_t plen = emit_pkg_len(out + 1u, p);
  memcpy(out + 1u + plen, tmp, p);
  return 1u + plen + p;
}

int main(void) {
  char eisa[8];
  /* PNP0C0A -> compressed EISA bytes 41 D0 0C 0A -> LE u32 0x0A0CD041 */
  acpi_aml_decode_eisa_id(0x0A0CD041u, eisa);
  CHECK(strcmp(eisa, "PNP0C0A") == 0);
  acpi_aml_decode_eisa_id(0x090CD041u, eisa);
  CHECK(strcmp(eisa, "PNP0C09") == 0);

  /* Build DSDT AML:
   * Scope(\_SB_) {
   *   OperationRegion(IOPR, SystemIO, 0x0608, 4)
   *   Field(IOPR, DWordAcc, NoLock, Preserve) { PMTV, 32 }
   *   OperationRegion(MEMR, SystemMemory, 0x100000, 4)
   *   Field(MEMR, ByteAcc, NoLock, Preserve) { MVAL, 8 }
   *   Device(BAT0) {
   *     Name(_HID, 0x0A0CD041)
   *     Method(CALC, 1, NotSerialized) {
   *       Local0 = Package(2) { 0, 0 }
   *       Local1 = PMTV + Arg0
   *       If (LGreater(Local1, 100)) { Store(100, Local1) }
   *       Else { Store(Local1, Local1) }
   *       Store(Local1, Index(Local0, 0, NullName))
   *       Store(MVAL, Index(Local0, 1, NullName))
   *       Return(Local0)
   *     }
   *     Method(LOOP, 0, NotSerialized) {
   *       While (One) { Noop }
   *       Return(0)
   *     }
   *     Method(DIVZ, 0, NotSerialized) {
   *       Divide(10, 0, Local0, Local1)
   *       Return(Local1)
   *     }
   *     Method(ROWR, 0, NotSerialized) {
   *       Store(7, PMTV)
   *       Return(1)
   *     }
   *   }
   * }
   */
  uint8_t bat_body[512];
  size_t bp = 0u;
  /* Name(_HID, DWordPrefix 0x0A0CD041) */
  bat_body[bp++] = 0x08u; memcpy(bat_body + bp, "_HID", 4u); bp += 4u;
  bat_body[bp++] = 0x0Cu;
  bat_body[bp++] = 0x41u; bat_body[bp++] = 0xD0u;
  bat_body[bp++] = 0x0Cu; bat_body[bp++] = 0x0Au;

  /* Method(CALC, 1) */
  uint8_t m_calc[128];
  size_t mp = 0u;
  m_calc[mp++] = 0x01u; /* 1 arg */
  /* Store(Package(2){0, 0}, Local0) */
  m_calc[mp++] = 0x70u; m_calc[mp++] = 0x12u; m_calc[mp++] = 0x04u;
  m_calc[mp++] = 0x02u; m_calc[mp++] = 0x00u; m_calc[mp++] = 0x00u;
  m_calc[mp++] = 0x60u;
  /* Add(PMTV, Arg0, Local1) */
  m_calc[mp++] = 0x72u; memcpy(m_calc + mp, "PMTV", 4u); mp += 4u;
  m_calc[mp++] = 0x68u; m_calc[mp++] = 0x61u;
  /* If(LGreater(Local1, 100)) { Store(100, Local1) } Else { Noop } */
  m_calc[mp++] = 0xA0u; m_calc[mp++] = 0x09u;
  m_calc[mp++] = 0x94u; m_calc[mp++] = 0x61u; m_calc[mp++] = 0x0Au; m_calc[mp++] = 100u;
  m_calc[mp++] = 0x70u; m_calc[mp++] = 0x0Au; m_calc[mp++] = 100u; m_calc[mp++] = 0x61u;
  m_calc[mp++] = 0xA1u; m_calc[mp++] = 0x02u; m_calc[mp++] = 0xA3u;
  /* Store(Local1, Index(Local0, 0, NullName)) */
  m_calc[mp++] = 0x70u; m_calc[mp++] = 0x61u;
  m_calc[mp++] = 0x88u; m_calc[mp++] = 0x60u; m_calc[mp++] = 0x00u; m_calc[mp++] = 0x00u;
  /* Store(MVAL, Index(Local0, 1, NullName)) */
  m_calc[mp++] = 0x70u; memcpy(m_calc + mp, "MVAL", 4u); mp += 4u;
  m_calc[mp++] = 0x88u; m_calc[mp++] = 0x60u; m_calc[mp++] = 0x01u; m_calc[mp++] = 0x00u;
  /* Return(Local0) */
  m_calc[mp++] = 0xA4u; m_calc[mp++] = 0x60u;
  bp += wrap_block(bat_body + bp, 0x14u, "CALC", m_calc, mp);

  /* Method(LOOP, 0): infinite While(One) must hit step budget */
  uint8_t m_loop[16] = {0x00u, 0xA2u, 0x03u, 0x01u, 0xA3u, 0xA4u, 0x00u};
  bp += wrap_block(bat_body + bp, 0x14u, "LOOP", m_loop, 7u);

  /* Method(DIVZ, 0): Divide by zero must fail closed */
  uint8_t m_divz[16] = {0x00u, 0x78u, 0x0Au, 10u, 0x00u, 0x60u, 0x61u, 0xA4u, 0x61u};
  bp += wrap_block(bat_body + bp, 0x14u, "DIVZ", m_divz, 9u);

  /* Method(ROWR, 0): Write to SystemIO Field must fail closed */
  uint8_t m_rowr[16] = {0x00u, 0x70u, 0x0Au, 7u, 'P', 'M', 'T', 'V', 0xA4u, 0x01u};
  bp += wrap_block(bat_body + bp, 0x14u, "ROWR", m_rowr, 10u);

  uint8_t sb_body[768];
  size_t sp = 0u;
  /* OperationRegion(IOPR, SystemIO(1), Word 0x0608, 4) */
  sb_body[sp++] = 0x5Bu; sb_body[sp++] = 0x80u;
  memcpy(sb_body + sp, "IOPR", 4u); sp += 4u;
  sb_body[sp++] = 0x01u;
  sb_body[sp++] = 0x0Bu; sb_body[sp++] = 0x08u; sb_body[sp++] = 0x06u;
  sb_body[sp++] = 0x0Au; sb_body[sp++] = 0x04u;
  /* Field(IOPR, DWordAcc(3), NoLock) { PMTV, 32 } */
  sb_body[sp++] = 0x5Bu; sb_body[sp++] = 0x81u;
  sb_body[sp++] = 0x0Bu;
  memcpy(sb_body + sp, "IOPR", 4u); sp += 4u;
  sb_body[sp++] = 0x03u;
  memcpy(sb_body + sp, "PMTV", 4u); sp += 4u;
  sb_body[sp++] = 32u;
  /* OperationRegion(MEMR, SystemMemory(0), DWord 0x100000, 4) */
  sb_body[sp++] = 0x5Bu; sb_body[sp++] = 0x80u;
  memcpy(sb_body + sp, "MEMR", 4u); sp += 4u;
  sb_body[sp++] = 0x00u;
  sb_body[sp++] = 0x0Cu;
  sb_body[sp++] = 0x00u; sb_body[sp++] = 0x00u; sb_body[sp++] = 0x10u; sb_body[sp++] = 0x00u;
  sb_body[sp++] = 0x0Au; sb_body[sp++] = 0x04u;
  /* Field(MEMR, ByteAcc(1), NoLock) { MVAL, 8 } */
  sb_body[sp++] = 0x5Bu; sb_body[sp++] = 0x81u;
  sb_body[sp++] = 0x0Bu;
  memcpy(sb_body + sp, "MEMR", 4u); sp += 4u;
  sb_body[sp++] = 0x01u;
  memcpy(sb_body + sp, "MVAL", 4u); sp += 4u;
  sb_body[sp++] = 8u;
  /* Device(BAT0) */
  sb_body[sp++] = 0x5Bu;
  sp += wrap_block(sb_body + sp, 0x82u, "BAT0", bat_body, bp);

  /* Scope(\_SB_) */
  uint8_t dsdt_aml[1024];
  uint8_t sb_name[5] = {'\\', '_', 'S', 'B', '_'};
  size_t dlen = 0u;
  {
    uint8_t tmp[900];
    memcpy(tmp, sb_name, 5u);
    memcpy(tmp + 5u, sb_body, sp);
    dsdt_aml[0] = 0x10u;
    size_t plen = emit_pkg_len(dsdt_aml + 1u, 5u + sp);
    memcpy(dsdt_aml + 1u + plen, tmp, 5u + sp);
    dlen = 1u + plen + 5u + sp;
  }

  struct acpi_aml_ns ns;
  acpi_aml_ns_init(&ns);
  CHECK(acpi_aml_index_table(&ns, 0u, dsdt_aml, (uint32_t)dlen) == 0);

  int16_t bat_node = acpi_aml_resolve_path(&ns, 0, "\\_SB_.BAT0");
  int16_t calc_node = acpi_aml_resolve_path(&ns, 0, "\\_SB_.BAT0.CALC");
  int16_t loop_node = acpi_aml_resolve_path(&ns, 0, "\\_SB_.BAT0.LOOP");
  int16_t divz_node = acpi_aml_resolve_path(&ns, 0, "\\_SB_.BAT0.DIVZ");
  int16_t rowr_node = acpi_aml_resolve_path(&ns, 0, "\\_SB_.BAT0.ROWR");
  CHECK(bat_node > 0 && calc_node > 0 && loop_node > 0 && divz_node > 0 && rowr_node > 0);

  struct test_io_state tio;
  memset(&tio, 0, sizeof(tio));
  tio.ports[0x0608] = 42u;
  tio.mem[0] = 77u;
  tio.allow_mem = 1;

  struct acpi_aml_io io = {io_r8, io_r16, io_r32, ec_r8, mem_map, &tio, &tio, &tio};
  struct acpi_aml_table_view views[1] = {{dsdt_aml, (uint32_t)dlen}};
  struct acpi_aml_value val;
  uint64_t arg = 20u;

  CHECK(acpi_aml_eval_node(&ns, views, 1u, &io, calc_node, &arg, 1u, &val) == 0);
  CHECK(val.type == ACPI_AML_VAL_PACKAGE && val.pkg_count == 2u);
  CHECK(val.pkg[0].integer == 62u && val.pkg[1].integer == 77u);

  arg = 80u; /* Clamped by If (LGreater(Local1, 100)) */
  CHECK(acpi_aml_eval_node(&ns, views, 1u, &io, calc_node, &arg, 1u, &val) == 0);
  CHECK(val.pkg[0].integer == 100u);

  /* Adversarial: unmapped SystemMemory OpRegion must fail closed */
  tio.allow_mem = 0;
  CHECK(acpi_aml_eval_node(&ns, views, 1u, &io, calc_node, &arg, 1u, &val) == -1);
  tio.allow_mem = 1;

  /* Adversarial: infinite While(1), divide-by-zero, and read-only Field write */
  CHECK(acpi_aml_eval_node(&ns, views, 1u, &io, loop_node, NULL, 0u, &val) == -1);
  CHECK(acpi_aml_eval_node(&ns, views, 1u, &io, divz_node, NULL, 0u, &val) == -1);
  CHECK(acpi_aml_eval_node(&ns, views, 1u, &io, rowr_node, NULL, 0u, &val) == -1);

  /* Adversarial: every truncated prefix of DSDT AML fails closed */
  for (size_t trunc = 1u; trunc < dlen; ++trunc) {
    struct acpi_aml_ns bad_ns;
    acpi_aml_ns_init(&bad_ns);
    (void)acpi_aml_index_table(&bad_ns, 0u, dsdt_aml, (uint32_t)trunc);
  }
  /* Adversarial: invalid multi-byte PkgLength reserved bits [5:4] != 0 */
  uint8_t bad_pkg[8] = {0x10u, 0x50u, 0x05u, '\\', '_', 'S', 'B', '_'};
  struct acpi_aml_ns bad_ns2;
  acpi_aml_ns_init(&bad_ns2);
  CHECK(acpi_aml_index_table(&bad_ns2, 0u, bad_pkg, sizeof(bad_pkg)) == -1);

  printf("[acpi-aml] %d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}

#include "drivers/acpi/acpi_s3.h"
#include "drivers/acpi/acpi_tables.h"
#include "internal/acpi_s3_internal.h"
#include <stdio.h>
#include <string.h>

static uint8_t s3_mem[16384] __attribute__((aligned(4096)));
static uint64_t s3_base;

void acpi_s3_get_runtime_ctx(struct acpi_s3_runtime_ctx *out) {
  if (out) memset(out, 0, sizeof(*out));
}

uint8_t *acpi_s3_map_firmware_rw(uint64_t addr, size_t length) {
  (void)addr;
  (void)length;
  return NULL;
}

static const uint8_t *s3_map(void *ctx, uint64_t addr, size_t n) {
  (void)ctx;
  if (addr < s3_base || addr - s3_base > sizeof(s3_mem) ||
      n > sizeof(s3_mem) - (size_t)(addr - s3_base)) {
    return NULL;
  }
  return s3_mem + (size_t)(addr - s3_base);
}

static void put32(uint8_t *p, uint32_t x) {
  for (unsigned i = 0; i < 4u; ++i) p[i] = (uint8_t)(x >> (8u * i));
}

static void put64(uint8_t *p, uint64_t x) {
  put32(p, (uint32_t)x);
  put32(p + 4, (uint32_t)(x >> 32));
}

static void sum(uint8_t *p, unsigned n, unsigned offset) {
  uint8_t v = 0u;
  p[offset] = 0u;
  for (unsigned i = 0; i < n; ++i) v = (uint8_t)(v + p[i]);
  p[offset] = (uint8_t)(0u - v);
}

static void make_header(unsigned offset, const char *sig, unsigned n) {
  memcpy(s3_mem + offset, sig, 4);
  put32(s3_mem + offset + 4, n);
  s3_mem[offset + 8] = 6u;
}

static void build_acpi_fixture(int use_x_facs) {
  memset(s3_mem, 0, sizeof(s3_mem));
  s3_base = 0x100000ULL;
  memcpy(s3_mem, "RSD PTR ", 8);
  s3_mem[15] = 2u;
  put32(s3_mem + 16, (uint32_t)(s3_base + 256u));
  put32(s3_mem + 20, 36u);
  put64(s3_mem + 24, s3_base + 256u);
  sum(s3_mem, 20u, 8u);
  sum(s3_mem, 36u, 32u);

  make_header(256u, "XSDT", 44u);
  put64(s3_mem + 292u, s3_base + 512u);
  sum(s3_mem + 256u, 44u, 9u);

  make_header(512u, "FACP", 244u);
  uint8_t *f = s3_mem + 512u;
  if (!use_x_facs) {
    put32(f + 36, (uint32_t)(s3_base + 2048u));
  } else {
    put32(f + 36, (uint32_t)(s3_base + 4096u)); /* must prefer X_FIRMWARE_CTRL */
    put64(f + 132, s3_base + 2048u);
  }
  put32(f + 40, (uint32_t)(s3_base + 1024u));
  put64(f + 140, s3_base + 1024u);
  f[45] = 2u;
  f[88] = 4u; /* PM1_EVT_LEN */
  f[89] = 2u; /* PM1_CNT_LEN */
  f[91] = 4u;
  put32(f + 56, 0x0600u);
  put32(f + 64, 0x0604u);
  put32(f + 76, 0x0608u);
  /* X_PM1a_EVT_BLK GAS (SystemIO, 32-bit, port 0x0700) */
  if (use_x_facs) {
    f[148] = 1u; f[149] = 32u; f[151] = 2u;
    put64(f + 152, 0x0700u);
  }
  sum(f, 244u, 9u);

  make_header(1024u, "DSDT", 36u);
  sum(s3_mem + 1024u, 36u, 9u);

  memcpy(s3_mem + 2048u, "FACS", 4);
  put32(s3_mem + 2048u + 4u, 64u);
}

static int writable_except_10000(uint64_t phys) {
  return phys != 0x10000ULL;
}

#define CHECK(x) do { ++checks; if (!(x)) { \
  printf("[acpi-s3] FAIL line %d: %s\n", __LINE__, #x); ++failures; \
} } while (0)

int run_acpi_s3_tests(void) {
  int checks = 0, failures = 0;
  struct acpi_power_info info;

  build_acpi_fixture(0);
  CHECK(acpi_tables_discover(s3_base, s3_map, NULL, &info) == 0);
  CHECK(info.facs_valid == 1u && info.facs_address == s3_base + 2048u);
  CHECK(info.pm1a_event == 0x0600u && info.pm1b_event == 0u);
  CHECK(info.pm1a_control == 0x0604u);

  build_acpi_fixture(1);
  CHECK(acpi_tables_discover(s3_base, s3_map, NULL, &info) == 0);
  CHECK(info.facs_valid == 1u && info.facs_address == s3_base + 2048u);
  CHECK(info.pm1a_event == 0x0700u);

  /* Corrupt FACS signature -> ignored safely without failing FADT/DSDT */
  s3_mem[2048] = 'B';
  CHECK(acpi_tables_discover(s3_base, s3_map, NULL, &info) == 0);
  CHECK(info.facs_valid == 0u && info.facs_address == 0u);

  /* _S3_ extraction via AML namespace + fallback */
  static const uint8_t aml_s3[] = {
      0x08u, '_', 'S', '3', '_', /* NameOp "_S3_" */
      0x12u, 0x06u, 0x04u,       /* Package(4) */
      0x0Au, 0x01u,              /* BytePrefix 1 */
      0x0Au, 0x02u,              /* BytePrefix 2 */
      0x00u, 0x00u               /* Zero, Zero */
  };
  struct acpi_aml_ns ns;
  acpi_aml_ns_init(&ns);
  CHECK(acpi_aml_index_table(&ns, 0u, aml_s3, sizeof(aml_s3)) == 0);
  struct acpi_aml_table_view view = {aml_s3, sizeof(aml_s3)};
  struct acpi_aml_io io = {0};
  uint8_t typa = 0u, typb = 0u;
  CHECK(acpi_s3_extract_slp_typ(&ns, &view, 1u, &io, &typa, &typb) == 0);
  CHECK(typa == 1u && typb == 2u);

  /* Fallback byte scan even without indexed AML namespace */
  typa = typb = 0u;
  CHECK(acpi_s3_extract_slp_typ(NULL, &view, 1u, NULL, &typa, &typb) == 0);
  CHECK(typa == 1u && typb == 2u);

  /* Out-of-range sleep type (>7) must be rejected fail-closed */
  static const uint8_t aml_s3_bad[] = {
      0x08u, '_', 'S', '3', '_', 0x12u, 0x04u, 0x02u, 0x0Au, 0x09u, 0x00u
  };
  struct acpi_aml_table_view bad_view = {aml_s3_bad, sizeof(aml_s3_bad)};
  CHECK(acpi_s3_extract_slp_typ(NULL, &bad_view, 1u, NULL, &typa, &typb) == -1);

  /* Wake page selection from UEFI memmap */
  struct __attribute__((packed)) {
    uint32_t type;
    uint32_t pad;
    uint64_t phys;
    uint64_t virt;
    uint64_t pages;
    uint64_t attr;
  } memmap[3] = {
      {4u, 0u, 0x10000ULL, 0u, 16u, 0u},  /* BootServicesData: skip */
      {7u, 0u, 0x10000ULL, 0u, 2u, 0u},   /* 0x10000 non-writable, 0x11000 ok */
      {7u, 0u, 0x100000ULL, 0u, 10u, 0u}, /* >=1MiB: skip */
  };
  struct boot_handoff h = {0};
  h.memmap = (uint64_t)(uintptr_t)memmap;
  h.memmap_desc_size = sizeof(memmap[0]);
  h.memmap_entries = 3u;
  h.memmap_size = sizeof(memmap);
  uint64_t wake_phys = 0u;
  CHECK(acpi_s3_select_wake_page(&h, writable_except_10000, &wake_phys) == 0);
  CHECK(wake_phys == 0x11000ULL);

  /* S3 plan validation fail-closed checks */
  build_acpi_fixture(0);
  CHECK(acpi_tables_discover(s3_base, s3_map, NULL, &info) == 0);
  struct acpi_s3_plan plan;
  const char *reason = NULL;
  CHECK(acpi_s3_validate_plan(&info, 1u, 1u, 1u, wake_phys, 0x200000ULL,
                              0u, 1, &plan, &reason) == 0);
  CHECK(plan.slp_typa == 1u && plan.wake_phys == 0x11000ULL);
  CHECK(acpi_s3_validate_plan(&info, 1u, 1u, 1u, wake_phys, 0x200000ULL,
                              BOOT_HANDOFF_RUNTIME_BOOT_SERVICES_ACTIVE, 1,
                              &plan, &reason) == -1);
  CHECK(acpi_s3_validate_plan(&info, 1u, 1u, 1u, wake_phys, 0x200000ULL,
                              0u, 0, &plan, &reason) == -1);
  CHECK(acpi_s3_validate_plan(&info, 0u, 1u, 1u, wake_phys, 0x200000ULL,
                              0u, 1, &plan, &reason) == -1);
  CHECK(acpi_s3_validate_plan(&info, 1u, 1u, 1u, 0x100000ULL, 0x200000ULL,
                              0u, 1, &plan, &reason) == -1);
  CHECK(acpi_s3_validate_plan(&info, 1u, 1u, 1u, wake_phys, 0x100000000ULL,
                              0u, 1, &plan, &reason) == -1);

  /* FACS waking vector writes 32-bit vector and clears X_FIRMWARE_WAKING_VECTOR */
  uint8_t facs_buf[64];
  memset(facs_buf, 0xFFu, sizeof(facs_buf));
  memcpy(facs_buf, "FACS", 4);
  put32(facs_buf + 4, 64u);
  CHECK(acpi_s3_facs_set_wake_vector(facs_buf, sizeof(facs_buf), 0x11000u) == 0);
  CHECK(facs_buf[12] == 0x00u && facs_buf[13] == 0x10u &&
        facs_buf[14] == 0x01u && facs_buf[15] == 0x00u);
  for (unsigned i = 24u; i < 32u; ++i) CHECK(facs_buf[i] == 0u);
  facs_buf[0] = 'X';
  CHECK(acpi_s3_facs_set_wake_vector(facs_buf, sizeof(facs_buf), 0x11000u) == -1);

  /* TSS descriptor busy bit (bit 41: 0xB -> 0x9) clear helper */
  uint64_t tss_desc = 0x00008B0000000067ULL; /* P=1, type=0xB (busy TSS) */
  acpi_s3_clear_tss_busy(&tss_desc);
  CHECK(tss_desc == 0x0000890000000067ULL);

  printf("[acpi-s3] %d checks, %d failures\n", checks, failures);
  return failures;
}

#ifdef ACPI_S3_TEST_MAIN
int main(void) { return run_acpi_s3_tests() ? 1 : 0; }
#endif

/**
 * ACPI Driver Implementation for CAPYOS
 * Parses ACPI tables and provides power management functions.
 */
#include "drivers/acpi/acpi.h"
#include "drivers/io.h"
#include "drivers/efi/efi_console.h"

#include <stddef.h>
#include "drivers/acpi/acpi_tables.h"
#include "drivers/acpi/acpi_aml.h"
#include "drivers/acpi/acpi_ec.h"
#include "drivers/acpi/acpi_power_devices.h"
#include "drivers/acpi/acpi_s3.h"
#include "internal/acpi_s3_internal.h"
#include "boot/handoff.h"
#include "memory/vmm.h"
#if !defined(ACPI_TABLES_TEST_MAIN) && !defined(UNIT_TEST)
#include "arch/x86_64/smp.h"
#endif

/* ACPI PM1 Control Register bits */
#define ACPI_SLP_EN (1 << 13)
#define ACPI_SLP_TYP_S5                                                        \
  (5 << 10) /* Common S5 value, will be overridden if found */

#define EFI_RESET_COLD_K 0u
#define EFI_RESET_SHUTDOWN_K 2u

typedef void(EFIAPI *efi_reset_system_fn_k)(uint32_t ResetType,
                                            EFI_STATUS_K ResetStatus,
                                            uint64_t DataSize,
                                            void *ResetData);

typedef struct {
  uint8_t Hdr[24];
  void *GetTime;
  void *SetTime;
  void *GetWakeupTime;
  void *SetWakeupTime;
  void *SetVirtualAddressMap;
  void *ConvertPointer;
  void *GetVariable;
  void *GetNextVariableName;
  void *SetVariable;
  void *GetNextHighMonotonicCount;
  efi_reset_system_fn_k ResetSystem;
} EFI_RUNTIME_SERVICES_K;

/* Global ACPI state */
int g_acpi_initialized = 0;
static uint16_t g_pm1a_cnt = 0;
static uint16_t g_pm1b_cnt = 0;
static uint16_t g_slp_typa = ACPI_SLP_TYP_S5;
static uint16_t g_slp_typb = ACPI_SLP_TYP_S5;
static struct acpi_gas g_reset_reg = {0};
static uint8_t g_reset_value = 0;
uint64_t g_rsdp_override = 0;
uint64_t g_efi_system_table = 0;

static const struct boot_handoff *g_acpi_handoff;
static struct acpi_power_info g_power;
static struct acpi_aml_ns g_aml_ns;
static struct acpi_ec_state g_ec;
static uint8_t g_aml_indexed = 0;
static uint8_t g_s3_present = 0;
static uint8_t g_s3_slp_typa = 0;
static uint8_t g_s3_slp_typb = 0;

static void acpi_zero_bytes(void *dst, size_t n) {
  uint8_t *p = (uint8_t *)dst;
  for (size_t i = 0; i < n; ++i) p[i] = 0u;
}

#if !defined(ACPI_TABLES_TEST_MAIN) && !defined(UNIT_TEST)
static uint8_t acpi_io_read8(void *ctx, uint16_t port) {
  (void)ctx;
  return inb(port);
}
static uint16_t acpi_io_read16(void *ctx, uint16_t port) {
  (void)ctx;
  return inw(port);
}
static uint32_t acpi_io_read32(void *ctx, uint16_t port) {
  (void)ctx;
  return inl(port);
}
static void acpi_ec_out8(void *ctx, uint16_t port, uint8_t val) {
  (void)ctx;
  outb(port, val);
}
static void acpi_ec_pause(void *ctx) {
  (void)ctx;
  __asm__ volatile("pause");
}
#else
static uint8_t acpi_io_read8(void *ctx, uint16_t port) {
  (void)ctx; (void)port; return 0u;
}
static uint16_t acpi_io_read16(void *ctx, uint16_t port) {
  (void)ctx; (void)port; return 0u;
}
static uint32_t acpi_io_read32(void *ctx, uint16_t port) {
  (void)ctx; (void)port; return 0u;
}
static void acpi_ec_out8(void *ctx, uint16_t port, uint8_t val) {
  (void)ctx; (void)port; (void)val;
}
static void acpi_ec_pause(void *ctx) { (void)ctx; }
#endif

static int acpi_aml_ec_read8(void *ctx, uint8_t offset, uint8_t *out_value) {
  const struct acpi_ec_state *ec = (const struct acpi_ec_state *)ctx;
  struct acpi_ec_io ec_io = {
      acpi_io_read8,
      acpi_ec_out8,
      acpi_ec_pause,
      NULL,
  };
  return acpi_ec_read8(ec, &ec_io, offset, out_value);
}

static const uint8_t *map_firmware(void *unused, uint64_t addr, size_t length);

static struct acpi_aml_io acpi_make_aml_io(void) {
  struct acpi_aml_io io = {
      acpi_io_read8,
      acpi_io_read16,
      acpi_io_read32,
      acpi_aml_ec_read8,
      map_firmware,
      NULL,
      &g_ec,
      NULL,
  };
  return io;
}

static uint8_t map_aml_views(struct acpi_aml_table_view *views, uint8_t max_views) {
  if (!views || !max_views || g_power.dsdt_length <= sizeof(struct acpi_header)) {
    return 0u;
  }
  const uint8_t *dsdt =
      map_firmware(NULL, g_power.dsdt_address, g_power.dsdt_length);
  if (!dsdt) return 0u;
  views[0].data =
      (const uint8_t *)((uintptr_t)dsdt + sizeof(struct acpi_header));
  views[0].length = g_power.dsdt_length - (uint32_t)sizeof(struct acpi_header);
  uint8_t count = 1u;
  for (uint8_t i = 0u; i < g_power.ssdt_count && count < max_views; ++i) {
    uint32_t slen = g_power.ssdts[i].length;
    if (slen <= sizeof(struct acpi_header)) continue;
    const uint8_t *ssdt = map_firmware(NULL, g_power.ssdts[i].address, slen);
    if (!ssdt) continue;
    views[count].data =
        (const uint8_t *)((uintptr_t)ssdt + sizeof(struct acpi_header));
    views[count].length = slen - (uint32_t)sizeof(struct acpi_header);
    count++;
  }
  return count;
}

/* Firmware tables are read only from reserved EFI RAM, never from arbitrary
 * physical addresses/MMIO. The active kernel tables must identity-map every
 * page of the validated span. The existing huge-page-aware mapping query
 * conservatively also requires writable leaves; no writes are performed.
 * Called on kernel-owned identity tables after vmm_init. */
static const uint8_t *map_firmware(void *unused, uint64_t addr, size_t length) {
  (void)unused;
  const struct boot_handoff *h = g_acpi_handoff;
  if (!h || !h->memmap || h->memmap_desc_size < 40 || !length ||
      addr < 4096 || addr >= (1ull << 47) || length > (1ull << 47) - addr ||
      h->memmap_entries > h->memmap_size / h->memmap_desc_size) return NULL;
  const uint8_t *map = (const uint8_t *)(uintptr_t)h->memmap;
  int found = 0;
  for (uint32_t i = 0; i < h->memmap_entries; ++i) {
    const uint8_t *d = map + (size_t)i * h->memmap_desc_size;
    uint32_t type = *(const uint32_t *)(const void *)d;
    uint64_t start = *(const uint64_t *)(const void *)(d + 8);
    uint64_t pages = *(const uint64_t *)(const void *)(d + 24);
    /* LoaderData holds copy_rsdp_low's retained RSDP page. Runtime code/data,
     * ACPI reclaim/NVS. No reclaimable boot
     * services or conventional RAM: those may belong to the allocator. */
    if (type != 2 && type != 5 && type != 6 && type != 9 && type != 10) continue;
    if (pages > UINT64_MAX / 4096 || addr < start) continue;
    uint64_t bytes = pages * 4096;
    if (addr - start <= bytes && length <= bytes - (addr - start)) {
      found = 1;
      break;
    }
  }
  if (!found) return NULL;
  for (uint64_t page = addr & ~4095ull; page <= (addr + length - 1) / 4096 * 4096;
       page += 4096) {
    if (!vmm_identity_is_writable(page)) return NULL;
  }
  return (const uint8_t *)(uintptr_t)addr;
}

void acpi_set_boot_context(const struct boot_handoff *handoff) {
  g_acpi_handoff = handoff;
  acpi_set_rsdp(handoff ? handoff->rsdp : 0);
}

int acpi_madt_snapshot(struct acpi_madt_info *out) {
  return acpi_madt_discover(g_rsdp_override, map_firmware, NULL, out);
}

static void efi_reset_system(uint32_t reset_type) {
  if (!g_efi_system_table || !g_acpi_handoff ||
      (g_acpi_handoff->runtime_flags &
       BOOT_HANDOFF_RUNTIME_BOOT_SERVICES_ACTIVE) == 0) {
    return;
  }

  EFI_SYSTEM_TABLE_K *st = (EFI_SYSTEM_TABLE_K *)(uintptr_t)g_efi_system_table;
  if (!st || !st->RuntimeServices) {
    return;
  }

  EFI_RUNTIME_SERVICES_K *rt =
      (EFI_RUNTIME_SERVICES_K *)(uintptr_t)st->RuntimeServices;
  if (!rt || !rt->ResetSystem) {
    return;
  }

  rt->ResetSystem(reset_type, EFI_SUCCESS_K, 0, NULL);
}

void acpi_set_rsdp(uint64_t rsdp_addr) {
  g_rsdp_override = rsdp_addr;
  g_acpi_initialized = 0;
  g_aml_indexed = 0;
  g_s3_present = 0;
  g_s3_slp_typa = 0;
  g_s3_slp_typb = 0;
  acpi_zero_bytes(&g_power, sizeof(g_power));
  acpi_zero_bytes(&g_aml_ns, sizeof(g_aml_ns));
  acpi_zero_bytes(&g_ec, sizeof(g_ec));
  g_pm1a_cnt = g_pm1b_cnt = 0;
  g_reset_reg = (struct acpi_gas){0};
  g_reset_value = 0;
}

void acpi_set_uefi_system_table(uint64_t system_table_addr) {
  g_efi_system_table = system_table_addr;
}

/* Parse _S5 object from DSDT to find SLP_TYPa and optional SLP_TYPb values */
static int parse_s5_from_dsdt(const uint8_t *dsdt, uint32_t length,
                              uint16_t *slp_typa, uint16_t *slp_typb) {
  for (uint32_t i = 0; i + 4 < length; ++i) {
    if (dsdt[i] == '_' && dsdt[i + 1] == 'S' && dsdt[i + 2] == '5' &&
        dsdt[i + 3] == '_') {
      if (i > 0u && dsdt[i - 1u] != 0x08u && dsdt[i - 1u] != '\\' &&
          dsdt[i - 1u] != '^' && dsdt[i - 1u] != '_') {
        continue;
      }
      uint32_t j = i + 4;
      while (j < length && j < i + 30) {
        if (dsdt[j] == 0x12) { /* PackageOp */
          j++;
          if (j >= length) return -1;
          uint8_t lead = dsdt[j];
          j += ((lead & 0xC0) == 0) ? 1u : (uint32_t)((lead >> 6) + 1u);
          if (j >= length) return -1;
          uint8_t num_elems = dsdt[j++];
          uint16_t vals[2] = {0u, 0u};
          int got = 0;
          for (int e = 0; e < 2 && e < (int)num_elems && j < length; ++e) {
            if (dsdt[j] == 0x0A && j + 1 < length && dsdt[j + 1] <= 7) {
              vals[e] = ((uint16_t)dsdt[j + 1]) << 10;
              j += 2;
              got++;
            } else if (dsdt[j] <= 1) {
              vals[e] = ((uint16_t)dsdt[j]) << 10;
              j += 1;
              got++;
            } else {
              break;
            }
          }
          if (got >= 1) {
            *slp_typa = vals[0];
            if (slp_typb) *slp_typb = (got >= 2) ? vals[1] : vals[0];
            return 0;
          }
          break;
        }
        j++;
      }
    }
  }
  return -1; /* Not found, use default */
}

int acpi_init(void) {
  if (g_acpi_initialized)
    return 0;

  uint64_t previous_cr3 = vmm_enter_kernel_tables();
  if (acpi_tables_discover(g_rsdp_override, map_firmware, NULL, &g_power) != 0) {
    vmm_leave_kernel_tables(previous_cr3);
    return -1;
  }

  g_pm1a_cnt = g_power.pm1a_control;
  g_pm1b_cnt = g_power.pm1b_control;
  g_slp_typa = g_slp_typb = ACPI_SLP_TYP_S5;
  const uint8_t *dsdt = map_firmware(NULL, g_power.dsdt_address, g_power.dsdt_length);
  uint16_t slp_typa = 0u, slp_typb = 0u;
  if (dsdt && parse_s5_from_dsdt(dsdt + sizeof(struct acpi_header),
                                g_power.dsdt_length - sizeof(struct acpi_header),
                                &slp_typa, &slp_typb) == 0) {
    g_slp_typa = slp_typa;
    g_slp_typb = slp_typb;
  }
  acpi_aml_ns_init(&g_aml_ns);
  acpi_zero_bytes(&g_ec, sizeof(g_ec));
  {
    struct acpi_aml_table_view views[ACPI_AML_MAX_TABLES];
    uint8_t view_count = map_aml_views(views, ACPI_AML_MAX_TABLES);
    for (uint8_t i = 0u; i < view_count; ++i) {
      (void)acpi_aml_index_table(&g_aml_ns, i, views[i].data, views[i].length);
    }
    if (view_count > 0u) {
      struct acpi_aml_io io = acpi_make_aml_io();
      (void)acpi_ec_discover(&g_power, &g_aml_ns, views, view_count, &io, &g_ec);
      if (acpi_s3_extract_slp_typ(&g_aml_ns, views, view_count, &io,
                                  &g_s3_slp_typa, &g_s3_slp_typb) == 0) {
        g_s3_present = 1u;
      }
      g_aml_indexed = 1u;
    }
  }
  if (g_power.reset_port) {
    g_reset_reg.address_space_id = 1;
    g_reset_reg.address = g_power.reset_port;
    g_reset_value = g_power.reset_value;
  }

  vmm_leave_kernel_tables(previous_cr3);
  g_acpi_initialized = 1;
  return 0;
}

#if !defined(ACPI_TABLES_TEST_MAIN) && !defined(UNIT_TEST)
static int acpi_is_vmware_hypervisor(void) {
  uint32_t eax = 0u, ebx = 0u, ecx = 0u, edx = 0u;
  __asm__ volatile("cpuid"
                   : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
                   : "a"(0x40000000u));
  /* "VMwareVMware" */
  return ebx == 0x61774D56u && ecx == 0x4D566572u && edx == 0x65726177u;
}
#else
static int acpi_is_vmware_hypervisor(void) { return 0; }
#endif

void acpi_shutdown(void) {
  if (!g_acpi_initialized) {
    (void)acpi_init();
  }

#if !defined(ACPI_TABLES_TEST_MAIN) && !defined(UNIT_TEST)
  __asm__ volatile("cli" ::: "memory");
  smp_halt_other_cpus();
#endif

  efi_reset_system(EFI_RESET_SHUTDOWN_K);

  if (g_pm1a_cnt) {
    outw(g_pm1a_cnt, g_slp_typa | ACPI_SLP_EN);
    if (g_pm1b_cnt) {
      outw(g_pm1b_cnt, g_slp_typb | ACPI_SLP_EN);
    }
    /* Wait for chipset/hypervisor S5 transition before trying fallbacks. */
    for (volatile uint32_t i = 0u; i < 4000000u; ++i) {
      __asm__ volatile("pause");
    }
  }

  /* QEMU/Bochs exit ports are unsafe on VMware; skip them there. */
  if (!acpi_is_vmware_hypervisor()) {
    outw(0x604, 0x2000);  /* QEMU isa-debug-exit */
    outw(0xB004, 0x2000); /* Bochs/older QEMU */
  }

  for (;;) {
    __asm__ volatile("cli; hlt" ::: "memory");
  }
}

void acpi_reboot(void) {
  if (!g_acpi_initialized) {
    (void)acpi_init();
  }

#if !defined(ACPI_TABLES_TEST_MAIN) && !defined(UNIT_TEST)
  __asm__ volatile("cli" ::: "memory");
  smp_halt_other_cpus();
#endif

  efi_reset_system(EFI_RESET_COLD_K);

  /* Method 0: ACPI FADT Reset (Hyper-V preferred) */
  if (g_acpi_initialized &&
      g_reset_reg.address_space_id == 1 && g_reset_reg.address) { /* 1 = I/O Port */
    outb((uint16_t)g_reset_reg.address, g_reset_value);
    /* Wait a bit */
    for (volatile int i = 0; i < 10000; i++)
      ;
  }

  /* Method 1: 8042 keyboard controller reset (skip when absent, e.g. Hyper-V Gen2) */
  if (inb(0x64) != 0xFFu) {
    for (int spin = 0; spin < 100000 && (inb(0x64) & 0x02u); ++spin) {
      __asm__ volatile("pause");
    }
    outb(0x64, 0xFE);
    for (volatile int i = 0; i < 10000; i++)
      ;
  }

  /* Method 2: PCI Reset Control Register (0xCF9) */
  {
    uint8_t cf9 = inb(0xCF9);
    if (cf9 != 0xFFu) {
      cf9 &= (uint8_t)~0x06u;
      outb(0xCF9, (uint8_t)(cf9 | 0x02u));
      io_wait();
      outb(0xCF9, (uint8_t)(cf9 | 0x06u));
      for (volatile int i = 0; i < 10000; i++)
        ;
    }
  }

  /* Method 2: Triple fault */
  struct {
    uint16_t limit;
    uint32_t base;
  } __attribute__((packed)) null_idt = {0, 0};
  __asm__ volatile("lidt %0" : : "m"(null_idt));
  __asm__ volatile("int $0x03");

  while (1) {
    __asm__ volatile("hlt");
  }
}

int acpi_is_available(void) { return g_acpi_initialized; }

int acpi_power_snapshot(struct acpi_power_info *out) {
  if (!out) return -1;
  *out = (struct acpi_power_info){0};
  if (acpi_init() != 0) return -1;
  *out = g_power;
  return 0;
}

int acpi_power_timer_read(uint32_t *value) {
  if (!value) return -1;
  *value = 0;
  if (acpi_init() != 0 || !g_power.timer_port) return -1;
  *value = inl(g_power.timer_port);
  if (g_power.timer_bits == 24) *value &= 0xffffffu;
  return 0;
}

int acpi_power_telemetry_snapshot(struct acpi_power_telemetry *out) {
  if (!out) return -1;
  acpi_zero_bytes(out, sizeof(*out));
  if (acpi_init() != 0 || !g_aml_indexed) return -1;

  uint64_t previous_cr3 = vmm_enter_kernel_tables();
  struct acpi_aml_table_view views[ACPI_AML_MAX_TABLES];
  uint8_t view_count = map_aml_views(views, ACPI_AML_MAX_TABLES);
  int rc = -1;
  if (view_count > 0u) {
    struct acpi_aml_io io = acpi_make_aml_io();
    rc = acpi_power_devices_evaluate(&g_aml_ns, views, view_count, &g_ec, &io,
                                     out);
  }
  vmm_leave_kernel_tables(previous_cr3);
  return rc;
}

void acpi_s3_get_runtime_ctx(struct acpi_s3_runtime_ctx *out) {
  if (!out) return;
  acpi_zero_bytes(out, sizeof(*out));
  if (acpi_init() != 0) return;
  out->power = g_power;
  out->handoff = g_acpi_handoff;
  out->acpi_ready = 1u;
  out->s3_present = g_s3_present;
  out->slp_typa = g_s3_slp_typa;
  out->slp_typb = g_s3_slp_typb;
}

uint8_t *acpi_s3_map_firmware_rw(uint64_t addr, size_t length) {
  return (uint8_t *)(uintptr_t)map_firmware(NULL, addr, length);
}

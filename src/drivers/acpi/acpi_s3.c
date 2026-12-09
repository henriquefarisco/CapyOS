#include "drivers/acpi/acpi_s3.h"

#include "internal/acpi_s3_internal.h"

#if defined(__x86_64__) && !defined(ACPI_TABLES_TEST_MAIN) && \
    !defined(ACPI_S3_TEST_MAIN) && !defined(UNIT_TEST)
#include "arch/x86_64/interrupts.h"
#include "arch/x86_64/platform_timer.h"
#include "drivers/serial/serial_com1.h"
#include "drivers/storage/ahci.h"
#include "kernel/log/klog.h"
#include "memory/vmm.h"
#endif

#define EFI_CONVENTIONAL_MEMORY 7u
#define S3_WAKE_MIN_PHYS 0x10000ULL
#define S3_WAKE_MAX_PHYS 0x8F000ULL
#define S3_PAGE_SIZE 4096ULL

#define S3_TRAMP_DATA_OFF 0x200u
#define S3_TRAMP_GDTR_OFF 0x220u
#define S3_TRAMP_PM32_PTR_OFF 0x228u
#define S3_TRAMP_LM64_PTR_OFF 0x230u
#define S3_TRAMP_CR3_OFF 0x238u
#define S3_TRAMP_EFER_OFF 0x23Cu
#define S3_TRAMP_RESUME_OFF 0x240u
#define S3_TRAMP_STATE_OFF 0x248u

struct __attribute__((packed, aligned(16))) x64_s3_cpu_state {
  uint64_t rbx;
  uint64_t rbp;
  uint64_t r12;
  uint64_t r13;
  uint64_t r14;
  uint64_t r15;
  uint64_t rsp;
  uint64_t rflags;
  uint64_t resume_rip;
  uint64_t cr0;
  uint64_t cr3;
  uint64_t cr4;
  uint64_t efer;
  uint64_t star;
  uint64_t lstar;
  uint64_t fmask;
  uint64_t fs_base;
  uint64_t gs_base;
  uint64_t kernel_gs_base;
  uint16_t gdtr_limit;
  uint64_t gdtr_base;
  uint16_t idtr_limit;
  uint64_t idtr_base;
  uint16_t tss_sel;
  uint16_t pad_align;
  uint8_t fxsave_area[512];
};

_Static_assert(__builtin_offsetof(struct x64_s3_cpu_state, rbx) == 0x000, "rbx");
_Static_assert(__builtin_offsetof(struct x64_s3_cpu_state, rsp) == 0x030, "rsp");
_Static_assert(__builtin_offsetof(struct x64_s3_cpu_state, resume_rip) == 0x040, "rip");
_Static_assert(__builtin_offsetof(struct x64_s3_cpu_state, cr0) == 0x048, "cr0");
_Static_assert(__builtin_offsetof(struct x64_s3_cpu_state, efer) == 0x060, "efer");
_Static_assert(__builtin_offsetof(struct x64_s3_cpu_state, gdtr_limit) == 0x098, "gdtr");
_Static_assert(__builtin_offsetof(struct x64_s3_cpu_state, gdtr_base) == 0x09A, "gdtr_base");
_Static_assert(__builtin_offsetof(struct x64_s3_cpu_state, idtr_limit) == 0x0A2, "idtr");
_Static_assert(__builtin_offsetof(struct x64_s3_cpu_state, tss_sel) == 0x0AC, "tss_sel");
_Static_assert(__builtin_offsetof(struct x64_s3_cpu_state, fxsave_area) == 0x0B0, "fxsave");

static void s3_zero(void *dst, size_t n) {
  uint8_t *p = (uint8_t *)dst;
  for (size_t i = 0; i < n; ++i) p[i] = 0u;
}

static void s3_put32(uint8_t *p, uint32_t v) {
  for (unsigned i = 0; i < 4u; ++i) p[i] = (uint8_t)((v >> (8u * i)) & 0xFFu);
}

static void s3_put64(uint8_t *p, uint64_t v) {
  s3_put32(p, (uint32_t)v);
  s3_put32(p + 4, (uint32_t)(v >> 32));
}

static uint32_t s3_le32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int s3_scan_table_for_s3(const uint8_t *aml, uint32_t length,
                                uint8_t *out_typa, uint8_t *out_typb) {
  if (!aml || length < 8u) return -1;
  for (uint32_t i = 0u; i + 4u < length; ++i) {
    if (aml[i] != '_' || aml[i + 1] != 'S' || aml[i + 2] != '3' ||
        aml[i + 3] != '_') {
      continue;
    }
    uint32_t j = i + 4u;
    while (j < length && j < i + 30u) {
      if (aml[j] == 0x12u) { /* PackageOp */
        j++;
        if (j >= length) break;
        uint8_t lead = aml[j];
        if ((lead & 0xC0u) == 0u) j += 1u;
        else j += (uint32_t)(lead >> 6) + 1u;
        if (j >= length) break;
        uint8_t num_elems = aml[j++];
        if (num_elems < 1u) break;
        uint8_t vals[2] = {0u, 0u};
        int valid = 1;
        uint8_t to_read = num_elems >= 2u ? 2u : 1u;
        for (uint8_t k = 0u; k < to_read; ++k) {
          if (j >= length) { valid = 0; break; }
          if (aml[j] == 0x0Au && j + 1u < length && aml[j + 1u] <= 7u) {
            vals[k] = aml[j + 1u];
            j += 2u;
          } else if (aml[j] <= 1u) {
            vals[k] = aml[j];
            j += 1u;
          } else {
            valid = 0;
            break;
          }
        }
        if (valid) {
          *out_typa = vals[0];
          *out_typb = num_elems >= 2u ? vals[1] : vals[0];
          return 0;
        }
        break;
      }
      j++;
    }
  }
  return -1;
}

int acpi_s3_extract_slp_typ(const struct acpi_aml_ns *ns,
                            const struct acpi_aml_table_view *views,
                            uint8_t view_count, const struct acpi_aml_io *io,
                            uint8_t *out_typa, uint8_t *out_typb) {
  if (!out_typa || !out_typb) return -1;
  *out_typa = 0u;
  *out_typb = 0u;

  if (ns && views && view_count > 0u && io) {
    int16_t node = acpi_aml_resolve_path(ns, 0, "\\_S3_");
    if (node >= 0) {
      struct acpi_aml_value val;
      if (acpi_aml_eval_node(ns, views, view_count, io, node, NULL, 0u, &val) == 0 &&
          val.type == ACPI_AML_VAL_PACKAGE && val.pkg_count >= 1u &&
          val.pkg[0].type == ACPI_AML_VAL_INT && val.pkg[0].integer <= 7u) {
        uint64_t typa = val.pkg[0].integer;
        uint64_t typb = typa;
        if (val.pkg_count >= 2u && val.pkg[1].type == ACPI_AML_VAL_INT) {
          if (val.pkg[1].integer > 7u) return -1;
          typb = val.pkg[1].integer;
        }
        *out_typa = (uint8_t)typa;
        *out_typb = (uint8_t)typb;
        return 0;
      }
    }
  }

  if (views) {
    for (uint8_t i = 0u; i < view_count; ++i) {
      if (s3_scan_table_for_s3(views[i].data, views[i].length,
                               out_typa, out_typb) == 0) {
        return 0;
      }
    }
  }
  return -1;
}

int acpi_s3_select_wake_page(const struct boot_handoff *handoff,
                             int (*is_writable)(uint64_t),
                             uint64_t *out_phys) {
  if (!out_phys) return -1;
  *out_phys = 0u;
  if (!handoff || !handoff->memmap || handoff->memmap_desc_size < 40u ||
      handoff->memmap_entries == 0u ||
      handoff->memmap_entries > handoff->memmap_size / handoff->memmap_desc_size) {
    return -1;
  }

  const uint8_t *map = (const uint8_t *)(uintptr_t)handoff->memmap;
  for (uint32_t i = 0u; i < handoff->memmap_entries; ++i) {
    const uint8_t *d = map + (size_t)i * handoff->memmap_desc_size;
    uint32_t type = s3_le32(d);
    uint64_t start = (uint64_t)s3_le32(d + 8) | ((uint64_t)s3_le32(d + 12) << 32);
    uint64_t pages = (uint64_t)s3_le32(d + 24) | ((uint64_t)s3_le32(d + 28) << 32);
    if (type != EFI_CONVENTIONAL_MEMORY || pages == 0u) continue;
    if (pages > UINT64_MAX / S3_PAGE_SIZE) continue;
    uint64_t end = start + pages * S3_PAGE_SIZE;
    if (end <= S3_WAKE_MIN_PHYS || start > S3_WAKE_MAX_PHYS) continue;

    uint64_t lo = start < S3_WAKE_MIN_PHYS
                      ? S3_WAKE_MIN_PHYS
                      : ((start + S3_PAGE_SIZE - 1u) & ~(S3_PAGE_SIZE - 1u));
    uint64_t hi = end < (S3_WAKE_MAX_PHYS + S3_PAGE_SIZE)
                      ? end
                      : (S3_WAKE_MAX_PHYS + S3_PAGE_SIZE);
    for (uint64_t cand = lo; cand + S3_PAGE_SIZE <= hi; cand += S3_PAGE_SIZE) {
      if (!is_writable || is_writable(cand)) {
        *out_phys = cand;
        return 0;
      }
    }
  }
  return -1;
}

int acpi_s3_validate_plan(const struct acpi_power_info *info,
                          uint8_t s3_present, uint8_t s3_typa, uint8_t s3_typb,
                          uint64_t wake_phys, uint64_t kernel_cr3,
                          uint32_t runtime_flags, int tables_active,
                          struct acpi_s3_plan *out, const char **out_reason) {
  if (out) s3_zero(out, sizeof(*out));
  if (out_reason) *out_reason = "invalid arguments";
  if (!info || !out) return -1;

  if ((runtime_flags & BOOT_HANDOFF_RUNTIME_BOOT_SERVICES_ACTIVE) != 0u) {
    if (out_reason) *out_reason = "firmware boot services still active";
    return -1;
  }
  if (!tables_active) {
    if (out_reason) *out_reason = "native descriptor tables inactive";
    return -1;
  }
  if ((info->flags & (1u << 20)) != 0u) {
    if (out_reason) *out_reason = "hardware-reduced ACPI unsupported";
    return -1;
  }
  if (!info->facs_valid || !info->facs_address) {
    if (out_reason) *out_reason = "FACS table unavailable";
    return -1;
  }
  if (!info->pm1a_control) {
    if (out_reason) *out_reason = "PM1a control block unavailable";
    return -1;
  }
  if (!s3_present || s3_typa > 7u || s3_typb > 7u) {
    if (out_reason) *out_reason = "_S3 sleep object unavailable";
    return -1;
  }
  if (wake_phys < S3_WAKE_MIN_PHYS || wake_phys > S3_WAKE_MAX_PHYS ||
      (wake_phys & (S3_PAGE_SIZE - 1u)) != 0u) {
    if (out_reason) *out_reason = "low real-mode wake page unavailable";
    return -1;
  }
  if (!kernel_cr3 || kernel_cr3 >= 0x100000000ULL || (kernel_cr3 & 0xFFFull) != 0u) {
    if (out_reason) *out_reason = "kernel CR3 unsuitable for 32-bit wake";
    return -1;
  }

  out->facs_address = info->facs_address;
  out->wake_phys = wake_phys;
  out->kernel_cr3 = kernel_cr3;
  out->pm1a_control = info->pm1a_control;
  out->pm1b_control = info->pm1b_control;
  out->pm1a_event = info->pm1a_event;
  out->pm1b_event = info->pm1b_event;
  out->slp_typa = s3_typa;
  out->slp_typb = s3_typb;
  if (out_reason) *out_reason = "ready";
  return 0;
}

int acpi_s3_facs_set_wake_vector(uint8_t *facs, size_t facs_len,
                                 uint32_t wake_phys) {
  if (!facs || facs_len < 64u) return -1;
  if (facs[0] != 'F' || facs[1] != 'A' || facs[2] != 'C' || facs[3] != 'S') {
    return -1;
  }
  if (s3_le32(facs + 4) < 64u) return -1;
  s3_put32(facs + 12, wake_phys);
  s3_put64(facs + 24, 0ULL);
  return 0;
}

void acpi_s3_clear_tss_busy(uint64_t *gdt_tss_low) {
  if (!gdt_tss_low) return;
  *gdt_tss_low &= ~(1ULL << 41);
}

#if defined(__x86_64__) && !defined(ACPI_TABLES_TEST_MAIN) && \
    !defined(ACPI_S3_TEST_MAIN) && !defined(UNIT_TEST)

extern const uint8_t x64_s3_wake_trampoline_start[];
extern const uint8_t x64_s3_wake_pm32[];
extern const uint8_t x64_s3_wake_lm64[];
extern const uint8_t x64_s3_wake_trampoline_end[];
extern int x64_s3_enter_asm(struct x64_s3_cpu_state *state, uint16_t pm1a_cnt,
                            uint16_t pm1b_cnt, uint16_t pm1a_evt,
                            uint16_t pm1b_evt, uint32_t slp_packed);
extern void x64_s3_resume_64(struct x64_s3_cpu_state *state);

static struct x64_s3_cpu_state g_s3_cpu_state;
static uint8_t g_s3_wake_backup[4096];
static uint32_t g_s3_resume_count = 0u;

static void s3_copy(void *dst, const void *src, size_t n) {
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  for (size_t i = 0; i < n; ++i) d[i] = s[i];
}

static void s3_put16(uint8_t *p, uint16_t v) {
  p[0] = (uint8_t)(v & 0xFFu);
  p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static uint32_t s3_detect_efer_bits(void) {
  uint32_t eax = 0, ebx = 0, ecx = 0, edx = 0;
  __asm__ volatile("cpuid"
                   : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
                   : "a"(0x80000001u));
  uint32_t bits = 1u << 8; /* LME */
  if (edx & (1u << 20)) bits |= (1u << 11); /* NXE */
  return bits;
}

static void s3_prepare_trampoline(uint8_t *wake_page, uint64_t wake_phys,
                                  uint64_t kernel_cr3) {
  size_t code_len = (size_t)(x64_s3_wake_trampoline_end -
                             x64_s3_wake_trampoline_start);
  s3_zero(wake_page, 4096u);
  if (code_len > S3_TRAMP_DATA_OFF) code_len = S3_TRAMP_DATA_OFF;
  s3_copy(wake_page, x64_s3_wake_trampoline_start, code_len);

  /* Temporary flat GDT at +0x200 (null, 32-bit code, 32-bit data, 64-bit code) */
  s3_put64(wake_page + S3_TRAMP_DATA_OFF + 0x00, 0x0000000000000000ULL);
  s3_put64(wake_page + S3_TRAMP_DATA_OFF + 0x08, 0x00CF9A000000FFFFULL);
  s3_put64(wake_page + S3_TRAMP_DATA_OFF + 0x10, 0x00CF92000000FFFFULL);
  s3_put64(wake_page + S3_TRAMP_DATA_OFF + 0x18, 0x00AF9A000000FFFFULL);

  s3_put16(wake_page + S3_TRAMP_GDTR_OFF, 31u);
  s3_put32(wake_page + S3_TRAMP_GDTR_OFF + 2u,
           (uint32_t)(wake_phys + S3_TRAMP_DATA_OFF));

  uint32_t pm32_off = (uint32_t)(x64_s3_wake_pm32 - x64_s3_wake_trampoline_start);
  s3_put32(wake_page + S3_TRAMP_PM32_PTR_OFF, (uint32_t)wake_phys + pm32_off);
  s3_put16(wake_page + S3_TRAMP_PM32_PTR_OFF + 4u, 0x08u);

  uint32_t lm64_off = (uint32_t)(x64_s3_wake_lm64 - x64_s3_wake_trampoline_start);
  s3_put32(wake_page + S3_TRAMP_LM64_PTR_OFF, (uint32_t)wake_phys + lm64_off);
  s3_put16(wake_page + S3_TRAMP_LM64_PTR_OFF + 4u, 0x18u);

  s3_put32(wake_page + S3_TRAMP_CR3_OFF, (uint32_t)kernel_cr3);
  s3_put32(wake_page + S3_TRAMP_EFER_OFF, s3_detect_efer_bits());
  s3_put64(wake_page + S3_TRAMP_RESUME_OFF,
           (uint64_t)(uintptr_t)&x64_s3_resume_64);
  s3_put64(wake_page + S3_TRAMP_STATE_OFF,
           (uint64_t)(uintptr_t)&g_s3_cpu_state);
}

static int s3_build_runtime_plan(struct acpi_s3_plan *out,
                                 const char **out_reason) {
  struct acpi_s3_runtime_ctx ctx;
  acpi_s3_get_runtime_ctx(&ctx);
  if (!ctx.acpi_ready) {
    if (out_reason) *out_reason = "ACPI not initialized";
    return -1;
  }
  uint64_t wake_phys = 0u;
  if (ctx.handoff) {
    (void)acpi_s3_select_wake_page(ctx.handoff, vmm_identity_is_writable,
                                   &wake_phys);
  }
  uint32_t runtime_flags = ctx.handoff ? ctx.handoff->runtime_flags
                                       : BOOT_HANDOFF_RUNTIME_BOOT_SERVICES_ACTIVE;
  return acpi_s3_validate_plan(&ctx.power, ctx.s3_present, ctx.slp_typa,
                               ctx.slp_typb, wake_phys, vmm_kernel_pml4_phys(),
                               runtime_flags, x64_platform_tables_active(),
                               out, out_reason);
}

int acpi_s3_get_status(struct acpi_s3_status *out) {
  if (!out) return -1;
  s3_zero(out, sizeof(*out));
  struct acpi_s3_plan plan;
  const char *reason = "unavailable";
  if (s3_build_runtime_plan(&plan, &reason) == 0) {
    out->supported = 1u;
    out->slp_typa = plan.slp_typa;
    out->slp_typb = plan.slp_typb;
    out->resume_count = g_s3_resume_count;
    out->wake_phys = plan.wake_phys;
    out->reason = reason;
    return 0;
  }
  out->supported = 0u;
  out->resume_count = g_s3_resume_count;
  out->reason = reason;
  return 0;
}

int acpi_s3_suspend(void) {
  struct acpi_s3_plan plan;
  const char *reason = "unavailable";
  if (s3_build_runtime_plan(&plan, &reason) != 0) {
    klog(KLOG_WARN, "[acpi] S3 suspend refused: preconditions unmet.");
    return -1;
  }

  uint64_t saved_rflags = 0u;
  __asm__ volatile("pushfq; popq %0" : "=r"(saved_rflags));
  x64_interrupts_disable();
  x64_platform_timer_suspend();

  uint64_t prev_cr3 = vmm_enter_kernel_tables();
  uint8_t *facs = acpi_s3_map_firmware_rw(plan.facs_address, 64u);
  if (!facs || acpi_s3_facs_set_wake_vector(facs, 64u,
                                            (uint32_t)plan.wake_phys) != 0) {
    vmm_leave_kernel_tables(prev_cr3);
    x64_platform_timer_resume();
    if (saved_rflags & (1ULL << 9)) x64_interrupts_enable();
    klog(KLOG_ERROR, "[acpi] S3 suspend refused: FACS unmapped.");
    return -1;
  }

  uint8_t *wake_page = (uint8_t *)(uintptr_t)plan.wake_phys;
  s3_copy(g_s3_wake_backup, wake_page, sizeof(g_s3_wake_backup));
  s3_prepare_trampoline(wake_page, plan.wake_phys, plan.kernel_cr3);
  s3_zero(&g_s3_cpu_state, sizeof(g_s3_cpu_state));

  uint32_t slp_packed = (uint32_t)plan.slp_typa |
                        ((uint32_t)plan.slp_typb << 16);
  int rc = x64_s3_enter_asm(&g_s3_cpu_state, plan.pm1a_control,
                            plan.pm1b_control, plan.pm1a_event,
                            plan.pm1b_event, slp_packed);

  /* Clear waking vector and restore original low page contents. */
  (void)acpi_s3_facs_set_wake_vector(facs, 64u, 0u);
  s3_copy(wake_page, g_s3_wake_backup, sizeof(g_s3_wake_backup));
  s3_zero(g_s3_wake_backup, sizeof(g_s3_wake_backup));

  x64_interrupts_resume_pic();
  com1_init();
  (void)ahci_resume();
  x64_platform_timer_resume();
  vmm_leave_kernel_tables(prev_cr3);

  if (rc == 0) {
    g_s3_resume_count++;
    klog(KLOG_INFO, "[acpi] S3 resume completed.");
  } else {
    klog(KLOG_WARN, "[acpi] S3 sleep transition did not complete.");
  }

  if (saved_rflags & (1ULL << 9)) x64_interrupts_enable();
  return rc;
}

#else

int acpi_s3_get_status(struct acpi_s3_status *out) {
  if (!out) return -1;
  s3_zero(out, sizeof(*out));
  out->reason = "host test environment";
  return -1;
}

int acpi_s3_suspend(void) { return -1; }

#endif

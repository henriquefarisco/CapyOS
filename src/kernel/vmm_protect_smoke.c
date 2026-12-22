/* Gated T02 (P02, Etapa 16B) runtime smoke for QEMU 1 vCPU and 4 vCPUs.
 * Compiled into a no-op outside -DCAPYOS_VMM_PROTECT_SMOKE so release
 * kernels carry zero smoke code or data. */
#ifdef CAPYOS_VMM_PROTECT_SMOKE

#include "arch/x86_64/smp.h"
#include "arch/x86_64/timebase.h"
#include "drivers/serial/serial_com1.h"
#include "kernel/elf_loader.h"
#include "kernel/scheduler_work.h"
#include "kernel/syscall_native_abi.h"
#include "memory/pmm.h"
#include "memory/vmm.h"
#include "memory/vmm_protect.h"

#define T02_PTE_PHYS_MASK 0x000FFFFFFFFFF000ULL

#include <stddef.h>
#include <stdint.h>

#define T02_ELF_RX_VA      0x04200000ULL
#define T02_ELF_SIBLING_VA 0x04201000ULL
#define T02_ELF_CROSS0_VA  0x03FFF000ULL
#define T02_ELF_CROSS1_VA  0x04000000ULL
#define T02_ALIAS_VA       0x04204000ULL
#define T02_COW_VA         0x04002000ULL

static uint8_t g_t02_elf_buf[4096];
static uint8_t g_t02_ap_stack[SCHED_WORK_STACK_BYTES] __attribute__((aligned(16)));
static struct scheduler_work g_t02_work;

struct t02_ap_ctx {
  struct vmm_address_space *as;
  volatile int stage;
  volatile uint64_t ap_pte_before;
  volatile uint64_t ap_pte_after;
  volatile uint64_t ap_sibling_after;
  volatile uint32_t ap_cpu;
  volatile uint64_t ap_probe_val;
};

static struct t02_ap_ctx g_t02_ap;

static void t02_dbgcon_putc(char c) {
  __asm__ volatile("outb %0, %1" : : "a"(c), "Nd"((uint16_t)0xE9));
}

static void t02_log(const char *s) {
  for (size_t i = 0u; s[i]; ++i) t02_dbgcon_putc(s[i]);
  com1_puts(s);
}

static void t02_log_u64(uint64_t v) {
  char buf[24];
  int n = 0;
  if (v == 0u) {
    t02_log("0");
    return;
  }
  while (v > 0u && n < 22) {
    buf[n++] = (char)('0' + (v % 10u));
    v /= 10u;
  }
  while (n > 0) {
    char c[2] = {buf[--n], '\0'};
    t02_log(c);
  }
}

static void t02_fail(const char *reason) {
  t02_log("[T02] FAIL: ");
  t02_log(reason);
  t02_log("\n");
}

static uint64_t t02_walk_leaf(const struct vmm_address_space *as, uint64_t va) {
  const uint64_t *t;
  uint64_t e;
  if (!as || !as->pml4_virt) return 0ULL;
  t = as->pml4_virt;
  e = t[(va >> 39) & 0x1FFu];
  if (!(e & VMM_PAGE_PRESENT)) return 0ULL;
  t = (const uint64_t *)(uintptr_t)(e & T02_PTE_PHYS_MASK);
  e = t[(va >> 30) & 0x1FFu];
  if (!(e & VMM_PAGE_PRESENT) || (e & VMM_PAGE_HUGE)) return 0ULL;
  t = (const uint64_t *)(uintptr_t)(e & T02_PTE_PHYS_MASK);
  e = t[(va >> 21) & 0x1FFu];
  if (!(e & VMM_PAGE_PRESENT) || (e & VMM_PAGE_HUGE)) return 0ULL;
  t = (const uint64_t *)(uintptr_t)(e & T02_PTE_PHYS_MASK);
  return t[(va >> 12) & 0x1FFu];
}

static size_t t02_build_elf(uint64_t va0, uint64_t ms0, uint32_t fl0,
                            uint64_t va1, uint64_t ms1, uint32_t fl1) {
  struct elf64_header *h = (struct elf64_header *)g_t02_elf_buf;
  struct elf64_phdr *p =
      (struct elf64_phdr *)(g_t02_elf_buf + sizeof(struct elf64_header));
  size_t i;
  for (i = 0u; i < sizeof(g_t02_elf_buf); ++i) g_t02_elf_buf[i] = 0u;
  h->e_ident[0] = 0x7Fu;
  h->e_ident[1] = 'E';
  h->e_ident[2] = 'L';
  h->e_ident[3] = 'F';
  h->e_ident[4] = 2u;
  h->e_ident[5] = 1u;
  h->e_type = ET_EXEC;
  h->e_machine = EM_X86_64;
  h->e_version = 1u;
  h->e_entry = va0;
  h->e_phoff = sizeof(struct elf64_header);
  h->e_ehsize = sizeof(struct elf64_header);
  h->e_phentsize = sizeof(struct elf64_phdr);
  h->e_phnum = 2u;

  p[0].p_type = PT_LOAD;
  p[0].p_flags = fl0;
  p[0].p_offset = 0x200u;
  p[0].p_vaddr = va0;
  p[0].p_filesz = 16u;
  p[0].p_memsz = ms0;
  p[0].p_align = 4096u;

  p[1].p_type = PT_LOAD;
  p[1].p_flags = fl1;
  p[1].p_offset = 0x300u;
  p[1].p_vaddr = va1;
  p[1].p_filesz = 16u;
  p[1].p_memsz = ms1;
  p[1].p_align = 4096u;

  /* Put recognizable marker bytes in seg0 (payload at offset 0x200). */
  g_t02_elf_buf[0x200u] = 0xC3u;
  g_t02_elf_buf[0x201u] = 0x90u;
  g_t02_elf_buf[0x202u] = 0x5Au;
  g_t02_elf_buf[0x203u] = 0xA5u;
  return sizeof(g_t02_elf_buf);
}

static inline uint64_t t02_read_cr3(void) {
  uint64_t v;
  __asm__ volatile("movq %%cr3, %0" : "=r"(v));
  return v;
}

static inline void t02_write_cr3(uint64_t v) {
  __asm__ volatile("movq %0, %%cr3" : : "r"(v) : "memory");
}

static void t02_ap_entry(void *arg) {
  struct t02_ap_ctx *ctx = (struct t02_ap_ctx *)arg;
  uint64_t saved_cr3 = t02_read_cr3();
  volatile uint64_t *rx_ptr = (volatile uint64_t *)T02_ELF_RX_VA;
  uint64_t prev_tbl;
  uint64_t t0;
  ctx->ap_cpu = scheduler_work_cpu();
  t02_write_cr3(ctx->as->pml4_phys);
  ctx->ap_probe_val = *rx_ptr;
  ctx->ap_pte_before = t02_walk_leaf(ctx->as, T02_ELF_RX_VA);
  __asm__ volatile("sti" ::: "memory");
  __atomic_store_n(&ctx->stage, 1, __ATOMIC_RELEASE);
  t0 = x64_timebase_now_us();
  while (__atomic_load_n(&ctx->stage, __ATOMIC_ACQUIRE) < 2) {
    __asm__ volatile("pause" ::: "memory");
    if (x64_timebase_now_us() - t0 > 500000u) break;
  }
  __asm__ volatile("cli" ::: "memory");
  prev_tbl = vmm_enter_kernel_tables();
  ctx->ap_pte_after = t02_walk_leaf(ctx->as, T02_ELF_RX_VA);
  ctx->ap_sibling_after = t02_walk_leaf(ctx->as, T02_ELF_SIBLING_VA);
  vmm_leave_kernel_tables(prev_tbl);
  t02_write_cr3(saved_cr3);
  __atomic_store_n(&ctx->stage, 3, __ATOMIC_RELEASE);
}

void vmm_protect_smoke_run(void) {
  struct pmm_stats base_pmm, after_pmm;
  struct vmm_address_space *as = NULL;
  struct vmm_address_space *child = NULL;
  struct elf_load_result res;
  size_t elf_sz;
  uint64_t pte_rx, pte_sib, pte_c0, pte_c1, phys_c0, phys_pn, phys_cow;
  uint64_t cow_phys_new;
  uint32_t online = smp_online_count();
  int ok = 1;

  t02_log("[T02] start online=");
  t02_log_u64(online);
  t02_log("\n");

  pmm_stats_get(&base_pmm);
  as = vmm_create_address_space();
  if (!as) {
    t02_fail("create_as");
    return;
  }

  /* 1. Reject RWX ELF and ELF overlapping kernel base 0x10000000. */
  elf_sz = t02_build_elf(T02_ELF_RX_VA, 4096u, PF_R | PF_W | PF_X,
                         T02_ELF_CROSS0_VA, 4096u, PF_R | PF_W);
  if (elf_load(as, g_t02_elf_buf, elf_sz, &res) == 0) {
    t02_fail("rwx_elf_accepted");
    ok = 0;
  }
  elf_sz = t02_build_elf(0x0FFFF000ULL, 8192u, PF_R | PF_X,
                         T02_ELF_CROSS0_VA, 4096u, PF_R | PF_W);
  if (elf_load(as, g_t02_elf_buf, elf_sz, &res) == 0) {
    t02_fail("kernel_overlap_accepted");
    ok = 0;
  }

  /* 2. Load valid ELF above 0x04000000 AND crossing 64 MiB boundary. */
  elf_sz = t02_build_elf(T02_ELF_RX_VA, 4096u, PF_R | PF_X,
                         T02_ELF_CROSS0_VA, 8192u, PF_R | PF_W);
  if (elf_load(as, g_t02_elf_buf, elf_sz, &res) != 0) {
    t02_fail("valid_elf_load_failed");
    ok = 0;
    goto cleanup;
  }
  pte_rx = t02_walk_leaf(as, T02_ELF_RX_VA);
  pte_sib = t02_walk_leaf(as, T02_ELF_SIBLING_VA);
  pte_c0 = t02_walk_leaf(as, T02_ELF_CROSS0_VA);
  pte_c1 = t02_walk_leaf(as, T02_ELF_CROSS1_VA);
  if (!(pte_rx & VMM_PAGE_PRESENT) || !(pte_rx & VMM_PAGE_USER) ||
      (pte_rx & VMM_PAGE_WRITE) || (pte_rx & VMM_PAGE_NX)) {
    t02_fail("rx_pte_bad");
    ok = 0;
  }
  if ((pte_sib & VMM_PAGE_USER) != 0ULL) {
    t02_fail("sibling_exposed_to_user");
    ok = 0;
  }
  if (!(pte_c0 & VMM_PAGE_USER) || !(pte_c0 & VMM_PAGE_WRITE) ||
      !(pte_c0 & VMM_PAGE_NX) || !(pte_c1 & VMM_PAGE_USER) ||
      !(pte_c1 & VMM_PAGE_WRITE) || !(pte_c1 & VMM_PAGE_NX)) {
    t02_fail("cross64m_rw_pte_bad");
    ok = 0;
  }

  /* 3. Unaligned / RWX / alias / unauthorized EXEC transition checks. */
  if (vmm_protect_range(as, T02_ELF_CROSS0_VA + 1u, 1u, VMM_PROT_READ, 0) == 0) {
    t02_fail("unaligned_allowed");
    ok = 0;
  }
  if (vmm_protect_range(as, T02_ELF_CROSS0_VA, 1u,
                        VMM_PROT_WRITE | VMM_PROT_EXEC, 1) != CAPY_ERR_ACCESS) {
    t02_fail("rwx_protect_allowed");
    ok = 0;
  }
  phys_c0 = pte_c0 & T02_PTE_PHYS_MASK;
  if (vmm_map_page(as, T02_ALIAS_VA, phys_c0,
                   VMM_PAGE_USER | VMM_PAGE_WRITE | VMM_PAGE_NX) != 0) {
    t02_fail("alias_map_failed");
    ok = 0;
    goto cleanup;
  }
  if (vmm_protect_range(as, T02_ELF_CROSS0_VA, 1u,
                        VMM_PROT_READ | VMM_PROT_EXEC, 1) != CAPY_ERR_ACCESS) {
    t02_fail("writable_alias_not_rejected");
    ok = 0;
  }
  /* Clear alias without freeing phys_c0 (still owned by T02_ELF_CROSS0_VA). */
  {
    uint64_t *pt_a = vmm_ensure_user_pt(as, T02_ALIAS_VA, 0);
    if (pt_a) pt_a[(T02_ALIAS_VA >> 12) & 0x1FFu] = 0ULL;
  }
  if (vmm_protect_range(as, T02_ELF_CROSS0_VA, 1u,
                        VMM_PROT_READ | VMM_PROT_EXEC, 0) != CAPY_ERR_ACCESS) {
    t02_fail("unauth_exec_allowed");
    ok = 0;
  }
  if (vmm_protect_range(as, T02_ELF_CROSS0_VA, 1u,
                        VMM_PROT_READ | VMM_PROT_EXEC, 1) != 0) {
    t02_fail("auth_exec_failed");
    ok = 0;
  }

  /* 4. Protect before first touch + CoW/PROT_NONE fork refcount safety. */
  if (vmm_register_anon_region(as, VMM_USER_MMAP_BASE, 4u,
                               VMM_PAGE_USER | VMM_PAGE_WRITE | VMM_PAGE_NX) != 0) {
    t02_fail("anon_reg_failed");
    ok = 0;
    goto cleanup;
  }
  if (vmm_protect_range(as, VMM_USER_MMAP_BASE + VMM_PAGE_SIZE, 1u,
                        VMM_PROT_NONE, 0) != 0) {
    t02_fail("prot_none_before_touch_failed");
    ok = 0;
  }
  {
    struct vmm_anon_region *r =
        vmm_anon_region_find(as, VMM_USER_MMAP_BASE + VMM_PAGE_SIZE);
    if (!r || !(r->flags & VMM_REGION_PROT_NONE)) {
      t02_fail("prot_none_region_missing");
      ok = 0;
    }
  }
  if (vmm_protect_range(as, T02_ELF_CROSS1_VA, 1u, VMM_PROT_NONE, 0) != 0) {
    t02_fail("prot_none_resident_failed");
    ok = 0;
  }
  phys_pn = pte_c1 & T02_PTE_PHYS_MASK;
  cow_phys_new = pmm_alloc_page();
  if (!cow_phys_new ||
      vmm_map_page(as, T02_COW_VA, cow_phys_new,
                   VMM_PAGE_USER | VMM_PAGE_WRITE | VMM_PAGE_NX) != 0) {
    if (cow_phys_new) pmm_free_page(cow_phys_new);
    t02_fail("cow_map_failed");
    ok = 0;
    goto cleanup;
  }
  phys_cow = cow_phys_new;
  child = vmm_clone_address_space(as);
  if (!child) {
    t02_fail("clone_as_failed");
    ok = 0;
    goto cleanup;
  }
  if (pmm_frame_refcount_get(phys_pn) < 2u) {
    t02_fail("prot_none_refcount_not_bumped");
    ok = 0;
  }
  if (pmm_frame_refcount_get(phys_cow) < 2u) {
    t02_fail("cow_refcount_not_bumped");
    ok = 0;
  }
  /* Transition CoW page in parent to RX -> COW must clear to avoid RWX fault. */
  if (vmm_protect_range(as, T02_COW_VA, 1u,
                        VMM_PROT_READ | VMM_PROT_EXEC, 1) != 0) {
    t02_fail("cow_to_rx_failed");
    ok = 0;
  } else {
    uint64_t p = t02_walk_leaf(as, T02_COW_VA);
    if ((p & VMM_PAGE_COW) || (p & VMM_PAGE_WRITE) || (p & VMM_PAGE_NX)) {
      t02_fail("cow_to_rx_left_unsafe_bits");
      ok = 0;
    }
  }
  vmm_destroy_address_space(child);
  child = NULL;
  if (pmm_is_free(phys_pn)) {
    t02_fail("prot_none_premature_free");
    ok = 0;
  }

  /* 5. SMP TLB shootdown across active AP running on target CR3. */
  if (online > 1u) {
    uint64_t ack_before = smp_tlb_ack_total();
    uint64_t ack_after;
    uint64_t t0;
    uint64_t bsp_pte;
    g_t02_ap.as = as;
    g_t02_ap.stage = 0;
    g_t02_ap.ap_pte_before = 0ULL;
    g_t02_ap.ap_pte_after = 0ULL;
    g_t02_ap.ap_sibling_after = 0ULL;
    g_t02_ap.ap_cpu = 0u;
    g_t02_ap.ap_probe_val = 0ULL;
    if (scheduler_work_submit_idle_ap(&g_t02_work, g_t02_ap_stack, t02_ap_entry,
                                      &g_t02_ap, 1u) != 0) {
      t02_fail("submit_idle_ap_failed");
      ok = 0;
    } else {
      t0 = x64_timebase_now_us();
      while (__atomic_load_n(&g_t02_ap.stage, __ATOMIC_ACQUIRE) < 1) {
        __asm__ volatile("pause" ::: "memory");
        if (x64_timebase_now_us() - t0 > 500000u) break;
      }
      if (g_t02_ap.stage < 1) {
        t02_fail("ap_stage1_timeout");
        ok = 0;
      } else {
        if (vmm_protect_range(as, T02_ELF_RX_VA, 1u, VMM_PROT_NONE, 0) != 0) {
          t02_fail("ap_protect_none_failed");
          ok = 0;
        }
        __atomic_store_n(&g_t02_ap.stage, 2, __ATOMIC_RELEASE);
        t0 = x64_timebase_now_us();
        while (!scheduler_work_done(&g_t02_work)) {
          __asm__ volatile("pause" ::: "memory");
          if (x64_timebase_now_us() - t0 > 500000u) break;
        }
        ack_after = smp_tlb_ack_total();
        bsp_pte = t02_walk_leaf(as, T02_ELF_RX_VA);
        if (ack_after - ack_before < (uint64_t)(online - 1u)) {
          t02_fail("smp_tlb_ack_short");
          ok = 0;
        }
        if (g_t02_ap.ap_pte_after != bsp_pte ||
            !(g_t02_ap.ap_pte_after & VMM_REGION_PROT_NONE) ||
            (g_t02_ap.ap_pte_after & VMM_PAGE_USER) ||
            (g_t02_ap.ap_sibling_after & VMM_PAGE_USER)) {
          t02_fail("ap_pte_mismatch");
          ok = 0;
        }
        t02_log("[T02] ap_cpu=");
        t02_log_u64(g_t02_ap.ap_cpu);
        t02_log(" tlb_acks=");
        t02_log_u64(ack_after - ack_before);
        t02_log("\n");
      }
    }
  } else {
    if (vmm_protect_range(as, T02_ELF_RX_VA, 1u, VMM_PROT_NONE, 0) != 0) {
      t02_fail("up_protect_none_failed");
      ok = 0;
    }
  }

cleanup:
  if (child) vmm_destroy_address_space(child);
  if (as) vmm_destroy_address_space(as);
  pmm_stats_get(&after_pmm);
  if (after_pmm.used_pages != base_pmm.used_pages ||
      after_pmm.free_pages != base_pmm.free_pages) {
    t02_fail("pmm_leak");
    t02_log("[T02] pmm base_used=");
    t02_log_u64(base_pmm.used_pages);
    t02_log(" after_used=");
    t02_log_u64(after_pmm.used_pages);
    t02_log("\n");
    ok = 0;
  }
  if (ok) {
    t02_log("[T02] PASS online=");
    t02_log_u64(online);
    t02_log(" pmm_delta=0\n");
  }
}

#endif /* CAPYOS_VMM_PROTECT_SMOKE */

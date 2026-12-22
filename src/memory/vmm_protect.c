/* Kernel-only lazy huge-page splitting, alias check, and W^X mprotect
 * implementation for P02 (Etapa 16B). Separated from vmm.c to stay under
 * the 900-LOC per-file limit. */
#include "memory/vmm_protect.h"

#include "arch/x86_64/smp.h"
#include "kernel/syscall_native_abi.h"
#include "memory/internal/vmm_internal.h"
#include "memory/pmm.h"

#include <stddef.h>
#include <stdint.h>

static uint64_t vp_level_span(int level) {
  if (level == 3) return 1ULL << 30;
  if (level == 2) return 1ULL << 21;
  return (uint64_t)VMM_PAGE_SIZE;
}

static int vp_split_huge_slot(uint64_t *slot, int level) {
  uint64_t entry = *slot;
  uint64_t child_phys;
  uint64_t *child;
  uint64_t leaf_flags;
  uint64_t leaf_phys_base;
  uint64_t span;
  int k;

  if (!(entry & VMM_PAGE_PRESENT) || !(entry & VMM_PAGE_HUGE)) return 0;
  child_phys = pmm_alloc_page();
  if (!child_phys) return -1;
  child = (uint64_t *)(uintptr_t)child_phys;
  leaf_flags = entry & ~(VMM_PTE_PHYS_MASK | VMM_PAGE_HUGE | VMM_PAGE_USER);
  leaf_phys_base = entry & VMM_PTE_PHYS_MASK;
  span = vp_level_span(level - 1);
  for (k = 0; k < 512; ++k) {
    uint64_t sub = leaf_flags | (leaf_phys_base + (uint64_t)k * span);
    if (level - 1 > 1) sub |= VMM_PAGE_HUGE;
    child[k] = sub;
  }
  /* Publish directory pointing to the 4 KiB table. Clear HUGE and NX on the
   * parent; mark USER so vmm_destroy_address_space reclaims this table while
   * untouched sibling leaves remain supervisor-only (USER == 0). */
  __atomic_store_n(slot,
                   (entry & ~(VMM_PTE_PHYS_MASK | VMM_PAGE_HUGE | VMM_PAGE_NX)) |
                       child_phys | VMM_PAGE_USER,
                   __ATOMIC_RELEASE);
  return 0;
}

static uint64_t *vp_alloc_zero_table(void) {
  uint64_t phys = pmm_alloc_page();
  uint64_t *tbl;
  int i;
  if (!phys) return NULL;
  tbl = (uint64_t *)(uintptr_t)phys;
  for (i = 0; i < 512; ++i) tbl[i] = 0ULL;
  return tbl;
}

uint64_t *vmm_ensure_user_pt(struct vmm_address_space *as, uint64_t virt,
                             int mark_user_parents) {
  uint64_t *pml4;
  uint64_t *pdpt;
  uint64_t *pd;
  uint32_t pml4_idx = (uint32_t)((virt >> 39) & 0x1FFu);
  uint32_t pdpt_idx = (uint32_t)((virt >> 30) & 0x1FFu);
  uint32_t pd_idx = (uint32_t)((virt >> 21) & 0x1FFu);
  uint64_t tflags = VMM_PAGE_PRESENT | VMM_PAGE_WRITE |
                    (mark_user_parents ? VMM_PAGE_USER : 0ULL);

  if (!as || !as->pml4_virt) return NULL;
  pml4 = as->pml4_virt;

  if (!(pml4[pml4_idx] & VMM_PAGE_PRESENT)) {
    pdpt = vp_alloc_zero_table();
    if (!pdpt) return NULL;
    pml4[pml4_idx] = ((uint64_t)(uintptr_t)pdpt & VMM_PTE_PHYS_MASK) | tflags;
  } else {
    if (mark_user_parents) {
      pml4[pml4_idx] = (pml4[pml4_idx] & ~VMM_PAGE_NX) | VMM_PAGE_USER;
    }
    pdpt = (uint64_t *)(uintptr_t)(pml4[pml4_idx] & VMM_PTE_PHYS_MASK);
  }

  if (!(pdpt[pdpt_idx] & VMM_PAGE_PRESENT)) {
    pd = vp_alloc_zero_table();
    if (!pd) return NULL;
    pdpt[pdpt_idx] = ((uint64_t)(uintptr_t)pd & VMM_PTE_PHYS_MASK) | tflags;
  } else {
    if (pdpt[pdpt_idx] & VMM_PAGE_HUGE) {
      if (vp_split_huge_slot(&pdpt[pdpt_idx], 3) != 0) return NULL;
    } else if (mark_user_parents) {
      pdpt[pdpt_idx] = (pdpt[pdpt_idx] & ~VMM_PAGE_NX) | VMM_PAGE_USER;
    }
    pd = (uint64_t *)(uintptr_t)(pdpt[pdpt_idx] & VMM_PTE_PHYS_MASK);
  }

  if (!(pd[pd_idx] & VMM_PAGE_PRESENT)) {
    uint64_t *pt = vp_alloc_zero_table();
    if (!pt) return NULL;
    pd[pd_idx] = ((uint64_t)(uintptr_t)pt & VMM_PTE_PHYS_MASK) | tflags;
    return pt;
  }
  if (pd[pd_idx] & VMM_PAGE_HUGE) {
    if (vp_split_huge_slot(&pd[pd_idx], 2) != 0) return NULL;
  } else if (mark_user_parents) {
    pd[pd_idx] = (pd[pd_idx] & ~VMM_PAGE_NX) | VMM_PAGE_USER;
  }
  return (uint64_t *)(uintptr_t)(pd[pd_idx] & VMM_PTE_PHYS_MASK);
}

static uint64_t *vp_walk_user_leaf(const struct vmm_address_space *as,
                                   uint64_t virt) {
  const uint64_t *pml4;
  const uint64_t *pdpt;
  const uint64_t *pd;
  uint64_t *pt;
  uint32_t i4 = (uint32_t)((virt >> 39) & 0x1FFu);
  uint32_t i3 = (uint32_t)((virt >> 30) & 0x1FFu);
  uint32_t i2 = (uint32_t)((virt >> 21) & 0x1FFu);
  uint32_t i1 = (uint32_t)((virt >> 12) & 0x1FFu);

  if (!as || !as->pml4_virt) return NULL;
  pml4 = as->pml4_virt;
  if (!(pml4[i4] & VMM_PAGE_PRESENT) || !(pml4[i4] & VMM_PAGE_USER)) return NULL;
  pdpt = (const uint64_t *)(uintptr_t)(pml4[i4] & VMM_PTE_PHYS_MASK);
  if (!(pdpt[i3] & VMM_PAGE_PRESENT) || (pdpt[i3] & VMM_PAGE_HUGE) ||
      !(pdpt[i3] & VMM_PAGE_USER)) {
    return NULL;
  }
  pd = (const uint64_t *)(uintptr_t)(pdpt[i3] & VMM_PTE_PHYS_MASK);
  if (!(pd[i2] & VMM_PAGE_PRESENT) || (pd[i2] & VMM_PAGE_HUGE) ||
      !(pd[i2] & VMM_PAGE_USER)) {
    return NULL;
  }
  pt = (uint64_t *)(uintptr_t)(pd[i2] & VMM_PTE_PHYS_MASK);
  if (!(pt[i1] & VMM_PAGE_PRESENT)) return NULL;
  if (!(pt[i1] & (VMM_PAGE_USER | VMM_REGION_PROT_NONE))) return NULL;
  return &pt[i1];
}

int vmm_has_writable_alias(const struct vmm_address_space *as, uint64_t phys,
                           uint64_t exclude_va) {
  int i4, i3, i2, i1;
  uint64_t target = phys & VMM_PTE_PHYS_MASK;
  uint64_t excl_page = exclude_va & ~0xFFFULL;
  if (!as || !as->pml4_virt || target == 0ULL) return 0;

  for (i4 = 0; i4 < 256; ++i4) {
    uint64_t e4 = as->pml4_virt[i4];
    const uint64_t *pdpt;
    if (!(e4 & VMM_PAGE_PRESENT) || !(e4 & VMM_PAGE_USER)) continue;
    pdpt = (const uint64_t *)(uintptr_t)(e4 & VMM_PTE_PHYS_MASK);
    for (i3 = 0; i3 < 512; ++i3) {
      uint64_t e3 = pdpt[i3];
      const uint64_t *pd;
      if (!(e3 & VMM_PAGE_PRESENT) || (e3 & VMM_PAGE_HUGE) ||
          !(e3 & VMM_PAGE_USER)) {
        continue;
      }
      pd = (const uint64_t *)(uintptr_t)(e3 & VMM_PTE_PHYS_MASK);
      for (i2 = 0; i2 < 512; ++i2) {
        uint64_t e2 = pd[i2];
        const uint64_t *pt;
        if (!(e2 & VMM_PAGE_PRESENT) || (e2 & VMM_PAGE_HUGE) ||
            !(e2 & VMM_PAGE_USER)) {
          continue;
        }
        pt = (const uint64_t *)(uintptr_t)(e2 & VMM_PTE_PHYS_MASK);
        for (i1 = 0; i1 < 512; ++i1) {
          uint64_t pte = pt[i1];
          uint64_t va;
          if (!(pte & VMM_PAGE_PRESENT) || !(pte & VMM_PAGE_USER) ||
              !(pte & VMM_PAGE_WRITE)) {
            continue;
          }
          if ((pte & VMM_PTE_PHYS_MASK) != target) continue;
          va = ((uint64_t)i4 << 39) | ((uint64_t)i3 << 30) |
               ((uint64_t)i2 << 21) | ((uint64_t)i1 << 12);
          if (va != excl_page) return 1;
        }
      }
    }
  }
  return 0;
}

int vmm_protect_range(struct vmm_address_space *as, uint64_t start,
                      size_t page_count, uint32_t prot,
                      int allow_exec_transition) {
  int rc;
  uint64_t end;
  uint64_t new_flags;
  uint64_t prev_cr3;
  size_t p;

  if (!as || page_count == 0u) return CAPY_ERR_INVAL;
  if (page_count > (size_t)-1 / (size_t)VMM_PAGE_SIZE ||
      page_count > UINT64_MAX / (uint64_t)VMM_PAGE_SIZE) {
    return CAPY_ERR_INVAL;
  }
  rc = vmm_prot_validate_wx(prot);
  if (rc != 0) return rc;
  rc = vmm_range_validate_user(start, page_count * (size_t)VMM_PAGE_SIZE, &end,
                               NULL);
  if (rc != 0) return rc;
  if (!vmm_low_range_allowed_user(start, end)) return CAPY_ERR_ACCESS;
  if ((prot & VMM_PROT_EXEC) && !allow_exec_transition) return CAPY_ERR_ACCESS;

  new_flags = vmm_prot_to_flags(prot);
  prev_cr3 = vmm_enter_kernel_tables();

  /* Pass 1: validate every resident page (no writes until all checks pass). */
  for (p = 0u; p < page_count; ++p) {
    uint64_t va = start + (uint64_t)p * (uint64_t)VMM_PAGE_SIZE;
    uint64_t *leaf = vp_walk_user_leaf(as, va);
    if (!leaf) continue;
    if (prot & VMM_PROT_EXEC) {
      if (vmm_has_writable_alias(as, *leaf & VMM_PTE_PHYS_MASK, va)) {
        vmm_leave_kernel_tables(prev_cr3);
        return CAPY_ERR_ACCESS;
      }
    }
  }

  /* Update demand-paged regions atomically before rewriting resident PTEs. */
  rc = vmm_regions_apply_flags(as, start, page_count, new_flags);
  if (rc != 0) {
    vmm_leave_kernel_tables(prev_cr3);
    return rc;
  }

  /* Pass 2: rewrite resident PTEs while preserving CoW share semantics. */
  for (p = 0u; p < page_count; ++p) {
    uint64_t va = start + (uint64_t)p * (uint64_t)VMM_PAGE_SIZE;
    uint64_t *leaf = vp_walk_user_leaf(as, va);
    uint64_t pte;
    uint64_t phys;
    uint64_t next;
    if (!leaf) continue;
    pte = *leaf;
    phys = pte & VMM_PTE_PHYS_MASK;
    next = phys | VMM_PAGE_PRESENT | new_flags;
    if ((pte & VMM_PAGE_COW) && (prot & VMM_PROT_WRITE)) {
      /* Preserve CoW read-only trap until the fault handler splits/reuses. */
      next = (next & ~VMM_PAGE_WRITE) | VMM_PAGE_COW;
    } else if ((pte & VMM_PAGE_COW) && (prot == VMM_PROT_NONE)) {
      next |= VMM_PAGE_COW;
    } else if ((pte & VMM_PAGE_COW) && (prot & VMM_PROT_EXEC)) {
      /* Never retain VMM_PAGE_COW on executable pages: a future write fault
       * would flip WRITE back on while NX==0, producing RWX. */
      next &= ~VMM_PAGE_COW;
    }
    __atomic_store_n(leaf, next, __ATOMIC_RELEASE);
#if defined(__x86_64__) && !defined(UNIT_TEST)
    invlpg(va);
#endif
  }

  vmm_leave_kernel_tables(prev_cr3);
#if defined(__x86_64__) && !defined(UNIT_TEST)
  smp_tlb_shootdown(as->pml4_phys, start, page_count);
#endif
  return 0;
}

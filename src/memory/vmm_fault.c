/* vmm_fault.c — demand-paging and copy-on-write fault servicing.
 *
 * Extracted verbatim from vmm.c on 2026-09-21 to keep that file under the
 * source-layout size budget. Shares VMM_PTE_PHYS_MASK, invlpg() and the
 * global counters through src/memory/internal/vmm_internal.h; no logic
 * changed. Entry point: vmm_handle_page_fault() (declared in memory/vmm.h).
 */
#include "memory/vmm.h"
#include "memory/vmm_cow.h"
#include "memory/vmm_protect.h"
#include "memory/pmm.h"
#include "memory/internal/vmm_internal.h"
#include "kernel/process.h"
#include "kernel/container.h"
#include <stddef.h>
#include <stdint.h>

/* Phase 7b: real demand-paging handler.
 *
 * Called by `x64_exception_dispatch` when `arch_fault_classify`
 * returns ARCH_FAULT_RECOVERABLE (vec=14, user CPL, error code with
 * P=0 / RSVD=0 / PK=0). The dispatcher already discarded faults that
 * the classifier flagged as KILL_PROCESS or KERNEL_PANIC; this body
 * therefore only needs to attempt service.
 *
 * Service flow:
 *   1. Look up the current process's address space. The page fault
 *      entry path knows cr2 and the error code but not who owns the
 *      AS, so we walk through `process_current()`.
 *   2. Search the AS's anonymous-region registry for a region
 *      containing `fault_addr`. No region match -> -1 (the dispatcher
 *      then escalates to KILL_PROCESS).
 *   3. Allocate a fresh physical page from the PMM. Zero-fill it so
 *      the user observes the standard "new memory is zeroed"
 *      contract (POSIX, Linux, ...).
 *   4. Install a PTE for the page-aligned virtual page covering
 *      `fault_addr`, using the region's flags. `vmm_map_page` bumps
 *      the per-AS RSS counter.
 *   5. Return 0; the dispatcher resumes user-mode execution.
 *
 * Error paths (any failure) return -1 and the dispatcher escalates
 * through the kill path. The PMM allocation can fail under heavy
 * pressure; we deliberately do NOT free the partial work here
 * because we never installed a PTE if the alloc failed. If the
 * mapping itself fails (e.g. out of page-table memory) we free the
 * just-allocated frame to avoid leaking it. */
/* Walk an AS's page tables down to the leaf 4 KiB PTE that maps
 * `virt`. Returns the address of the slot inside the leaf PT or NULL
 * if any intermediate level is not present. Used by phase 7c CoW
 * service to read/write the faulting PTE in place. */
static uint64_t *vmm_walk_to_leaf(struct vmm_address_space *as,
                                  uint64_t virt) {
  if (!as) return NULL;
  uint64_t *pml4 = as->pml4_virt;
  uint32_t pml4_idx = (virt >> 39) & 0x1FF;
  uint32_t pdpt_idx = (virt >> 30) & 0x1FF;
  uint32_t pd_idx   = (virt >> 21) & 0x1FF;
  uint32_t pt_idx   = (virt >> 12) & 0x1FF;

  if (!(pml4[pml4_idx] & VMM_PAGE_PRESENT)) return NULL;
  uint64_t *pdpt = (uint64_t *)(uintptr_t)(pml4[pml4_idx] & VMM_PTE_PHYS_MASK);
  if (!(pdpt[pdpt_idx] & VMM_PAGE_PRESENT) || (pdpt[pdpt_idx] & VMM_PAGE_HUGE)) return NULL;
  uint64_t *pd = (uint64_t *)(uintptr_t)(pdpt[pdpt_idx] & VMM_PTE_PHYS_MASK);
  if (!(pd[pd_idx] & VMM_PAGE_PRESENT)) return NULL;
  if (pd[pd_idx] & VMM_PAGE_HUGE) return NULL; /* phase 7c: skip 2 MiB */
  uint64_t *pt = (uint64_t *)(uintptr_t)(pd[pd_idx] & VMM_PTE_PHYS_MASK);
  return &pt[pt_idx];
}

/* Phase 7c: copy-on-write fault servicing.
 *
 * Returns 0 on success (PTE rewritten, ready to retry the user
 * instruction), -1 if the fault is not a CoW share and should be
 * escalated to KILL_PROCESS by the dispatcher.
 *
 * The decision matrix (vmm_cow_decide) lives in src/memory/vmm_cow.c
 * so the host tests can lock its truth table; this function is the
 * thin x86_64 glue that does the actual frame allocation, byte
 * copy, PTE rewrite and TLB invalidation. */
static int vmm_handle_cow_fault(struct vmm_address_space *as,
                                uint64_t fault_addr) {
  uint64_t *pte_slot = vmm_walk_to_leaf(as, fault_addr);
  if (!pte_slot) return -1;

  uint64_t pte = *pte_slot;
  if (!(pte & VMM_PAGE_PRESENT) || !(pte & VMM_PAGE_USER) ||
      (pte & VMM_REGION_PROT_NONE)) {
    return -1;
  }

  uint64_t old_phys = pte & VMM_PTE_PHYS_MASK;

  const uint16_t owners = pmm_frame_refcount_get(old_phys);
  struct vmm_cow_decision d = vmm_cow_decide(pte, owners ? owners - 1u : 0u);
  if (d.action == VMM_COW_NOT_COW) return -1;

  if (d.action == VMM_COW_REUSE) {
    /* The last owner can make the original mapping writable again. */
    *pte_slot = (pte | d.new_set) & ~d.new_clr;
    invlpg(fault_addr);
    vmm_global_stats.cow_faults++;
    return 0;
  }

  /* VMM_COW_COPY: still shared. Allocate a fresh frame, copy 4 KiB,
   * point the PTE at the new frame with WRITE set / COW cleared.
   * The new frame starts with refcount=0 (single-AS owner) which
   * matches the contract used by single-AS user mappings. */
  struct process *proc = process_current();
  uint32_t cid = proc ? proc->container_id : 0u;
  if (cid != 0u && container_check_ram_alloc(cid, 1u) != 0) {
    (void)container_handle_oom_fault(cid);
    return -1;
  }
  uint64_t new_phys = cid != 0u
      ? pmm_alloc_page_for_tier((uint32_t)container_get_tier(cid))
      : pmm_alloc_page();
  if (!new_phys) {
    if (cid != 0u) (void)container_handle_oom_fault(cid);
    return -1;
  }

  /* Identity-mapped low-memory copy. Same pattern used by demand
   * paging zero-fill above. */
  const uint8_t *src_bytes = (const uint8_t *)(uintptr_t)old_phys;
  uint8_t *dst_bytes = (uint8_t *)(uintptr_t)new_phys;
  for (size_t i = 0; i < VMM_PAGE_SIZE; ++i) dst_bytes[i] = src_bytes[i];

  uint64_t new_pte =
      ((pte & ~VMM_PTE_PHYS_MASK) | new_phys | d.new_set) & ~d.new_clr;
  *pte_slot = new_pte;
  (void)pmm_frame_refcount_dec(old_phys);
  invlpg(fault_addr);
  vmm_global_stats.cow_faults++;
  return 0;
}

int vmm_handle_page_fault(uint64_t fault_addr, uint64_t error_code) {
  vmm_global_stats.page_faults++;

  struct vmm_address_space *as = vmm_current_address_space();
  if (!as) return -1;

  uint64_t prev_cr3 = vmm_enter_kernel_tables();
  int rc = -1;

  /* M4 phase 7c: present-page write fault is the CoW arm. Dispatch
   * to the CoW handler before falling into the demand-paging path,
   * which only services not-present (P=0) faults. */
  if (error_code & 0x1u /* P=1 */) {
    if (error_code & 0x2u /* W=1 */) {
      rc = vmm_handle_cow_fault(as, fault_addr);
    }
    goto out;
  }

  /* P=0 path: demand paging via anonymous-region registry. */
  struct vmm_anon_region *region = vmm_anon_region_find(as, fault_addr);
  if (!region || (region->flags & VMM_REGION_PROT_NONE)) goto out;

  struct process *proc = process_current();
  uint32_t cid = proc ? proc->container_id : 0u;
  if (cid != 0u && container_check_ram_alloc(cid, 1u) != 0) {
    (void)container_handle_oom_fault(cid);
    goto out;
  }
  uint64_t phys = cid != 0u
      ? pmm_alloc_page_for_tier((uint32_t)container_get_tier(cid))
      : pmm_alloc_page();
  if (!phys) {
    if (cid != 0u) (void)container_handle_oom_fault(cid);
    goto out;
  }

  /* Zero-fill via the kernel's identity-mapped (or low-memory direct)
   * view of physical RAM. The same pattern is used by
   * `vmm_create_address_space` to scrub fresh PML4 pages. */
  uint8_t *page_virt = (uint8_t *)(uintptr_t)phys;
  for (size_t i = 0; i < VMM_PAGE_SIZE; i++) page_virt[i] = 0;

  uint64_t page_aligned_virt = fault_addr & ~((uint64_t)VMM_PAGE_SIZE - 1);
  if (vmm_map_page(as, page_aligned_virt, phys, region->flags) != 0) {
    pmm_free_page(phys);
    goto out;
  }
  if (proc) container_sync_rss_for_process(proc);
  rc = 0;

out:
  vmm_leave_kernel_tables(prev_cr3);
  if (rc == 0) invlpg(fault_addr);
  return rc;
}

/* A kernel store cannot use the Ring-3 fault recovery path. Prepare the
 * entire destination before a backend consumes any bytes. Only materialize
 * registered anonymous pages or split existing user CoW mappings. */
int vmm_prepare_user_write(uint64_t start, size_t bytes) {
  if (!bytes) return 1;
  struct vmm_address_space *as = vmm_current_address_space();
  if (!as || !as->pml4_virt || start < VMM_USER_BASE || start >= VMM_USER_TOP ||
      bytes > VMM_USER_TOP - start) return 0;
  if (vmm_user_range_accessible(as, start, bytes, 1)) return 1;
  const uint64_t end = start + bytes;
  for (uint64_t pos = start; pos < end;
       pos = (pos & ~(uint64_t)(VMM_PAGE_SIZE - 1)) + VMM_PAGE_SIZE) {
    if (vmm_user_range_accessible(as, pos, 1, 1)) continue;
    if (vmm_user_range_accessible(as, pos, 1, 0)) {
      if (vmm_handle_page_fault(pos, 3u) != 0) return 0;
    } else {
      struct vmm_anon_region *region = vmm_anon_region_find(as, pos);
      const uint64_t required = VMM_PAGE_WRITE | VMM_PAGE_USER;
      if (!region || (region->flags & required) != required) return 0;
      uint64_t previous = vmm_enter_kernel_tables();
      uint64_t *leaf = vmm_walk_to_leaf(as, pos);
      int present = leaf && (*leaf & VMM_PAGE_PRESENT);
      vmm_leave_kernel_tables(previous);
      if (present || vmm_handle_page_fault(pos, 2u) != 0) return 0;
    }
  }
  return vmm_user_range_accessible(as, start, bytes, 1);
}

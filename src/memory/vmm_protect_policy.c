/* Pure W^X, range validation, and atomic anon-region flag update helpers
 * for P02 (Etapa 16B). Host-testable with zero arch inline asm. */
#include "memory/vmm_protect.h"

#include "kernel/syscall_native_abi.h"
#include "memory/kmem.h"

#include <stddef.h>
#include <stdint.h>

static int vp_ranges_overlap(uint64_t a0, uint64_t a1, uint64_t b0, uint64_t b1) {
  return a0 < b1 && b0 < a1;
}

int vmm_prot_validate_wx(uint32_t prot) {
  if ((prot & ~VMM_PROT_MASK) != 0u) return CAPY_ERR_FLAGS;
  if ((prot & (VMM_PROT_WRITE | VMM_PROT_EXEC)) ==
      (VMM_PROT_WRITE | VMM_PROT_EXEC)) {
    return CAPY_ERR_ACCESS;
  }
  return 0;
}

uint64_t vmm_prot_to_flags(uint32_t prot) {
  if (prot == VMM_PROT_NONE) {
    return VMM_PAGE_NX | VMM_REGION_PROT_NONE;
  }
  if (prot & VMM_PROT_EXEC) {
    return VMM_PAGE_USER;
  }
  if (prot & VMM_PROT_WRITE) {
    return VMM_PAGE_USER | VMM_PAGE_WRITE | VMM_PAGE_NX;
  }
  return VMM_PAGE_USER | VMM_PAGE_NX;
}

int vmm_range_validate_user(uint64_t start, size_t len, uint64_t *out_end,
                            size_t *out_pages) {
  size_t pages;
  uint64_t span;
  uint64_t end;
  if (len == 0u) return CAPY_ERR_INVAL;
  if ((start & (uint64_t)(VMM_PAGE_SIZE - 1u)) != 0u) return CAPY_ERR_INVAL;
  if (start < VMM_USER_BASE || start >= VMM_USER_TOP) return CAPY_ERR_FAULT;
  if (len > (size_t)(VMM_USER_TOP - start)) return CAPY_ERR_FAULT;
  pages = (len + (size_t)VMM_PAGE_SIZE - 1u) / (size_t)VMM_PAGE_SIZE;
  if (pages == 0u) return CAPY_ERR_INVAL;
  span = (uint64_t)pages * (uint64_t)VMM_PAGE_SIZE;
  if (span / (uint64_t)VMM_PAGE_SIZE != (uint64_t)pages) return CAPY_ERR_INVAL;
  if (span > VMM_USER_TOP - start) return CAPY_ERR_FAULT;
  end = start + span;
  if (out_end) *out_end = end;
  if (out_pages) *out_pages = pages;
  return 0;
}

int vmm_low_range_allowed_user(uint64_t start, uint64_t end) {
  if (end <= start) return 0;
  /* Block any overlap with [VMM_LOW_KERNEL_CLONE_BASE, VMM_USER_MMAP_BASE),
   * covering the kernel image linked at 256 MiB and identity-mapped RAM/MMIO. */
  if (start < VMM_USER_MMAP_BASE && end > VMM_LOW_KERNEL_CLONE_BASE) return 0;
  return 1;
}

/* Pre-allocate any split descriptors before mutating a single region so OOM
 * leaves the entire anon-region list untouched. */
int vmm_regions_apply_flags(struct vmm_address_space *as, uint64_t start,
                            size_t page_count, uint64_t new_flags) {
  uint64_t end;
  size_t need_nodes = 0u;
  struct vmm_anon_region *r;
  struct vmm_anon_region *spare_head = NULL;
  size_t i;

  if (!as || page_count == 0u) return CAPY_ERR_INVAL;
  if ((start & (uint64_t)(VMM_PAGE_SIZE - 1u)) != 0u) return CAPY_ERR_INVAL;
  if (page_count > (UINT64_MAX - start) / (uint64_t)VMM_PAGE_SIZE) {
    return CAPY_ERR_INVAL;
  }
  end = start + (uint64_t)page_count * (uint64_t)VMM_PAGE_SIZE;
  if (end <= start) return CAPY_ERR_INVAL;

  for (r = as->anon_regions; r; r = r->next) {
    if (!vp_ranges_overlap(start, end, r->start, r->end)) continue;
    if (start > r->start && end < r->end) need_nodes += 2u;
    else if (start > r->start || end < r->end) need_nodes += 1u;
  }

  for (i = 0u; i < need_nodes; ++i) {
    struct vmm_anon_region *node =
        (struct vmm_anon_region *)kmalloc(sizeof(*node));
    if (!node) {
      while (spare_head) {
        struct vmm_anon_region *nx = spare_head->next;
        kfree(spare_head);
        spare_head = nx;
      }
      return CAPY_ERR_NOMEM;
    }
    node->next = spare_head;
    spare_head = node;
  }

  for (r = as->anon_regions; r; r = r->next) {
    if (!vp_ranges_overlap(start, end, r->start, r->end)) continue;
    if (start <= r->start && end >= r->end) {
      r->flags = new_flags;
    } else if (start <= r->start) {
      struct vmm_anon_region *tail = spare_head;
      spare_head = tail->next;
      tail->start = end;
      tail->end = r->end;
      tail->flags = r->flags;
      tail->next = r->next;
      r->end = end;
      r->flags = new_flags;
      r->next = tail;
      r = tail;
    } else if (end >= r->end) {
      struct vmm_anon_region *hi = spare_head;
      spare_head = hi->next;
      hi->start = start;
      hi->end = r->end;
      hi->flags = new_flags;
      hi->next = r->next;
      r->end = start;
      r->next = hi;
      r = hi;
    } else {
      struct vmm_anon_region *mid = spare_head;
      struct vmm_anon_region *tail;
      spare_head = mid->next;
      tail = spare_head;
      spare_head = tail->next;
      tail->start = end;
      tail->end = r->end;
      tail->flags = r->flags;
      tail->next = r->next;
      mid->start = start;
      mid->end = end;
      mid->flags = new_flags;
      mid->next = tail;
      r->end = start;
      r->next = mid;
      r = tail;
    }
  }
  return 0;
}

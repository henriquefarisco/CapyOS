#ifndef MEMORY_VMM_PROTECT_H
#define MEMORY_VMM_PROTECT_H

#include <stddef.h>
#include <stdint.h>

#include "memory/vmm.h"

#define VMM_PROT_NONE  0x0u
#define VMM_PROT_READ  0x1u
#define VMM_PROT_WRITE 0x2u
#define VMM_PROT_EXEC  0x4u
#define VMM_PROT_MASK  0x7u

/* Software-only AVL bit 10 marking a user-owned PROT_NONE page/region.
 * Present stays set with U/S cleared on materialized PTEs so ring-3 access
 * faults while teardown/CoW walkers still recognize ownership (distinct from
 * firmware/kernel identity leaves, where bit 10 is always 0). */
#define VMM_REGION_PROT_NONE (1ULL << 10)

/* Pure policy helpers (host-testable, no arch/inline asm dependencies). */
int vmm_prot_validate_wx(uint32_t prot);
uint64_t vmm_prot_to_flags(uint32_t prot);
int vmm_range_validate_user(uint64_t start, size_t len, uint64_t *out_end,
                            size_t *out_pages);
int vmm_low_range_allowed_user(uint64_t start, uint64_t end);
int vmm_regions_apply_flags(struct vmm_address_space *as, uint64_t start,
                            size_t page_count, uint64_t new_flags);

/* Kernel page-table helpers implemented in src/memory/vmm_protect.c. */
uint64_t *vmm_ensure_user_pt(struct vmm_address_space *as, uint64_t virt,
                             int mark_user_parents);
int vmm_has_writable_alias(const struct vmm_address_space *as, uint64_t phys,
                           uint64_t exclude_va);
int vmm_protect_range(struct vmm_address_space *as, uint64_t start,
                      size_t page_count, uint32_t prot,
                      int allow_exec_transition);

#endif /* MEMORY_VMM_PROTECT_H */

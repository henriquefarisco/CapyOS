#ifndef MEMORY_VMM_H
#define MEMORY_VMM_H

#include <stdint.h>
#include <stddef.h>

#define VMM_PAGE_SIZE 4096
#define VMM_PAGE_PRESENT  (1ULL << 0)
#define VMM_PAGE_WRITE    (1ULL << 1)
#define VMM_PAGE_USER     (1ULL << 2)
#define VMM_PAGE_PWT      (1ULL << 3)
#define VMM_PAGE_PCD      (1ULL << 4)
#define VMM_PAGE_ACCESSED (1ULL << 5)
#define VMM_PAGE_DIRTY    (1ULL << 6)
#define VMM_PAGE_HUGE     (1ULL << 7)
#define VMM_PAGE_GLOBAL   (1ULL << 8)
/* M4 phase 7c: software-only "copy-on-write" marker.
 *
 * Bits 9, 10, 11 are AVL (available) bits in x86_64 4 KiB PTEs - the
 * CPU ignores them, so they are free for OS bookkeeping. We use bit
 * 9 to remember that a present-but-RO PTE is a CoW share rather
 * than an explicitly read-only mapping (text segment, etc.). The
 * page-fault handler reads this bit to decide between "it's a
 * legitimate write to a CoW share" (allocate copy or flip RW back)
 * and "it's a write to a real RO page" (kill the process). */
#define VMM_PAGE_COW      (1ULL << 9)
#define VMM_PAGE_NX       (1ULL << 63)

#define VMM_KERNEL_BASE    0xFFFF800000000000ULL
#define VMM_USER_BASE             0x0000000000400000ULL
#define VMM_LOW_KERNEL_CLONE_BASE 0x0000000010000000ULL
#define VMM_USER_MMAP_BASE        0x0000200000000000ULL
#define VMM_USER_TOP       0x00007FFFFFFFF000ULL
#define VMM_USER_STACK     0x00007FFFFFF00000ULL

/* Phase 7b: anonymous (zero-fill on demand) region descriptor.
 *
 * An anonymous region is a half-open virtual address interval
 * `[start, end)` that is NOT eagerly mapped. When the user (or a
 * future kernel-side mmap consumer) faults on a page inside the
 * interval, `vmm_handle_page_fault` allocates a fresh physical page,
 * zero-fills it, and installs a PTE with `flags`. The page becomes
 * part of the address space's RSS.
 *
 * Regions are page-aligned by contract (the public registration API
 * rounds outwards) and do not overlap each other. The list is
 * singly-linked through `next`; insertion order is implementation
 * detail and tests must not depend on it. */
struct vmm_anon_region {
  uint64_t start;       /* page-aligned, inclusive       */
  uint64_t end;         /* page-aligned, exclusive       */
  uint64_t flags;       /* VMM_PAGE_USER, _WRITE, _NX... */
  struct vmm_anon_region *next;
};

struct vmm_address_space {
  uint64_t pml4_phys;
  uint64_t *pml4_virt;
  uint32_t refcount;
  /* Phase 7b: per-AS resident-set counter. Incremented when a user
   * page is mapped via vmm_map_page() / demand-paged via
   * vmm_handle_page_fault(); decremented when a user page is
   * unmapped via vmm_unmap_page(). Read by `vmm_address_space_rss`
   * which feeds `process_stats.rss_pages` for observability. */
  uint64_t rss_pages;
  /* Phase 7b: head of the demand-paging anonymous region list. NULL
   * for an address space with no registered regions (the default).
   * Owned by the AS; freed by `vmm_destroy_address_space`. */
  struct vmm_anon_region *anon_regions;
};

struct vmm_mapping {
  uint64_t virt_start;
  uint64_t phys_start;
  size_t page_count;
  uint64_t flags;
  struct vmm_mapping *next;
};

struct vmm_stats {
  uint64_t kernel_mapped_pages;
  uint64_t user_mapped_pages;
  uint64_t page_faults;
  uint64_t cow_faults;
};

void vmm_init(void);
struct vmm_address_space *vmm_create_address_space(void);
/* M4 phase 7c: copy-on-write clone.
 *
 * Builds a new address space whose user mappings (lower half of the
 * PML4, indices 0..255) shadow `src` page-by-page. The kernel half
 * (indices 256..511) is shared as before.
 *
 * For every present user PTE in `src`:
 *   - The destination AS gets an identical PTE pointing at the same
 *     physical frame.
 *   - If the PTE was writable AND its underlying frame can be CoW'd,
 *     BOTH the source and destination PTE have VMM_PAGE_WRITE
 *     cleared and VMM_PAGE_COW set, and the frame's refcount is
 *     bumped by one (src already counted as one sharer; dst becomes
 *     the second). The next write from either side faults, and
 *     `vmm_handle_page_fault` resolves it via `vmm_cow_decide`.
 *   - Already read-only mappings (text segment, mprotect-RO, etc.)
 *     are duplicated as-is with a refcount bump but no flag flip.
 *
 * Returns NULL on allocation failure. The returned AS has refcount=1
 * exactly like `vmm_create_address_space`. */
struct vmm_address_space *vmm_clone_address_space(
    const struct vmm_address_space *src);
void vmm_destroy_address_space(struct vmm_address_space *as);
/* Returns non-zero when `as` is the page-table root currently loaded in CR3.
 * Destruction of an active address space is forbidden: callers must first
 * schedule/switch to another AS and retry.  This is also used by the process
 * reaper to defer a zombie rather than free live page tables. */
int vmm_address_space_is_active(const struct vmm_address_space *as);
struct vmm_address_space *vmm_kernel_address_space(void);
void vmm_switch_address_space(struct vmm_address_space *as);

/* alpha.311: run a kernel operation on the kernel's OWN page tables regardless
 * of which address space is active, then restore. Used by elf_load so its
 * identity-map segment writes ((void*)phys) always target the kernel's RW
 * tables. `vmm_enter_kernel_tables` returns the previous CR3; pass it back to
 * `vmm_leave_kernel_tables`. `vmm_kernel_pml4_phys` returns the kernel PML4
 * physical address (for diagnostics). No-ops under UNIT_TEST / non-x86. */
uint64_t vmm_enter_kernel_tables(void);
void vmm_leave_kernel_tables(uint64_t prev_cr3);
uint64_t vmm_kernel_pml4_phys(void);
int vmm_map_page(struct vmm_address_space *as, uint64_t virt, uint64_t phys,
                 uint64_t flags);
int vmm_unmap_page(struct vmm_address_space *as, uint64_t virt);
int vmm_map_range(struct vmm_address_space *as, uint64_t virt, uint64_t phys,
                  size_t count, uint64_t flags);
int vmm_unmap_range(struct vmm_address_space *as, uint64_t virt, size_t count);
/* Task-context, permanent supervisor UC/NX device mapping. NULL on invalid
 * range, unavailable window or allocation failure. Never maps user memory. */
void *vmm_map_device(uint64_t physical, size_t bytes);
uint64_t vmm_virt_to_phys(struct vmm_address_space *as, uint64_t virt);
/* Checks present permissions without changing PTEs. Call from a
 * nonpreemptible context because the walk temporarily uses kernel CR3. */
int vmm_user_range_accessible(const struct vmm_address_space *as, uint64_t start,
                               size_t bytes, int writable);
/* Resolve private writable user pages before a syscall copies out. */
int vmm_prepare_user_write(uint64_t start, size_t bytes);
int vmm_handle_page_fault(uint64_t fault_addr, uint64_t error_code);
void vmm_stats_get(struct vmm_stats *out);

/* Query whether the kernel's identity mapping of physical frame `phys` is
 * PRESENT and WRITABLE. The kernel adopts the FIRMWARE's page tables at boot
 * (vmm_init: kernel_as.pml4 = read_cr3()), so identity-map permissions are the
 * firmware's. VMware's UEFI maps firmware-reserved low RAM (0x400000+)
 * READ-ONLY there. Those frames are NOT general-purpose RAM: an earlier fix
 * that force-flipped them writable let elf_load write into them, corrupting
 * firmware state and crashing the host VMM. So the firmware read-only mapping
 * is authoritative -- the PMM reserves (never hands out) any frame this
 * reports non-writable. Returns 1 if usable (present + writable), 0 otherwise.
 * Returns 1 (no-op) under UNIT_TEST / non-x86. */
int vmm_identity_is_writable(uint64_t phys);

/* Phase 7b: anonymous-region registry API.
 *
 * `vmm_register_anon_region(as, start, page_count, flags)` reserves a
 * page-aligned virtual range `[start, start + page_count*PAGE_SIZE)`
 * inside `as` for demand paging. `start` and `page_count` are NOT
 * rounded by the helper; the caller is responsible for alignment
 * (callers should typically pass `VMM_PAGE_SIZE`-aligned values).
 * Returns 0 on success, -1 if `as` is NULL, the range is empty,
 * the kmalloc fails, or the new range overlaps an existing region.
 *
 * `vmm_clear_anon_regions(as)` frees the entire region list. Called
 * from `vmm_destroy_address_space`; safe to call directly when an AS
 * needs to drop its demand-paging map without being destroyed (e.g.
 * before re-registering a different layout from `process_exec`).
 *
 * `vmm_address_space_rss(as)` returns the per-AS resident-set count
 * in 4 KiB pages. Returns 0 for a NULL `as`.
 *
 * `vmm_current_address_space()` returns the address space of
 * `process_current()` if any, else NULL. Used by
 * `vmm_handle_page_fault` to look up the faulting AS without taking
 * a parameter (the page-fault entry path has access to cr2 and the
 * error code only).
 *
 * `vmm_anon_region_find(as, virt)` returns a pointer to the region
 * containing `virt` (a byte address; not required to be page-aligned)
 * or NULL if no region matches. Exposed primarily for tests; the
 * fault handler uses it internally. The pointer becomes invalid the
 * moment `vmm_clear_anon_regions` runs on the same AS. */
int vmm_register_anon_region(struct vmm_address_space *as, uint64_t start,
                             size_t page_count, uint64_t flags);
int vmm_unregister_anon_region(struct vmm_address_space *as, uint64_t start,
                               size_t page_count);
int vmm_unmap_anon_pages(struct vmm_address_space *as, uint64_t start,
                         size_t page_count);
void vmm_clear_anon_regions(struct vmm_address_space *as);
uint64_t vmm_address_space_rss(const struct vmm_address_space *as);
struct vmm_address_space *vmm_current_address_space(void);
struct vmm_anon_region *vmm_anon_region_find(
    const struct vmm_address_space *as, uint64_t virt);

#endif /* MEMORY_VMM_H */

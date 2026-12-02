#include "memory/vmm.h"

#include <assert.h>
#include <stdio.h>

static _Alignas(VMM_PAGE_SIZE) uint64_t pages[4][512];

int main(void)
{
    const uint64_t present = VMM_PAGE_PRESENT | VMM_PAGE_USER;
    const uint64_t writable = present | VMM_PAGE_WRITE;
    const uint64_t base = VMM_USER_BASE;
    struct vmm_address_space as = {.pml4_virt = pages[0]};
    const size_t pd_slot = (base >> 21) & 0x1ff;
    const size_t pt_slot = (base >> 12) & 0x1ff;
    pages[0][(base >> 39) & 0x1ff] = (uintptr_t)pages[1] | writable;
    pages[1][(base >> 30) & 0x1ff] = (uintptr_t)pages[2] | writable;
    pages[2][pd_slot] = (uintptr_t)pages[3] | writable;
    pages[3][pt_slot] = UINT64_C(0x100000) | writable;
    pages[3][pt_slot + 1] = UINT64_C(0x101000) | present;

    assert(vmm_user_range_accessible(&as, base, VMM_PAGE_SIZE, 1));
    assert(vmm_user_range_accessible(&as, base + VMM_PAGE_SIZE - 1, 2, 0));
    assert(!vmm_user_range_accessible(&as, base + VMM_PAGE_SIZE - 1, 2, 1));
    assert(!vmm_user_range_accessible(&as, base, 2 * VMM_PAGE_SIZE + 1, 0));
    assert(!vmm_user_range_accessible(&as, VMM_KERNEL_BASE, 1, 0));
    assert(!vmm_user_range_accessible(&as, base - 1, 2, 0));
    assert(!vmm_user_range_accessible(&as, VMM_USER_TOP - 1, 2, 0));
    assert(!vmm_user_range_accessible(&as, base, SIZE_MAX, 0));
    pages[2][pd_slot] &= ~VMM_PAGE_USER;
    assert(!vmm_user_range_accessible(&as, base, 1, 0));
    pages[2][pd_slot] = UINT64_C(0x200000) | writable | VMM_PAGE_HUGE;
    assert(!vmm_user_range_accessible(&as, base, 1, 0));
    puts("[ok] worker IPC exposes only the requested present user page permissions");
    return 0;
}

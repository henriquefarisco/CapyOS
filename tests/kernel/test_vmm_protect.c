/* T02 (P02, Etapa 16B) — Real 4-level page-table + W^X + lazy huge-page
 * split + alias + CoW + PROT_NONE + OOM rollback tests (ASan/UBSan + LSan). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kernel/syscall_native_abi.h"
#include "memory/kmem.h"
#include "memory/pmm.h"
#include "memory/vmm.h"
#include "memory/vmm_protect.h"

#define MAX_FRAMES 64u
static void *g_frames_raw[MAX_FRAMES];
static void *g_frames[MAX_FRAMES];
static size_t g_frame_count;
static int g_pmm_fail_after = -1;
static int g_kmalloc_fail_after = -1;
static int g_kmalloc_calls;
static int g_pmm_calls;

uint64_t pmm_alloc_page(void) {
  void *raw = NULL;
  uintptr_t aligned;
  if (g_pmm_fail_after >= 0 && g_pmm_calls >= g_pmm_fail_after) return 0ULL;
  g_pmm_calls++;
  raw = malloc(8192u);
  if (!raw) return 0ULL;
  aligned = ((uintptr_t)raw + 4095u) & ~(uintptr_t)4095u;
  memset((void *)aligned, 0, 4096u);
  if (g_frame_count < MAX_FRAMES) {
    g_frames_raw[g_frame_count] = raw;
    g_frames[g_frame_count] = (void *)aligned;
    g_frame_count++;
  } else {
    free(raw);
    return 0ULL;
  }
  return (uint64_t)aligned;
}
void pmm_free_page(uint64_t addr) { (void)addr; }
void *kalloc(size_t sz) {
  if (g_kmalloc_fail_after >= 0 && g_kmalloc_calls >= g_kmalloc_fail_after) {
    return NULL;
  }
  g_kmalloc_calls++;
  return calloc(1u, sz);
}
void kfree(void *p) { free(p); }
uint64_t vmm_enter_kernel_tables(void) { return 0ULL; }
void vmm_leave_kernel_tables(uint64_t prev) { (void)prev; }

static void free_all_frames(void) {
  size_t i;
  for (i = 0u; i < g_frame_count; ++i) free(g_frames_raw[i]);
  g_frame_count = 0u;
}

static void free_regions(struct vmm_address_space *as) {
  struct vmm_anon_region *r = as->anon_regions;
  while (r) {
    struct vmm_anon_region *nx = r->next;
    free(r);
    r = nx;
  }
  as->anon_regions = NULL;
}

static uint64_t *get_leaf(struct vmm_address_space *as, uint64_t va) {
  uint64_t *t = as->pml4_virt;
  uint64_t e;
  e = t[(va >> 39) & 0x1FFu];
  if (!(e & VMM_PAGE_PRESENT)) return NULL;
  t = (uint64_t *)(uintptr_t)(e & 0x000FFFFFFFFFF000ULL);
  e = t[(va >> 30) & 0x1FFu];
  if (!(e & VMM_PAGE_PRESENT) || (e & VMM_PAGE_HUGE)) return NULL;
  t = (uint64_t *)(uintptr_t)(e & 0x000FFFFFFFFFF000ULL);
  e = t[(va >> 21) & 0x1FFu];
  if (!(e & VMM_PAGE_PRESENT) || (e & VMM_PAGE_HUGE)) return NULL;
  t = (uint64_t *)(uintptr_t)(e & 0x000FFFFFFFFFF000ULL);
  return &t[(va >> 12) & 0x1FFu];
}

static int check_policy(void) {
  int f = 0;
  uint64_t end = 0ULL;
  size_t pages = 0u;
  if (vmm_prot_validate_wx(VMM_PROT_WRITE | VMM_PROT_EXEC) != CAPY_ERR_ACCESS) f++;
  if (vmm_prot_validate_wx(0x8u) != CAPY_ERR_FLAGS) f++;
  if (vmm_prot_validate_wx(VMM_PROT_NONE) != 0) f++;
  if (vmm_prot_validate_wx(VMM_PROT_READ | VMM_PROT_WRITE) != 0) f++;
  if (vmm_prot_validate_wx(VMM_PROT_READ | VMM_PROT_EXEC) != 0) f++;
  if (vmm_range_validate_user(0x400001ULL, 4096u, &end, &pages) != CAPY_ERR_INVAL) f++;
  if (vmm_range_validate_user(0x400000ULL, 0u, &end, &pages) != CAPY_ERR_INVAL) f++;
  if (vmm_range_validate_user(0xFFFF800000000000ULL, 4096u, &end, &pages) != CAPY_ERR_FAULT) f++;
  /* Region crossing 64 MiB (0x04000000) is allowed below 256 MiB (0x10000000). */
  if (!vmm_low_range_allowed_user(0x03FFE000ULL, 0x04004000ULL)) f++;
  /* Region touching kernel base (0x10000000) is rejected. */
  if (vmm_low_range_allowed_user(0x0FFFF000ULL, 0x10001000ULL)) f++;
  if (vmm_low_range_allowed_user(0x10000000ULL, 0x10002000ULL)) f++;
  /* High mmap region (>= VMM_USER_MMAP_BASE) is allowed. */
  if (!vmm_low_range_allowed_user(VMM_USER_MMAP_BASE, VMM_USER_MMAP_BASE + 8192u)) f++;
  return f;
}

static int check_lazy_split_and_oom(void) {
  int f = 0;
  struct vmm_address_space as;
  uint64_t *pml4, *pdpt, *pd, *pt;
  uint64_t va = 0x04200000ULL; /* inside 2 MiB huge leaf above 64 MiB */
  memset(&as, 0, sizeof(as));
  g_pmm_fail_after = -1;
  g_pmm_calls = 0;
  pml4 = (uint64_t *)(uintptr_t)pmm_alloc_page();
  pdpt = (uint64_t *)(uintptr_t)pmm_alloc_page();
  pd = (uint64_t *)(uintptr_t)pmm_alloc_page();
  as.pml4_virt = pml4;
  as.pml4_phys = (uint64_t)(uintptr_t)pml4;
  pml4[0] = ((uint64_t)(uintptr_t)pdpt) | VMM_PAGE_PRESENT | VMM_PAGE_WRITE;
  pdpt[0] = ((uint64_t)(uintptr_t)pd) | VMM_PAGE_PRESENT | VMM_PAGE_WRITE;
  pd[va >> 21] = 0x04200000ULL | VMM_PAGE_PRESENT | VMM_PAGE_WRITE | VMM_PAGE_HUGE;

  /* Simulate OOM during lazy split: original huge entry must stay intact. */
  g_pmm_fail_after = g_pmm_calls;
  if (vmm_ensure_user_pt(&as, va, 1) != NULL) f++;
  if (!(pd[va >> 21] & VMM_PAGE_HUGE) || (pd[va >> 21] & VMM_PAGE_USER)) f++;

  /* Retry with memory available: splits into 4 KiB PT, siblings stay supervisor. */
  g_pmm_fail_after = -1;
  pt = vmm_ensure_user_pt(&as, va, 1);
  if (!pt) { free_all_frames(); return f + 1; }
  if ((pd[va >> 21] & VMM_PAGE_HUGE) || !(pd[va >> 21] & VMM_PAGE_USER)) f++;
  if (!(pml4[0] & VMM_PAGE_USER) || !(pdpt[0] & VMM_PAGE_USER)) f++;
  if ((pt[0] & VMM_PAGE_USER) || (pt[1] & VMM_PAGE_USER) || (pt[511] & VMM_PAGE_USER)) f++;
  if ((pt[0] & 0x000FFFFFFFFFF000ULL) != 0x04200000ULL) f++;
  if ((pt[1] & 0x000FFFFFFFFFF000ULL) != 0x04201000ULL) f++;
  free_all_frames();
  return f;
}

static int check_protect_wx_alias_cow_none(void) {
  int f = 0;
  struct vmm_address_space as;
  uint64_t phys_a, phys_b, va1 = 0x03FFF000ULL, va2 = 0x04000000ULL, va_alias = 0x04005000ULL;
  uint64_t *pt1, *pt2, *pta, *leaf;
  struct vmm_anon_region *reg;
  memset(&as, 0, sizeof(as));
  g_pmm_fail_after = -1;
  g_kmalloc_fail_after = -1;
  g_kmalloc_calls = 0;
  as.pml4_virt = (uint64_t *)(uintptr_t)pmm_alloc_page();
  as.pml4_phys = (uint64_t)(uintptr_t)as.pml4_virt;
  phys_a = pmm_alloc_page();
  phys_b = pmm_alloc_page();

  /* Cross 64 MiB boundary [0x03FFF000, 0x04001000) + sparse gap before alias. */
  pt1 = vmm_ensure_user_pt(&as, va1, 1);
  pt2 = vmm_ensure_user_pt(&as, va2, 1);
  pta = vmm_ensure_user_pt(&as, va_alias, 1);
  if (!pt1 || !pt2 || !pta) { free_all_frames(); return 1; }
  pt1[(va1 >> 12) & 0x1FFu] = phys_a | VMM_PAGE_PRESENT | VMM_PAGE_USER | VMM_PAGE_WRITE | VMM_PAGE_NX;
  pt2[(va2 >> 12) & 0x1FFu] = phys_b | VMM_PAGE_PRESENT | VMM_PAGE_USER | VMM_PAGE_COW | VMM_PAGE_NX;
  pta[(va_alias >> 12) & 0x1FFu] = phys_a | VMM_PAGE_PRESENT | VMM_PAGE_USER | VMM_PAGE_WRITE | VMM_PAGE_NX;

  /* 1. Writable alias blocks RW->RX transition (even when authorized). */
  if (vmm_protect_range(&as, va1, 2u, VMM_PROT_READ | VMM_PROT_EXEC, 1) != CAPY_ERR_ACCESS) f++;
  /* 2. Remove alias; unauthorized EXEC transition still denied. */
  pta[(va_alias >> 12) & 0x1FFu] = 0ULL;
  if (vmm_protect_range(&as, va1, 2u, VMM_PROT_READ | VMM_PROT_EXEC, 0) != CAPY_ERR_ACCESS) f++;
  /* 3. Authorized RW->RX succeeds, clears WRITE/NX/COW on both pages (incl. CoW va2). */
  if (vmm_protect_range(&as, va1, 2u, VMM_PROT_READ | VMM_PROT_EXEC, 1) != 0) f++;
  leaf = get_leaf(&as, va1);
  if (!leaf || (*leaf & VMM_PAGE_WRITE) || (*leaf & VMM_PAGE_NX) || !(*leaf & VMM_PAGE_USER)) f++;
  leaf = get_leaf(&as, va2);
  if (!leaf || (*leaf & VMM_PAGE_WRITE) || (*leaf & VMM_PAGE_NX) || (*leaf & VMM_PAGE_COW)) f++;
  /* 4. PROT_NONE clears USER, sets NX + VMM_REGION_PROT_NONE, keeps PRESENT + phys. */
  if (vmm_protect_range(&as, va1, 1u, VMM_PROT_NONE, 0) != 0) f++;
  leaf = get_leaf(&as, va1);
  if (!leaf || !(*leaf & VMM_PAGE_PRESENT) || (*leaf & VMM_PAGE_USER) ||
      !(*leaf & VMM_PAGE_NX) || !(*leaf & VMM_REGION_PROT_NONE) ||
      ((*leaf & 0x000FFFFFFFFFF000ULL) != phys_a)) f++;
  /* 5. PROT_NONE -> RW restores USER/WRITE/NX and clears PROT_NONE marker. */
  if (vmm_protect_range(&as, va1, 1u, VMM_PROT_READ | VMM_PROT_WRITE, 0) != 0) f++;
  leaf = get_leaf(&as, va1);
  if (!leaf || !(*leaf & VMM_PAGE_USER) || !(*leaf & VMM_PAGE_WRITE) ||
      !(*leaf & VMM_PAGE_NX) || (*leaf & VMM_REGION_PROT_NONE)) f++;
  /* 6. Region pre-touch split + OOM rollback atomicity (split middle of 4 pages). */
  reg = (struct vmm_anon_region *)kmalloc(sizeof(*reg));
  reg->start = 0x05000000ULL;
  reg->end = 0x05004000ULL;
  reg->flags = VMM_PAGE_USER | VMM_PAGE_WRITE | VMM_PAGE_NX;
  as.anon_regions = reg;
  g_kmalloc_fail_after = g_kmalloc_calls + 1; /* allow 1st node, fail 2nd -> full rollback */
  if (vmm_protect_range(&as, 0x05001000ULL, 1u, VMM_PROT_NONE, 0) != CAPY_ERR_NOMEM) f++;
  if (as.anon_regions->start != 0x05000000ULL || as.anon_regions->end != 0x05004000ULL ||
      as.anon_regions->next != NULL) f++;
  g_kmalloc_fail_after = -1;
  if (vmm_protect_range(&as, 0x05001000ULL, 1u, VMM_PROT_NONE, 0) != 0) f++;
  if (!as.anon_regions->next || !(as.anon_regions->next->flags & VMM_REGION_PROT_NONE)) f++;

  free_regions(&as);
  free_all_frames();
  return f;
}

int main(void) {
  int f = 0;
  f += check_policy();
  f += check_lazy_split_and_oom();
  f += check_protect_wx_alias_cow_none();
  printf("[test_vmm_protect] failures=%d\n", f);
  return f ? 1 : 0;
}

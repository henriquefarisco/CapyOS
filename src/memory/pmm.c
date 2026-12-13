#include "memory/pmm.h"
#include "memory/vmm.h"
#if defined(__x86_64__) && !defined(UNIT_TEST)
#include "drivers/serial/serial_com1.h"
#endif
#include <stddef.h>
#include <stdint.h>

#define PMM_BITMAP_SIZE (PMM_BITMAP_SIZE_PAGES / 8u)

/* alpha.310: how many firmware read-only frames pmm_reserve_firmware_readonly
 * dropped, and the first one. Reported on COM1 later (pmm_report_firmware_
 * readonly), after com1_init -- the scan itself runs in pmm_init, before the
 * serial console is up. */
static uint64_t g_pmm_fw_ro_reserved = 0;
static uint64_t g_pmm_fw_ro_first = 0;

static uint8_t pmm_bitmap[PMM_BITMAP_SIZE];
static uint64_t pmm_total_pages = 0;
static uint64_t pmm_free_count = 0;
static uint64_t pmm_used_pages = 0;
static uint64_t pmm_reserved_pages = 0;
static uint64_t pmm_base_addr = 0;
static uint64_t pmm_alloc_hint = 0;
static uint64_t pmm_core_reserve_pages = 0;
static uint64_t pmm_desktop_reserve_pages = 0;
static uint64_t pmm_tier23_denials = 0;
static volatile unsigned char pmm_lock_word = 0;

static inline uint64_t pmm_lock(void) {
  uint64_t flags = 0;
#if defined(__x86_64__) && !defined(UNIT_TEST)
  __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags) :: "memory");
#endif
  while (__atomic_test_and_set(&pmm_lock_word, __ATOMIC_ACQUIRE)) {
#if defined(__x86_64__) && !defined(UNIT_TEST)
    __asm__ volatile("pause" ::: "memory");
#endif
  }
  return flags;
}

static inline void pmm_unlock(uint64_t flags) {
  __atomic_clear(&pmm_lock_word, __ATOMIC_RELEASE);
#if defined(__x86_64__) && !defined(UNIT_TEST)
  if (flags & 0x200u) __asm__ volatile("sti" ::: "memory");
#else
  (void)flags;
#endif
}

static inline void bitmap_set(uint64_t page) {
  uint64_t idx = page / 8;
  uint8_t bit = (uint8_t)(1 << (page % 8));
  if (idx < PMM_BITMAP_SIZE) pmm_bitmap[idx] |= bit;
}

static inline void bitmap_clear(uint64_t page) {
  uint64_t idx = page / 8;
  uint8_t bit = (uint8_t)(1 << (page % 8));
  if (idx < PMM_BITMAP_SIZE) pmm_bitmap[idx] &= ~bit;
}

static inline int bitmap_test(uint64_t page) {
  uint64_t idx = page / 8;
  uint8_t bit = (uint8_t)(1 << (page % 8));
  if (idx >= PMM_BITMAP_SIZE) return 1;
  return (pmm_bitmap[idx] & bit) ? 1 : 0;
}

/* alpha.310: reserve frames the firmware maps READ-ONLY in the kernel identity
 * map. The kernel adopts the firmware page tables (vmm_init), and VMware's
 * UEFI maps firmware-reserved low RAM (observed at 0x400000+) read-only there
 * while the memory map still reported it usable. Those frames are NOT
 * general-purpose RAM: the earlier "force it writable" attempt let elf_load
 * write into them and CRASHED THE HOST VMM. The firmware read-only mapping is
 * authoritative, so treat such frames as reserved and never hand them out.
 * One pass over the free bitmap after the fixed reserves; the PMM caps
 * pmm_total_pages at the bitmap size so this is bounded. No-op on QEMU/OVMF
 * (maps RAM RW) and under UNIT_TEST (vmm_identity_is_writable returns 1). */
static void pmm_reserve_firmware_readonly(void) {
  for (uint64_t i = 0; i < pmm_total_pages; i++) {
    if (bitmap_test(i)) continue; /* already used or reserved */
    if (!vmm_identity_is_writable(i * PMM_PAGE_SIZE)) {
      bitmap_set(i);
      if (pmm_free_count > 0) pmm_free_count--;
      pmm_reserved_pages++;
      if (g_pmm_fw_ro_reserved == 0) g_pmm_fw_ro_first = i * PMM_PAGE_SIZE;
      g_pmm_fw_ro_reserved++;
    }
  }
}

/* alpha.310: report the firmware read-only reservation on COM1. Called from
 * kernel_main AFTER com1_init (the scan runs in pmm_init, before the serial
 * console). Confirms on a VMware run that the fix engaged and how much RAM the
 * firmware had mapped read-only. No output on QEMU/OVMF (nothing reserved) or
 * under UNIT_TEST. */
void pmm_report_firmware_readonly(void) {
#if defined(__x86_64__) && !defined(UNIT_TEST)
  if (g_pmm_fw_ro_reserved == 0) return;
  {
    static const char hex[] = "0123456789ABCDEF";
    char buf[19];
    int i;
    com1_puts("[pmm] reserved firmware read-only RAM frames: count=");
    for (i = 0; i < 16; i++)
      buf[i] = hex[(g_pmm_fw_ro_reserved >> ((15 - i) * 4)) & 0xFu];
    buf[16] = '\0';
    com1_puts(buf);
    com1_puts(" first_phys=0x");
    for (i = 0; i < 16; i++)
      buf[i] = hex[(g_pmm_fw_ro_first >> ((15 - i) * 4)) & 0xFu];
    buf[16] = '\0';
    com1_puts(buf);
    com1_puts("\n");
  }
#endif
}

static void pmm_reserve_range_locked(uint64_t start, uint64_t length) {
  uint64_t page_start = start / PMM_PAGE_SIZE;
  uint64_t page_end = (start + length + PMM_PAGE_SIZE - 1) / PMM_PAGE_SIZE;
  for (uint64_t p = page_start; p < page_end && p < pmm_total_pages; p++) {
    if (!bitmap_test(p)) {
      bitmap_set(p);
      if (pmm_free_count > 0) pmm_free_count--;
      pmm_reserved_pages++;
    }
  }
}

void pmm_init(const struct pmm_region *regions, size_t count) {
  for (size_t i = 0; i < PMM_BITMAP_SIZE; i++) pmm_bitmap[i] = 0xFF;
  pmm_total_pages = 0;
  pmm_free_count = 0;
  pmm_used_pages = 0;
  pmm_reserved_pages = 0;
  pmm_base_addr = 0;
  pmm_alloc_hint = 0;
  pmm_core_reserve_pages = 0;
  pmm_desktop_reserve_pages = 0;
  pmm_tier23_denials = 0;
  __atomic_clear(&pmm_lock_word, __ATOMIC_RELEASE);

  uint64_t max_addr = 0;
  for (size_t i = 0; i < count; i++) {
    uint64_t end = regions[i].base + regions[i].length;
    if (end > max_addr) max_addr = end;
    if (pmm_base_addr == 0 || regions[i].base < pmm_base_addr)
      pmm_base_addr = regions[i].base;
  }

  pmm_total_pages = max_addr / PMM_PAGE_SIZE;
  if (pmm_total_pages > PMM_BITMAP_SIZE * 8)
    pmm_total_pages = PMM_BITMAP_SIZE * 8;

  for (size_t i = 0; i < count; i++) {
    if (regions[i].type != 1) continue;
    uint64_t start = (regions[i].base + PMM_PAGE_SIZE - 1) & ~(PMM_PAGE_SIZE - 1);
    uint64_t end = (regions[i].base + regions[i].length) & ~(PMM_PAGE_SIZE - 1);
    for (uint64_t addr = start; addr < end; addr += PMM_PAGE_SIZE) {
      uint64_t page = addr / PMM_PAGE_SIZE;
      if (page < pmm_total_pages) {
        bitmap_clear(page);
        pmm_free_count++;
      }
    }
  }

  pmm_reserve_range_locked(0, PMM_PAGE_SIZE);
  pmm_reserve_range_locked(PMM_PAGE_SIZE, PMM_PAGE_SIZE * 256);

  /* alpha.310: drop any usable-reported frame the firmware actually maps
   * read-only (VMware firmware-reserved low RAM). Must run last, after the
   * free frames and fixed reserves are set. */
  pmm_reserve_firmware_readonly();
}

static uint64_t pmm_alloc_page_locked(void) {
  if (pmm_total_pages == 0 || pmm_free_count == 0) return 0;
  uint64_t total_bytes = (pmm_total_pages + 7u) / 8u;
  uint64_t start_byte = (pmm_alloc_hint < pmm_total_pages) ? (pmm_alloc_hint / 8u) : 0u;
  for (uint64_t pass = 0; pass < 2u; pass++) {
    uint64_t begin = (pass == 0u) ? start_byte : 0u;
    uint64_t end = (pass == 0u) ? total_bytes : start_byte;
    for (uint64_t b = begin; b < end; b++) {
      if (pmm_bitmap[b] == 0xFFu) continue;
      for (uint64_t bit = 0; bit < 8u; bit++) {
        uint64_t page = b * 8u + bit;
        if (page >= pmm_total_pages) break;
        if ((pmm_bitmap[b] & (uint8_t)(1u << bit)) == 0u) {
          pmm_bitmap[b] |= (uint8_t)(1u << bit);
          pmm_free_count--;
          pmm_used_pages++;
          pmm_alloc_hint = page + 1u;
          return page * PMM_PAGE_SIZE;
        }
      }
    }
  }
  return 0;
}

static int pmm_tier_allows_locked(uint32_t tier, uint64_t pages) {
  if (pmm_free_count < pages) return 0;
  uint64_t remaining = pmm_free_count - pages;
  if (tier == PMM_TIER_CORE_CRITICAL) return 1;
  if (tier == PMM_TIER_DESKTOP_INTERACTIVE) {
    return remaining >= pmm_core_reserve_pages;
  }
  return remaining >= (pmm_core_reserve_pages + pmm_desktop_reserve_pages);
}

uint64_t pmm_alloc_page(void) {
  uint64_t flags = pmm_lock();
  uint64_t phys = pmm_alloc_page_locked();
  pmm_unlock(flags);
  return phys;
}

uint64_t pmm_alloc_page_for_tier(uint32_t tier) {
  uint64_t flags = pmm_lock();
  uint64_t phys = 0;
  if (pmm_tier_allows_locked(tier, 1u)) {
    phys = pmm_alloc_page_locked();
  } else if (tier >= PMM_TIER_APP_CONTAINER) {
    pmm_tier23_denials++;
  }
  pmm_unlock(flags);
  return phys;
}

void pmm_free_page(uint64_t phys_addr) {
  uint64_t flags = pmm_lock();
  uint64_t page = phys_addr / PMM_PAGE_SIZE;
  if (page < pmm_total_pages && bitmap_test(page)) {
    bitmap_clear(page);
    pmm_free_count++;
    if (pmm_used_pages > 0) pmm_used_pages--;
    if (page < pmm_alloc_hint) pmm_alloc_hint = page;
  }
  pmm_unlock(flags);
}

uint64_t pmm_alloc_pages(size_t count) {
  if (count == 0 || count > pmm_total_pages) return 0;
  uint64_t flags = pmm_lock();
  for (uint64_t i = 0; i <= pmm_total_pages - count; i++) {
    int found = 1;
    for (size_t j = 0; j < count; j++) {
      if (bitmap_test(i + j)) { found = 0; i += j; break; }
    }
    if (found) {
      for (size_t j = 0; j < count; j++) {
        bitmap_set(i + j);
      }
      pmm_free_count -= count;
      pmm_used_pages += count;
      pmm_unlock(flags);
      return i * PMM_PAGE_SIZE;
    }
  }
  pmm_unlock(flags);
  return 0;
}

void pmm_free_pages(uint64_t phys_addr, size_t count) {
  uint64_t flags = pmm_lock();
  uint64_t page = phys_addr / PMM_PAGE_SIZE;
  for (size_t i = 0; i < count; i++) {
    if (page + i < pmm_total_pages && bitmap_test(page + i)) {
      bitmap_clear(page + i);
      pmm_free_count++;
      if (pmm_used_pages > 0) pmm_used_pages--;
      if (page + i < pmm_alloc_hint) pmm_alloc_hint = page + i;
    }
  }
  pmm_unlock(flags);
}

void pmm_reserve_range(uint64_t start, uint64_t length) {
  uint64_t flags = pmm_lock();
  pmm_reserve_range_locked(start, length);
  pmm_unlock(flags);
}

void pmm_set_tier_reserves(uint64_t core_pages, uint64_t desktop_pages) {
  uint64_t flags = pmm_lock();
  pmm_core_reserve_pages = core_pages;
  pmm_desktop_reserve_pages = desktop_pages;
  pmm_unlock(flags);
}

void pmm_configure_default_tier_reserves(void) {
  uint64_t flags = pmm_lock();
  uint64_t avail = pmm_free_count;
  uint64_t core_pages = (avail * 12u) / 100u;
  uint64_t desktop_pages = (avail * 8u) / 100u;
  uint64_t max_core = avail / 5u;
  uint64_t max_desktop = avail / 6u;

  if (core_pages < 2048u) core_pages = 2048u;
  if (core_pages > 16384u) core_pages = 16384u;
  if (core_pages > max_core) core_pages = max_core;

  if (desktop_pages < 2048u) desktop_pages = 2048u;
  if (desktop_pages > 8192u) desktop_pages = 8192u;
  if (desktop_pages > max_desktop) desktop_pages = max_desktop;

  pmm_core_reserve_pages = core_pages;
  pmm_desktop_reserve_pages = desktop_pages;
  pmm_unlock(flags);
}

int pmm_tier_has_headroom(uint32_t tier, uint64_t pages) {
  uint64_t flags = pmm_lock();
  int ok = pmm_tier_allows_locked(tier, pages);
  pmm_unlock(flags);
  return ok;
}

void pmm_tier_reserve_stats_get(struct pmm_tier_reserve_stats *out) {
  if (!out) return;
  uint64_t flags = pmm_lock();
  uint64_t total_res = pmm_core_reserve_pages + pmm_desktop_reserve_pages;
  out->core_reserve_pages = pmm_core_reserve_pages;
  out->desktop_reserve_pages = pmm_desktop_reserve_pages;
  out->user_available_pages =
      (pmm_free_count > total_res) ? (pmm_free_count - total_res) : 0u;
  out->tier23_denials = pmm_tier23_denials;
  out->core_protected_ok = (pmm_free_count >= pmm_core_reserve_pages) ? 1 : 0;
  pmm_unlock(flags);
}

void pmm_stats_get(struct pmm_stats *out) {
  if (!out) return;
  uint64_t flags = pmm_lock();
  out->total_pages = pmm_total_pages;
  out->free_pages = pmm_free_count;
  out->used_pages = pmm_used_pages;
  out->reserved_pages = pmm_reserved_pages;
  out->total_bytes = pmm_total_pages * PMM_PAGE_SIZE;
  out->free_bytes = pmm_free_count * PMM_PAGE_SIZE;
  pmm_unlock(flags);
}

int pmm_is_free(uint64_t phys_addr) {
  uint64_t flags = pmm_lock();
  uint64_t page = phys_addr / PMM_PAGE_SIZE;
  int is_free = (page < pmm_total_pages && !bitmap_test(page)) ? 1 : 0;
  pmm_unlock(flags);
  return is_free;
}

int pmm_low_memory(void) {
  uint64_t flags = pmm_lock();
  uint64_t threshold = pmm_total_pages / 16;
  if (threshold < 32) threshold = 32;
  int low = (pmm_free_count < threshold) ? 1 : 0;
  pmm_unlock(flags);
  return low;
}

static void (*pmm_reclaim_cb)(void) = NULL;

void pmm_set_reclaim_callback(void (*cb)(void)) {
  pmm_reclaim_cb = cb;
}

uint64_t pmm_alloc_page_reclaim(void) {
  uint64_t page = pmm_alloc_page();
  if (page) return page;
  if (pmm_reclaim_cb) {
    pmm_reclaim_cb();
    page = pmm_alloc_page();
  }
  return page;
}

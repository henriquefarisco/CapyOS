#include "arch/x86_64/realmode.h"
#include <stddef.h>

extern const uint8_t x64_realmode_start[], x64_realmode_end[];
extern const uint8_t x64_realmode_pm32[], x64_realmode_lm64[];

static void put_le(uint8_t *dst, uint64_t value, unsigned size) {
  for (unsigned i = 0; i < size; ++i) {
    dst[i] = (uint8_t)value;
    value >>= 8;
  }
}

int x64_prepare_realmode_page(uint64_t physical, uint64_t cr3,
                              uintptr_t entry, uintptr_t argument) {
  size_t length = (uintptr_t)x64_realmode_end - (uintptr_t)x64_realmode_start;
  if (length > REALMODE_GDT_OFF || physical == 0 || physical >= 0x100000u ||
      !cr3 || cr3 > UINT32_MAX || ((physical | cr3) & 0xfffu))
    return -1;

  uint8_t *page = (uint8_t *)(uintptr_t)physical;
  for (size_t i = 0; i < 4096u; ++i)
    page[i] = i < length ? x64_realmode_start[i] : 0;
  put_le(page + REALMODE_GDT_OFF + 8, 0x00cf9a000000ffffULL, 8);
  put_le(page + REALMODE_GDT_OFF + 16, 0x00cf92000000ffffULL, 8);
  put_le(page + REALMODE_GDT_OFF + 24, 0x00af9a000000ffffULL, 8);
  put_le(page + REALMODE_GDTR_OFF, 31, 2);
  put_le(page + REALMODE_GDTR_OFF + 2, physical + REALMODE_GDT_OFF, 4);
  put_le(page + REALMODE_PM32_OFF,
         physical + ((uintptr_t)x64_realmode_pm32 - (uintptr_t)x64_realmode_start), 4);
  put_le(page + REALMODE_PM32_OFF + 4, 0x08, 2);
  put_le(page + REALMODE_LM64_OFF,
         physical + ((uintptr_t)x64_realmode_lm64 - (uintptr_t)x64_realmode_start), 4);
  put_le(page + REALMODE_LM64_OFF + 4, 0x18, 2);
  put_le(page + REALMODE_CR3_OFF, cr3, 4);
  uint32_t eax, ebx, ecx, edx;
  __asm__ volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
                          : "a"(0x80000001u), "c"(0));
  put_le(page + REALMODE_EFER_OFF,
         (1u << 8) | ((edx & (1u << 20)) ? (1u << 11) : 0), 4);
  put_le(page + REALMODE_ENTRY_OFF, entry, 8);
  put_le(page + REALMODE_ARG_OFF, argument, 8);
  return 0;
}

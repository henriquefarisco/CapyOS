#include "arch/x86_64/apic.h"
#include "arch/x86_64/timebase.h"
#include "memory/vmm.h"
#include <stddef.h>

#define APIC_BASE_EXTD (1ULL << 10)
#define APIC_BASE_EN (1ULL << 11)
#define X2APIC_MSR_BASE 0x00000800u

static volatile uint32_t *apic_base = NULL;
static uint64_t apic_tick_count = 0;
static void (*apic_timer_callback)(void) = NULL;
static int apic_is_available = 0;

static inline uint64_t rdmsr(uint32_t msr) {
  uint32_t lo, hi;
  __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
  return ((uint64_t)hi << 32) | lo;
}

static inline void wrmsr(uint32_t msr, uint64_t val) {
  __asm__ volatile("wrmsr" : : "a"((uint32_t)val), "d"((uint32_t)(val >> 32)), "c"(msr));
}

static inline int apic_x2apic_active(void) {
  uint64_t msr = rdmsr(APIC_BASE_MSR);
  return ((msr & (APIC_BASE_EN | APIC_BASE_EXTD)) ==
          (APIC_BASE_EN | APIC_BASE_EXTD))
             ? 1
             : 0;
}

static inline void apic_write(uint32_t reg, uint32_t val) {
  if (apic_x2apic_active()) {
    wrmsr(X2APIC_MSR_BASE + (reg >> 4), (uint64_t)val);
    return;
  }
  if (apic_base) apic_base[reg / 4] = val;
}

static inline uint32_t apic_read(uint32_t reg) {
  if (apic_x2apic_active()) {
    return (uint32_t)rdmsr(X2APIC_MSR_BASE + (reg >> 4));
  }
  return apic_base ? apic_base[reg / 4] : 0;
}

static int detect_apic(void) {
  uint32_t eax, ebx, ecx, edx;
  __asm__ volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(1));
  return (edx & (1 << 9)) ? 1 : 0;
}

uint64_t apic_base_address(void) {
  uint64_t base = rdmsr(APIC_BASE_MSR);
  return base & 0xFFFFF000ULL;
}

int apic_available(void) {
  return apic_is_available;
}

void apic_init(void) {
  if (!detect_apic()) {
    apic_is_available = 0;
    return;
  }

  uint64_t msr = rdmsr(APIC_BASE_MSR);
  msr |= APIC_BASE_EN;
  wrmsr(APIC_BASE_MSR, msr);

  if ((msr & APIC_BASE_EXTD) == 0ULL) {
    uint64_t base_phys = msr & 0xFFFFF000ULL;
    void *mapped = vmm_map_device(base_phys, 4096u);
    apic_base = (volatile uint32_t *)(mapped ? mapped : (void *)(uintptr_t)base_phys);
  }

  apic_write(APIC_REG_SPURIOUS, APIC_SPURIOUS_ENABLE | APIC_SPURIOUS_VECTOR);

  apic_write(APIC_REG_TIMER_LVT, APIC_TIMER_MASKED);

  apic_is_available = 1;
  apic_tick_count = 0;
}

void apic_eoi(void) {
  if (!apic_is_available && !apic_x2apic_active()) return;
  apic_write(APIC_REG_EOI, 0);
}

uint32_t apic_id(void) {
  if (!apic_is_available && !apic_x2apic_active()) return 0;
  if (apic_x2apic_active()) {
    return apic_read(APIC_REG_ID);
  }
  return apic_base ? (apic_read(APIC_REG_ID) >> 24) : 0;
}

void apic_timer_start(uint32_t frequency_hz) {
  uint64_t init64 = 0;
  uint64_t bus_hz = 0;
  uint32_t init_count = 0;

  if (!apic_is_available && !apic_x2apic_active()) return;
  if (!apic_x2apic_active() && !apic_base) return;
  if (frequency_hz == 0) frequency_hz = 100u;

  apic_write(APIC_REG_TIMER_DIV, 0x03);

  bus_hz = x64_timebase_apic_bus_hz();
  if (bus_hz != 0ULL) {
    init64 = (bus_hz / 16ULL) / (uint64_t)frequency_hz;
  } else {
    apic_write(APIC_REG_TIMER_INIT, 0xFFFFFFFFu);
    x64_timebase_wait_us(10000ULL);
    uint32_t elapsed_10ms = 0xFFFFFFFFu - apic_read(APIC_REG_TIMER_CURRENT);
    apic_write(APIC_REG_TIMER_INIT, 0);
    if (elapsed_10ms != 0u) {
      init64 = ((uint64_t)elapsed_10ms * 100ULL) / (uint64_t)frequency_hz;
    }
  }

  if (init64 == 0ULL) {
    init_count = 62500u; /* safe ~100Hz fallback at 100MHz/16 bus */
  } else if (init64 > 0xFFFFFFFFULL) {
    init_count = 0xFFFFFFFFu;
  } else {
    init_count = (uint32_t)init64;
  }

  apic_write(APIC_REG_TIMER_LVT, APIC_TIMER_PERIODIC | APIC_TIMER_VECTOR);
  apic_write(APIC_REG_TIMER_INIT, init_count);
}

void apic_timer_stop(void) {
  if (!apic_is_available && !apic_x2apic_active()) return;
  if (!apic_x2apic_active() && !apic_base) return;
  apic_write(APIC_REG_TIMER_LVT, APIC_TIMER_MASKED);
  apic_write(APIC_REG_TIMER_INIT, 0);
}

uint64_t apic_timer_ticks(void) {
  return apic_tick_count;
}

void apic_timer_set_callback(void (*callback)(void)) {
  apic_timer_callback = callback;
}

void apic_timer_irq_handler(void) {
  apic_tick_count++;
  if (apic_timer_callback) apic_timer_callback();
  apic_eoi();
}

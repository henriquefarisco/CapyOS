#include "arch/x86_64/apic.h"
#include "arch/x86_64/timebase.h"
#include "memory/vmm.h"
#include <stddef.h>

#define APIC_BASE_EXTD (1ULL << 10)
#define APIC_BASE_EN (1ULL << 11)
#define APIC_BASE_PHYS 0x000ffffffffff000ULL
#define X2APIC_MSR_BASE 0x00000800u
#define APIC_ICR_LOW 0x300u
#define APIC_ICR_HIGH 0x310u
#define APIC_ICR_PENDING (1u << 12)
#define APIC_LVT_MASK (1u << 16)
#define APIC_VERSION 0x30u

static volatile uint32_t *apic_base = NULL;
static uint64_t apic_tick_count = 0;
static void (*apic_timer_callback)(void) = NULL;
static int apic_is_available = 0;
/* Written by the BSP before SIPI; immutable while APs are parked. */
static int apic_ipi_x2apic;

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
  __asm__ volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
                          : "a"(1), "c"(0));
  return (edx & (1 << 9)) ? 1 : 0;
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
    uint64_t base_phys = msr & APIC_BASE_PHYS;
    void *mapped = vmm_map_device(base_phys, 4096u);
    apic_base = (volatile uint32_t *)(mapped ? mapped : (void *)(uintptr_t)base_phys);
  }

  apic_write(APIC_REG_SPURIOUS, APIC_SPURIOUS_ENABLE | APIC_SPURIOUS_VECTOR);

  apic_write(APIC_REG_TIMER_LVT, APIC_TIMER_MASKED);

  apic_is_available = 1;
  apic_tick_count = 0;
}

uint32_t apic_initial_id(void) {
  uint32_t eax, ebx, ecx, edx;
  __asm__ volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
                          : "a"(0), "c"(0));
  uint32_t max_basic_leaf = eax;
  if (max_basic_leaf >= 0x1fu) {
    __asm__ volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
                            : "a"(0x1f), "c"(0));
    if (ebx & 0xffffu) return edx;
  }
  if (max_basic_leaf >= 0x0bu) {
    __asm__ volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
                            : "a"(0x0b), "c"(0));
    if (ebx & 0xffffu) return edx;
  }
  __asm__ volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
                          : "a"(0x80000000u), "c"(0));
  if (eax >= 0x8000001eu) {
    __asm__ volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
                            : "a"(0x80000001u), "c"(0));
    if (ecx & (1u << 22)) {
      __asm__ volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
                              : "a"(0x8000001eu), "c"(0));
      return eax;
    }
  }
  __asm__ volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
                          : "a"(1), "c"(0));
  return ebx >> 24;
}

int apic_prepare_ipi(uint64_t expected_base, int need_x2apic) {
  if (!detect_apic()) return -1;
  uint64_t base = rdmsr(APIC_BASE_MSR);
  if ((base & APIC_BASE_PHYS) != expected_base || !expected_base) return -1;
  if (need_x2apic && !(base & APIC_BASE_EXTD)) {
    uint32_t eax, ebx, ecx, edx;
    __asm__ volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
                            : "a"(1), "c"(0));
    if (!(ecx & (1u << 21))) need_x2apic = 0;
  }
  uint64_t enabled = base | APIC_BASE_EN;
  if (!(enabled & APIC_BASE_EXTD) && !need_x2apic && !apic_base) {
    apic_base = vmm_map_device(expected_base, 4096u);
    if (!apic_base) return -1;
  }
  if (enabled != base) wrmsr(APIC_BASE_MSR, enabled);
  if (need_x2apic && !(enabled & APIC_BASE_EXTD))
    wrmsr(APIC_BASE_MSR, enabled | APIC_BASE_EXTD);
  __atomic_store_n(&apic_ipi_x2apic, apic_x2apic_active(), __ATOMIC_RELEASE);
  /* Preserve the BSP timer and virtual-wire LINT routing. */
  apic_write(APIC_REG_SPURIOUS,
             (apic_read(APIC_REG_SPURIOUS) & ~0xffu) |
             APIC_SPURIOUS_ENABLE | APIC_SPURIOUS_VECTOR);
  return 0;
}

int apic_init_secondary(void) {
  uint64_t base = rdmsr(APIC_BASE_MSR) | APIC_BASE_EN;
  wrmsr(APIC_BASE_MSR, base);
  const int use_x2apic = __atomic_load_n(&apic_ipi_x2apic, __ATOMIC_ACQUIRE);
  if (use_x2apic && !(base & APIC_BASE_EXTD))
    wrmsr(APIC_BASE_MSR, base | APIC_BASE_EXTD);
  if (apic_x2apic_active() != use_x2apic) return -1;

  /* Enable the local timer only after the AP enters its scheduler loop.
   * External interrupts still use the BSP's routing. */
  apic_write(APIC_REG_TIMER_LVT, APIC_LVT_MASK);
  apic_write(0x350u, APIC_LVT_MASK); /* LINT0 */
  apic_write(0x360u, APIC_LVT_MASK); /* LINT1 */
  apic_write(0x370u, APIC_LVT_MASK | 0xfeu); /* error */
  unsigned max_lvt = (apic_read(APIC_VERSION) >> 16) & 0xffu;
  if (max_lvt >= 4u) apic_write(0x340u, APIC_LVT_MASK); /* PMU */
  if (max_lvt >= 5u) apic_write(0x330u, APIC_LVT_MASK); /* thermal */
  if (max_lvt >= 6u) apic_write(0x2f0u, APIC_LVT_MASK); /* CMCI */
  apic_write(0x80u, 0); /* task priority */
  apic_write(APIC_REG_SPURIOUS, APIC_SPURIOUS_ENABLE | APIC_SPURIOUS_VECTOR);
  return 0;
}

static int icr_idle(void) {
  const uint64_t start = x64_timebase_now_us();
  while (apic_read(APIC_ICR_LOW) & APIC_ICR_PENDING) {
    if (x64_timebase_now_us() - start >= 1000u) return -1;
    __asm__ volatile("pause");
  }
  return 0;
}

static int apic_send_ipi(uint32_t id, uint32_t command) {
  if (__atomic_load_n(&apic_ipi_x2apic, __ATOMIC_ACQUIRE)) {
    /* Order the bootstrap mailbox before the x2APIC ICR MSR write. */
    __asm__ volatile("mfence" ::: "memory");
    wrmsr(X2APIC_MSR_BASE + (APIC_ICR_LOW >> 4), ((uint64_t)id << 32) | command);
    return 0;
  }
  if (!apic_base || id >= UINT8_MAX || icr_idle() != 0) return -1;
  apic_write(APIC_ICR_HIGH, id << 24);
  apic_write(APIC_ICR_LOW, command);
  return icr_idle();
}

int apic_send_init(uint32_t id) { return apic_send_ipi(id, 0x4500u); }
int apic_send_startup(uint32_t id, uint8_t page) {
  return apic_send_ipi(id, 0x4600u | page);
}
int apic_send_fixed(uint32_t id, uint8_t vector) { return apic_send_ipi(id, vector); }

void apic_eoi(void) {
  apic_write(APIC_REG_EOI, 0);
}

uint32_t apic_id(void) {
  if (apic_x2apic_active()) {
    return apic_read(APIC_REG_ID);
  }
  return apic_base ? (apic_read(APIC_REG_ID) >> 24) : apic_initial_id();
}

static void apic_timer_configure(uint32_t frequency_hz, uint8_t vector) {
  uint64_t init64 = 0;
  uint64_t bus_hz = 0;
  uint32_t init_count = 0;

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

  apic_write(APIC_REG_TIMER_LVT, APIC_TIMER_PERIODIC | vector);
  apic_write(APIC_REG_TIMER_INIT, init_count);
}

void apic_timer_start(uint32_t frequency_hz) {
  if (apic_is_available) apic_timer_configure(frequency_hz, APIC_TIMER_VECTOR);
}

void apic_timer_start_secondary(uint32_t frequency_hz, uint8_t vector) {
  apic_timer_configure(frequency_hz, vector);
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

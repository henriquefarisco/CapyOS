#include "arch/x86_64/timebase.h"

#include <stddef.h>
#include <stdint.h>

#define PIT_CH2 0x42
#define PIT_CMD 0x43
#define PIT_SPKR 0x61
#define PIT_INPUT_HZ 1193182ULL
#define PIT_CALIBRATION_HZ 20ULL

#define HV_CPUID_INTERFACE_ID 0x31237648U /* "Hv#1" */
#define HV_PRIV_TIME_REF_COUNT_AVAILABLE (1U << 1)
#define HV_PRIV_ACCESS_FREQUENCY_MSRS (1U << 11)
#define HV_FEAT_FREQUENCY_MSRS_AVAILABLE (1U << 8)
#define HV_MSR_TIME_REF_COUNT 0x40000020U
#define HV_MSR_TSC_FREQUENCY 0x40000022U
#define HV_MSR_APIC_FREQUENCY 0x40000023U
#define HV_REF_TICKS_PER_SEC 10000000ULL
#define HV_REF_CAL_TICKS 100000ULL /* 10 ms (100ns units) */

struct timebase_state {
  uint64_t tsc_hz;
  uint64_t cycles_per_tick;
  uint64_t tsc_start;
  const char *source;
  int initialized;
};

static struct timebase_state g_timebase = {0, 0, 0, "uninitialized", 0};

int x64_timebase_hz_is_plausible(uint64_t hz) {
  return (hz >= X64_TIMEBASE_MIN_VALID_HZ && hz <= X64_TIMEBASE_MAX_VALID_HZ)
             ? 1
             : 0;
}

uint64_t x64_timebase_select_hz(const struct x64_timebase_candidates *cand,
                                const char **out_source) {
  const char *src = "assumed-tsc";
  uint64_t hz = X64_TIMEBASE_FALLBACK_HZ;

  if (cand) {
    if (x64_timebase_hz_is_plausible(cand->hv_msr_hz)) {
      hz = cand->hv_msr_hz;
      src = "hyperv-msr-tsc";
    } else if (x64_timebase_hz_is_plausible(cand->hv_ref_hz)) {
      hz = cand->hv_ref_hz;
      src = "hyperv-refcnt-tsc";
    } else if (x64_timebase_hz_is_plausible(cand->cpuid_hv_hz)) {
      hz = cand->cpuid_hv_hz;
      src = "cpuid-0x40000010-tsc";
    } else if (x64_timebase_hz_is_plausible(cand->cpuid_15_hz)) {
      hz = cand->cpuid_15_hz;
      src = "cpuid-0x15-tsc";
    } else if (x64_timebase_hz_is_plausible(cand->cpuid_16_hz)) {
      hz = cand->cpuid_16_hz;
      src = "cpuid-0x16-tsc";
    } else if (x64_timebase_hz_is_plausible(cand->pit_hz)) {
      hz = cand->pit_hz;
      src = "pit-calibrated-tsc";
    }
  }

  if (out_source) {
    *out_source = src;
  }
  return hz;
}

#if defined(__x86_64__) && !defined(UNIT_TEST)
static inline void io_wait_local(void) {
  __asm__ volatile("outb %0, %1" : : "a"((uint8_t)0), "Nd"((uint16_t)0x80));
}

static inline void outb_local(uint16_t port, uint8_t value) {
  __asm__ volatile("outb %0, %1" : : "a"(value), "Nd"(port));
}

static inline uint8_t inb_local(uint16_t port) {
  uint8_t value = 0;
  __asm__ volatile("inb %1, %0" : "=a"(value) : "Nd"(port));
  return value;
}

static inline uint64_t rdtsc_local(void) {
  uint32_t lo = 0;
  uint32_t hi = 0;
  __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
  return ((uint64_t)hi << 32) | lo;
}

static inline uint64_t rdmsr_local(uint32_t msr) {
  uint32_t lo = 0;
  uint32_t hi = 0;
  __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
  return ((uint64_t)hi << 32) | lo;
}

static inline void cpu_relax_local(void) {
  __asm__ volatile("pause" ::: "memory");
}

static void cpuid_local(uint32_t leaf, uint32_t subleaf, uint32_t *eax,
                        uint32_t *ebx, uint32_t *ecx, uint32_t *edx) {
  uint32_t a = 0;
  uint32_t b = 0;
  uint32_t c = 0;
  uint32_t d = 0;
  __asm__ volatile("cpuid"
                   : "=a"(a), "=b"(b), "=c"(c), "=d"(d)
                   : "a"(leaf), "c"(subleaf));
  if (eax) {
    *eax = a;
  }
  if (ebx) {
    *ebx = b;
  }
  if (ecx) {
    *ecx = c;
  }
  if (edx) {
    *edx = d;
  }
}

static int hypervisor_cpuid_present(uint32_t *out_max_leaf) {
  uint32_t ecx = 0;
  uint32_t max_leaf = 0;
  cpuid_local(1U, 0U, NULL, NULL, &ecx, NULL);
  if ((ecx & (1U << 31)) == 0U) {
    return 0;
  }
  cpuid_local(0x40000000U, 0U, &max_leaf, NULL, NULL, NULL);
  if (max_leaf < 0x40000000U || max_leaf > 0x4000FFFFU) {
    return 0;
  }
  if (out_max_leaf) {
    *out_max_leaf = max_leaf;
  }
  return 1;
}

static int hyperv_features_present(uint32_t *out_priv_eax,
                                   uint32_t *out_feat_edx) {
  uint32_t max_leaf = 0;
  uint32_t iface = 0;
  uint32_t priv_eax = 0;
  uint32_t feat_edx = 0;

  if (!hypervisor_cpuid_present(&max_leaf) || max_leaf < 0x40000003U) {
    return 0;
  }
  cpuid_local(0x40000001U, 0U, &iface, NULL, NULL, NULL);
  if (iface != HV_CPUID_INTERFACE_ID) {
    return 0;
  }
  cpuid_local(0x40000003U, 0U, &priv_eax, NULL, NULL, &feat_edx);
  if (out_priv_eax) {
    *out_priv_eax = priv_eax;
  }
  if (out_feat_edx) {
    *out_feat_edx = feat_edx;
  }
  return 1;
}

static uint64_t detect_tsc_hz_hyperv_msr(void) {
  uint32_t priv_eax = 0;
  uint32_t feat_edx = 0;
  if (!hyperv_features_present(&priv_eax, &feat_edx)) {
    return 0;
  }
  if ((priv_eax & HV_PRIV_ACCESS_FREQUENCY_MSRS) == 0U ||
      (feat_edx & HV_FEAT_FREQUENCY_MSRS_AVAILABLE) == 0U) {
    return 0;
  }
  return rdmsr_local(HV_MSR_TSC_FREQUENCY);
}

static uint64_t calibrate_tsc_hz_hyperv_refcnt(void) {
  uint32_t priv_eax = 0;
  uint64_t ref_start = 0;
  uint64_t ref_now = 0;
  uint64_t tsc_start = 0;
  uint64_t tsc_end = 0;
  uint32_t spin_guard = 10000000U;

  if (!hyperv_features_present(&priv_eax, NULL) ||
      (priv_eax & HV_PRIV_TIME_REF_COUNT_AVAILABLE) == 0U) {
    return 0;
  }

  ref_start = rdmsr_local(HV_MSR_TIME_REF_COUNT);
  tsc_start = rdtsc_local();
  do {
    cpu_relax_local();
    ref_now = rdmsr_local(HV_MSR_TIME_REF_COUNT);
  } while ((ref_now - ref_start) < HV_REF_CAL_TICKS && --spin_guard != 0U);
  tsc_end = rdtsc_local();

  if (spin_guard == 0U || ref_now <= ref_start || tsc_end <= tsc_start) {
    return 0;
  }
  return ((tsc_end - tsc_start) * HV_REF_TICKS_PER_SEC) /
         (ref_now - ref_start);
}

static uint64_t detect_tsc_hz_cpuid_hypervisor(void) {
  uint32_t max_leaf = 0;
  uint32_t tsc_khz = 0;
  if (!hypervisor_cpuid_present(&max_leaf) || max_leaf < 0x40000010U) {
    return 0;
  }
  cpuid_local(0x40000010U, 0U, &tsc_khz, NULL, NULL, NULL);
  if (tsc_khz == 0U) {
    return 0;
  }
  return (uint64_t)tsc_khz * 1000ULL;
}

static uint32_t cpuid_max_basic_leaf(void) {
  uint32_t eax = 0;
  cpuid_local(0U, 0U, &eax, NULL, NULL, NULL);
  return eax;
}

static uint64_t detect_tsc_hz_cpuid_0x15(void) {
  uint32_t eax = 0;
  uint32_t ebx = 0;
  uint32_t ecx = 0;
  if (cpuid_max_basic_leaf() < 0x15U) {
    return 0;
  }
  cpuid_local(0x15U, 0U, &eax, &ebx, &ecx, NULL);
  if (eax == 0U || ebx == 0U || ecx == 0U) {
    return 0;
  }
  return ((uint64_t)ecx * (uint64_t)ebx) / (uint64_t)eax;
}

static uint64_t detect_tsc_hz_cpuid_0x16(void) {
  uint32_t eax = 0;
  if (cpuid_max_basic_leaf() < 0x16U) {
    return 0;
  }
  cpuid_local(0x16U, 0U, &eax, NULL, NULL, NULL);
  if (eax == 0U) {
    return 0;
  }
  return (uint64_t)eax * 1000000ULL;
}

static uint64_t calibrate_tsc_hz_pit(void) {
  uint16_t divisor = (uint16_t)(PIT_INPUT_HZ / PIT_CALIBRATION_HZ);
  uint8_t speaker = 0;
  uint64_t start = 0;
  uint64_t end = 0;
  uint32_t spin_guard = 50000000U;
  uint32_t iterations = 0U;

  /* Hyper-V Generation 2 and legacy-free UEFI systems do not implement an
   * 8254 PIT. Unmapped port 0x61 reads 0xFF (bit 5 stuck high), which would
   * falsely terminate calibration on iteration 0. */
  if (hyperv_features_present(NULL, NULL)) {
    return 0;
  }
  speaker = inb_local(PIT_SPKR);
  if (speaker == 0xFFU) {
    return 0;
  }

  outb_local(PIT_SPKR, (uint8_t)(speaker & ~0x01U));
  io_wait_local();
  outb_local(PIT_CMD, 0xB0U);
  outb_local(PIT_CH2, (uint8_t)(divisor & 0xFFU));
  outb_local(PIT_CH2, (uint8_t)(divisor >> 8));
  outb_local(PIT_SPKR, (uint8_t)((speaker & ~0x02U) | 0x01U));
  io_wait_local();

  /* Immediately after arming one-shot mode 0, OUT2 (bit 5) must be 0. */
  if ((inb_local(PIT_SPKR) & 0x20U) != 0U) {
    outb_local(PIT_SPKR, speaker);
    return 0;
  }

  start = rdtsc_local();
  while (((inb_local(PIT_SPKR) & 0x20U) == 0U) && spin_guard-- != 0U) {
    ++iterations;
    cpu_relax_local();
  }
  end = rdtsc_local();

  outb_local(PIT_SPKR, speaker);
  if (spin_guard == 0U || iterations < 16U || end <= start) {
    return 0;
  }
  return (end - start) * PIT_CALIBRATION_HZ;
}
#endif

uint64_t x64_timebase_apic_bus_hz(void) {
#if defined(__x86_64__) && !defined(UNIT_TEST)
  uint32_t priv_eax = 0;
  uint32_t feat_edx = 0;
  uint32_t max_leaf = 0;

  if (hyperv_features_present(&priv_eax, &feat_edx) &&
      (priv_eax & HV_PRIV_ACCESS_FREQUENCY_MSRS) != 0U &&
      (feat_edx & HV_FEAT_FREQUENCY_MSRS_AVAILABLE) != 0U) {
    uint64_t apic_hz = rdmsr_local(HV_MSR_APIC_FREQUENCY);
    if (apic_hz >= 1000000ULL && apic_hz <= 10000000000ULL) {
      return apic_hz;
    }
  }
  if (hypervisor_cpuid_present(&max_leaf) && max_leaf >= 0x40000010U) {
    uint32_t bus_khz = 0;
    cpuid_local(0x40000010U, 0U, NULL, &bus_khz, NULL, NULL);
    if (bus_khz >= 1000U && bus_khz <= 10000000U) {
      return (uint64_t)bus_khz * 1000ULL;
    }
  }
#endif
  return 0;
}

void x64_timebase_init(void) {
  struct x64_timebase_candidates cand = {0, 0, 0, 0, 0, 0};
  const char *source = "assumed-tsc";
  uint64_t detected_hz = X64_TIMEBASE_FALLBACK_HZ;

  if (g_timebase.initialized) {
    return;
  }

#if defined(__x86_64__) && !defined(UNIT_TEST)
  cand.hv_msr_hz = detect_tsc_hz_hyperv_msr();
  if (!x64_timebase_hz_is_plausible(cand.hv_msr_hz)) {
    cand.hv_ref_hz = calibrate_tsc_hz_hyperv_refcnt();
  }
  if (!x64_timebase_hz_is_plausible(cand.hv_msr_hz) &&
      !x64_timebase_hz_is_plausible(cand.hv_ref_hz)) {
    cand.cpuid_hv_hz = detect_tsc_hz_cpuid_hypervisor();
  }
  if (!x64_timebase_hz_is_plausible(cand.hv_msr_hz) &&
      !x64_timebase_hz_is_plausible(cand.hv_ref_hz) &&
      !x64_timebase_hz_is_plausible(cand.cpuid_hv_hz)) {
    cand.cpuid_15_hz = detect_tsc_hz_cpuid_0x15();
    cand.cpuid_16_hz = detect_tsc_hz_cpuid_0x16();
  }
  if (!x64_timebase_hz_is_plausible(cand.hv_msr_hz) &&
      !x64_timebase_hz_is_plausible(cand.hv_ref_hz) &&
      !x64_timebase_hz_is_plausible(cand.cpuid_hv_hz) &&
      !x64_timebase_hz_is_plausible(cand.cpuid_15_hz) &&
      !x64_timebase_hz_is_plausible(cand.cpuid_16_hz)) {
    cand.pit_hz = calibrate_tsc_hz_pit();
  }
#endif

  detected_hz = x64_timebase_select_hz(&cand, &source);
  g_timebase.tsc_hz = detected_hz;
  g_timebase.cycles_per_tick = detected_hz / 100ULL;
  if (g_timebase.cycles_per_tick == 0) {
    g_timebase.cycles_per_tick = 1ULL;
  }
#if defined(__x86_64__) && !defined(UNIT_TEST)
  g_timebase.tsc_start = rdtsc_local();
#else
  g_timebase.tsc_start = 0ULL;
#endif
  g_timebase.source = source;
  g_timebase.initialized = 1;
}

int x64_timebase_is_initialized(void) { return g_timebase.initialized; }

uint64_t x64_timebase_ticks_100hz(void) {
#if defined(__x86_64__) && !defined(UNIT_TEST)
  uint64_t now = 0;
  if (!g_timebase.initialized) {
    x64_timebase_init();
  }
  now = rdtsc_local();
  if (now <= g_timebase.tsc_start) {
    return 0;
  }
  return (now - g_timebase.tsc_start) / g_timebase.cycles_per_tick;
#else
  return 0;
#endif
}

uint64_t x64_timebase_hz(void) {
  if (!g_timebase.initialized) {
    x64_timebase_init();
  }
  return g_timebase.tsc_hz;
}

const char *x64_timebase_source(void) {
  if (!g_timebase.initialized) {
    x64_timebase_init();
  }
  return g_timebase.source;
}

void x64_timebase_wait_us(uint64_t microseconds) {
#if defined(__x86_64__) && !defined(UNIT_TEST)
  uint64_t start = 0;
  uint64_t target_cycles = 0;
  uint64_t hz = 0;

  if (microseconds == 0ULL) {
    return;
  }
  hz = x64_timebase_hz();
  /* Split seconds and sub-second microseconds to avoid uint64 overflow. */
  target_cycles = (microseconds / 1000000ULL) * hz +
                  ((microseconds % 1000000ULL) * hz) / 1000000ULL;
  if (target_cycles == 0ULL) {
    target_cycles = 1ULL;
  }
  start = rdtsc_local();
  while ((rdtsc_local() - start) < target_cycles) {
    cpu_relax_local();
  }
#else
  (void)microseconds;
#endif
}

uint64_t x64_timebase_now_us(void) {
#if defined(__x86_64__) && !defined(UNIT_TEST)
  uint64_t now = 0;
  uint64_t delta = 0;
  uint64_t hz = x64_timebase_hz();
  if (hz == 0ULL) return 0ULL;
  now = rdtsc_local();
  if (now <= g_timebase.tsc_start) return 0ULL;
  delta = now - g_timebase.tsc_start;
  return (delta / hz) * 1000000ULL + ((delta % hz) * 1000000ULL) / hz;
#else
  return 0ULL;
#endif
}

uint64_t x64_timebase_now_ns(void) {
#if defined(__x86_64__) && !defined(UNIT_TEST)
  uint64_t now = 0;
  uint64_t delta = 0;
  uint64_t hz = x64_timebase_hz();
  if (hz == 0ULL) return 0ULL;
  now = rdtsc_local();
  if (now <= g_timebase.tsc_start) return 0ULL;
  delta = now - g_timebase.tsc_start;
  return (delta / hz) * 1000000000ULL + ((delta % hz) * 1000000000ULL) / hz;
#else
  return 0ULL;
#endif
}

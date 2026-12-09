#ifndef ARCH_X86_64_TIMEBASE_H
#define ARCH_X86_64_TIMEBASE_H

#include <stdint.h>

#define X64_TIMEBASE_MIN_VALID_HZ 50000000ULL
#define X64_TIMEBASE_MAX_VALID_HZ 20000000000ULL
#define X64_TIMEBASE_FALLBACK_HZ  1000000000ULL

struct x64_timebase_candidates {
  uint64_t hv_msr_hz;
  uint64_t hv_ref_hz;
  uint64_t cpuid_hv_hz;
  uint64_t cpuid_15_hz;
  uint64_t cpuid_16_hz;
  uint64_t pit_hz;
};

int x64_timebase_hz_is_plausible(uint64_t hz);
uint64_t x64_timebase_select_hz(const struct x64_timebase_candidates *cand,
                                const char **out_source);

void x64_timebase_init(void);
int x64_timebase_is_initialized(void);
uint64_t x64_timebase_ticks_100hz(void);
uint64_t x64_timebase_hz(void);
const char *x64_timebase_source(void);
void x64_timebase_wait_us(uint64_t microseconds);
uint64_t x64_timebase_now_us(void);
uint64_t x64_timebase_now_ns(void);
uint64_t x64_timebase_apic_bus_hz(void);

#endif /* ARCH_X86_64_TIMEBASE_H */

#include <stdio.h>
#include <string.h>

#include "arch/x86_64/timebase.h"

int run_timebase_tests(void) {
  int fails = 0;
  struct x64_timebase_candidates cand;
  const char *src = NULL;
  uint64_t hz = 0u;

  if (x64_timebase_hz_is_plausible(0ULL) ||
      x64_timebase_hz_is_plausible(X64_TIMEBASE_MIN_VALID_HZ - 1ULL) ||
      x64_timebase_hz_is_plausible(X64_TIMEBASE_MAX_VALID_HZ + 1ULL) ||
      !x64_timebase_hz_is_plausible(X64_TIMEBASE_MIN_VALID_HZ) ||
      !x64_timebase_hz_is_plausible(X64_TIMEBASE_MAX_VALID_HZ)) {
    printf("[timebase] plausibility boundary check failed\n");
    fails++;
  }

  hz = x64_timebase_select_hz(NULL, &src);
  if (hz != X64_TIMEBASE_FALLBACK_HZ || strcmp(src, "assumed-tsc") != 0) {
    printf("[timebase] null candidate fallback failed\n");
    fails++;
  }

  memset(&cand, 0, sizeof(cand));
  cand.hv_msr_hz = 2808000000ULL;
  cand.hv_ref_hz = 2800000000ULL;
  cand.cpuid_hv_hz = 2700000000ULL;
  cand.cpuid_15_hz = 2600000000ULL;
  cand.cpuid_16_hz = 2500000000ULL;
  cand.pit_hz = 2400000000ULL;

  if (x64_timebase_select_hz(&cand, &src) != 2808000000ULL ||
      strcmp(src, "hyperv-msr-tsc") != 0) {
    printf("[timebase] hv_msr priority failed\n");
    fails++;
  }

  cand.hv_msr_hz = 100ULL; /* implausibly low */
  if (x64_timebase_select_hz(&cand, &src) != 2800000000ULL ||
      strcmp(src, "hyperv-refcnt-tsc") != 0) {
    printf("[timebase] hv_ref fallback failed\n");
    fails++;
  }

  cand.hv_ref_hz = 99000000000ULL; /* implausibly high */
  if (x64_timebase_select_hz(&cand, &src) != 2700000000ULL ||
      strcmp(src, "cpuid-0x40000010-tsc") != 0) {
    printf("[timebase] cpuid_hv fallback failed\n");
    fails++;
  }

  cand.cpuid_hv_hz = 0ULL;
  if (x64_timebase_select_hz(&cand, &src) != 2600000000ULL ||
      strcmp(src, "cpuid-0x15-tsc") != 0) {
    printf("[timebase] cpuid_15 fallback failed\n");
    fails++;
  }

  cand.cpuid_15_hz = 0ULL;
  if (x64_timebase_select_hz(&cand, &src) != 2500000000ULL ||
      strcmp(src, "cpuid-0x16-tsc") != 0) {
    printf("[timebase] cpuid_16 fallback failed\n");
    fails++;
  }

  cand.cpuid_16_hz = 0ULL;
  if (x64_timebase_select_hz(&cand, &src) != 2400000000ULL ||
      strcmp(src, "pit-calibrated-tsc") != 0) {
    printf("[timebase] pit fallback failed\n");
    fails++;
  }

  cand.pit_hz = 0ULL;
  if (x64_timebase_select_hz(&cand, NULL) != X64_TIMEBASE_FALLBACK_HZ) {
    printf("[timebase] all-invalid fallback failed\n");
    fails++;
  }

  if (fails == 0) {
    printf("[tests] timebase OK\n");
  }
  return fails;
}

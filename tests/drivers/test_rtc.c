#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Exercise rtc_sync_efi_time() + rtc_read() UEFI wall-clock priority without
 * executing privileged x86 CMOS port I/O (inb/outb). */
#include "../../src/drivers/rtc/rtc.c"

static uint64_t g_mock_ticks = 0ULL;

uint64_t x64_timebase_ticks_100hz(void) {
  return g_mock_ticks;
}

static EFI_STATUS_K g_get_time_status = 0ULL;
static EFI_TIME_K g_mock_efi_time;

static EFI_STATUS_K EFIAPI mock_efi_get_time(EFI_TIME_K *Time,
                                             void *Capabilities) {
  (void)Capabilities;
  if (g_get_time_status != 0ULL) {
    return g_get_time_status;
  }
  *Time = g_mock_efi_time;
  return 0ULL;
}

int main(void) {
  EFI_RUNTIME_SERVICES_TIME_K rt;
  EFI_SYSTEM_TABLE_K st;
  struct rtc_time tm;

  memset(&rt, 0, sizeof(rt));
  memset(&st, 0, sizeof(st));
  rt.GetTime = mock_efi_get_time;
  st.RuntimeServices = (uint64_t)(uintptr_t)&rt;

  /* Error from GetTime must not populate g_rtc_efi_base_unix. */
  g_rtc_efi_base_unix = 0ULL;
  g_mock_ticks = 500ULL;
  g_get_time_status = EFI_ERROR_BIT_K | 1ULL;
  rtc_sync_efi_time((uint64_t)(uintptr_t)&st);
  assert(g_rtc_efi_base_unix == 0ULL);

  /* Out-of-range year must be rejected. */
  g_get_time_status = 0ULL;
  memset(&g_mock_efi_time, 0, sizeof(g_mock_efi_time));
  g_mock_efi_time.Year = 2020u;
  g_mock_efi_time.Month = 1u;
  g_mock_efi_time.Day = 1u;
  rtc_sync_efi_time((uint64_t)(uintptr_t)&st);
  assert(g_rtc_efi_base_unix == 0ULL);

  /* Valid 2026-11-30 05:15:30 UTC sets UEFI base epoch & advances monotonically. */
  g_mock_efi_time.Year = 2026u;
  g_mock_efi_time.Month = 11u;
  g_mock_efi_time.Day = 30u;
  g_mock_efi_time.Hour = 5u;
  g_mock_efi_time.Minute = 15u;
  g_mock_efi_time.Second = 30u;
  g_mock_ticks = 1000ULL;
  rtc_sync_efi_time((uint64_t)(uintptr_t)&st);
  assert(g_rtc_efi_base_unix != 0ULL);

  memset(&tm, 0, sizeof(tm));
  rtc_read(&tm);
  assert(tm.year == 2026u && tm.month == 11u && tm.day == 30u);
  assert(tm.hour == 5u && tm.minute == 15u && tm.second == 30u);

  /* Advance 95 seconds (9500 ticks @ 100 Hz) -> 05:17:05 without ISA CMOS I/O. */
  g_mock_ticks = 1000ULL + 9500ULL;
  memset(&tm, 0, sizeof(tm));
  rtc_read(&tm);
  assert(tm.year == 2026u && tm.month == 11u && tm.day == 30u);
  assert(tm.hour == 5u && tm.minute == 17u && tm.second == 5u);

  printf("[tests] rtc OK\n");
  return 0;
}

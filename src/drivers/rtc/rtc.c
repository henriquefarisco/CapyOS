#include "drivers/rtc/rtc.h"
#include "arch/x86_64/timebase.h"
#include "drivers/efi/efi_console.h"
#include <stddef.h>

#define CMOS_ADDR 0x70
#define CMOS_DATA 0x71
#define RTC_FALLBACK_EPOCH_2026 1795824000ULL /* 2026-11-28 00:00:00 UTC */

static uint64_t g_rtc_efi_base_unix = 0ULL;
static uint64_t g_rtc_efi_base_ticks = 0ULL;

typedef struct {
  uint16_t Year;
  uint8_t Month;
  uint8_t Day;
  uint8_t Hour;
  uint8_t Minute;
  uint8_t Second;
  uint8_t Pad1;
  uint32_t Nanosecond;
  int16_t TimeZone;
  uint8_t Daylight;
  uint8_t Pad2;
} EFI_TIME_K;

typedef EFI_STATUS_K(EFIAPI *efi_get_time_fn_k)(EFI_TIME_K *Time,
                                                void *Capabilities);

typedef struct {
  uint8_t Hdr[24];
  efi_get_time_fn_k GetTime;
} EFI_RUNTIME_SERVICES_TIME_K;

static uint64_t rtc_calendar_to_unix(uint16_t year, uint8_t month, uint8_t day,
                                     uint8_t hour, uint8_t minute,
                                     uint8_t second) {
  uint32_t y = year;
  uint32_t m = month;
  uint32_t d = day;
  if (m <= 2u) {
    y -= 1u;
    m += 12u;
  }
  uint64_t days = 365ULL * y + y / 4ULL - y / 100ULL + y / 400ULL +
                  (153ULL * (m - 3u) + 2ULL) / 5ULL + d - 719469ULL;
  return days * 86400ULL + (uint64_t)hour * 3600ULL +
         (uint64_t)minute * 60ULL + (uint64_t)second;
}

static void rtc_unix_to_calendar(uint64_t unix_sec, struct rtc_time *out) {
  uint64_t z = (unix_sec / 86400ULL) + 719468ULL;
  uint64_t era = z / 146097ULL;
  uint64_t doe = z - era * 146097ULL;
  uint64_t yoe = (doe - doe / 1460ULL + doe / 36524ULL - doe / 146096ULL) / 365ULL;
  uint64_t y = yoe + era * 400ULL;
  uint64_t doy = doe - (365ULL * yoe + yoe / 4ULL - yoe / 100ULL);
  uint64_t mp = (5ULL * doy + 2ULL) / 153ULL;
  uint64_t d = doy - (153ULL * mp + 2ULL) / 5ULL + 1ULL;
  uint64_t m = (mp < 10ULL) ? (mp + 3ULL) : (mp - 9ULL);
  uint64_t day_sec = unix_sec % 86400ULL;

  if (m <= 2ULL) {
    y += 1ULL;
  }
  out->year = (uint16_t)y;
  out->month = (uint8_t)m;
  out->day = (uint8_t)d;
  out->hour = (uint8_t)(day_sec / 3600ULL);
  out->minute = (uint8_t)((day_sec % 3600ULL) / 60ULL);
  out->second = (uint8_t)(day_sec % 60ULL);
  out->weekday = 0u;
}

static uint64_t rtc_fallback_unix_now(void) {
  uint64_t now_ticks = x64_timebase_ticks_100hz();
  uint64_t base = g_rtc_efi_base_unix ? g_rtc_efi_base_unix
                                      : RTC_FALLBACK_EPOCH_2026;
  uint64_t elapsed_ticks =
      (g_rtc_efi_base_unix && now_ticks >= g_rtc_efi_base_ticks)
          ? (now_ticks - g_rtc_efi_base_ticks)
          : (g_rtc_efi_base_unix ? 0ULL : now_ticks);
  return base + (elapsed_ticks / 100ULL);
}

static inline void outb_rtc(uint16_t port, uint8_t val) {
  __asm__ volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}

static inline uint8_t inb_rtc(uint16_t port) {
  uint8_t ret;
  __asm__ volatile("inb %1, %0" : "=a"(ret) : "Nd"(port));
  return ret;
}

static uint8_t cmos_read(uint8_t reg) {
  outb_rtc(CMOS_ADDR, reg);
  return inb_rtc(CMOS_DATA);
}

static int cmos_updating(void) {
  outb_rtc(CMOS_ADDR, 0x0A);
  return (inb_rtc(CMOS_DATA) & 0x80) ? 1 : 0;
}

static uint8_t bcd_to_bin(uint8_t bcd) {
  return (uint8_t)((bcd & 0x0F) + ((bcd >> 4) * 10));
}

static void rtc_fill_fallback(struct rtc_time *out) {
  rtc_unix_to_calendar(rtc_fallback_unix_now(), out);
}

void rtc_sync_efi_time(uint64_t efi_system_table) {
#if defined(__x86_64__) && !defined(UNIT_TEST)
  EFI_SYSTEM_TABLE_K *st = (EFI_SYSTEM_TABLE_K *)(uintptr_t)efi_system_table;
  EFI_RUNTIME_SERVICES_TIME_K *rt = NULL;
  EFI_TIME_K t;
  EFI_STATUS_K status;

  if (!st || !st->RuntimeServices) {
    return;
  }
  rt = (EFI_RUNTIME_SERVICES_TIME_K *)(uintptr_t)st->RuntimeServices;
  if (!rt->GetTime) {
    return;
  }
  for (size_t i = 0; i < sizeof(t); ++i) {
    ((uint8_t *)&t)[i] = 0u;
  }
  status = rt->GetTime(&t, NULL);
  if ((status & EFI_ERROR_BIT_K) != 0ULL) {
    return;
  }
  if (t.Year < 2024u || t.Year > 2099u || t.Month < 1u || t.Month > 12u ||
      t.Day < 1u || t.Day > 31u || t.Hour > 23u || t.Minute > 59u ||
      t.Second > 60u) {
    return;
  }
  g_rtc_efi_base_unix = rtc_calendar_to_unix(
      t.Year, t.Month, t.Day, t.Hour, t.Minute, t.Second <= 59u ? t.Second : 59u);
  g_rtc_efi_base_ticks = x64_timebase_ticks_100hz();
#else
  (void)efi_system_table;
#endif
}

void rtc_init(void) {
  /* RTC is accessed via CMOS when present, or UEFI/monotonic fallback on Gen2. */
}

static int rtc_sample(struct rtc_time *out, int wait) {
  if (!out) return 0;

  if (g_rtc_efi_base_unix != 0ULL) {
    rtc_fill_fallback(out);
    return 1;
  }

  uint8_t regA = cmos_read(0x0A);
  uint8_t regB = cmos_read(0x0B);
  if (regA == 0xFFu && regB == 0xFFu) {
    rtc_fill_fallback(out);
    return 1;
  }

  if (!wait && (regA & 0x80u)) return 0;
  for (uint32_t spin = 0; wait && spin < 100000u && cmos_updating(); ++spin) {
    __asm__ volatile("pause");
  }

  uint8_t sec  = cmos_read(0x00);
  uint8_t min  = cmos_read(0x02);
  uint8_t hour = cmos_read(0x04);
  uint8_t day  = cmos_read(0x07);
  uint8_t mon  = cmos_read(0x08);
  uint8_t year = cmos_read(0x09);
  uint8_t century = cmos_read(0x32);
  regB = cmos_read(0x0B);

  if (!wait && (cmos_updating() || cmos_read(0x00) != sec)) return 0;

  uint8_t pm = (uint8_t)(hour & 0x80u);
  if (!(regB & 0x04)) {
    sec  = bcd_to_bin(sec);
    min  = bcd_to_bin(min);
    hour = bcd_to_bin((uint8_t)(hour & 0x7Fu));
    day  = bcd_to_bin(day);
    mon  = bcd_to_bin(mon);
    year = bcd_to_bin(year);
    if (century != 0x00u && century != 0xFFu) {
      century = bcd_to_bin(century);
    } else {
      century = 0u;
    }
  } else {
    hour = (uint8_t)(hour & 0x7Fu);
  }

  if (!(regB & 0x02)) {
    if (hour == 12u) {
      hour = 0u;
    }
    if (pm) {
      hour = (uint8_t)((hour + 12u) % 24u);
    }
  }

  if (century < 20u || century > 29u) {
    century = 20u;
  }

  uint16_t full_year = (uint16_t)(century * 100u + year);
  if (mon < 1u || mon > 12u || day < 1u || day > 31u || hour > 23u ||
      min > 59u || sec > 59u || full_year < 2020u || full_year > 2099u) {
    rtc_fill_fallback(out);
    return 1;
  }

  out->second = sec;
  out->minute = min;
  out->hour = hour;
  out->day = day;
  out->month = mon;
  out->year = full_year;
  out->weekday = 0;
  return 1;
}

int rtc_try_read(struct rtc_time *out) {
  return rtc_sample(out, 0);
}

void rtc_read(struct rtc_time *out) {
  (void)rtc_sample(out, 1);
}

uint64_t rtc_unix_timestamp(void) {
  struct rtc_time t;
  rtc_read(&t);

  uint32_t y = t.year;
  uint32_t m = t.month;
  uint32_t d = t.day;

  if (y < 1970u || m < 1u || m > 12u || d < 1u || d > 31u) {
    return rtc_fallback_unix_now();
  }
  return rtc_calendar_to_unix((uint16_t)y, (uint8_t)m, (uint8_t)d, t.hour,
                              t.minute, t.second);
}

void rtc_format_time(const struct rtc_time *t, char *buf, int buf_size) {
  if (!t || !buf || buf_size < 9) return;
  buf[0] = '0' + (t->hour / 10);
  buf[1] = '0' + (t->hour % 10);
  buf[2] = ':';
  buf[3] = '0' + (t->minute / 10);
  buf[4] = '0' + (t->minute % 10);
  buf[5] = ':';
  buf[6] = '0' + (t->second / 10);
  buf[7] = '0' + (t->second % 10);
  buf[8] = '\0';
}

void rtc_format_date(const struct rtc_time *t, char *buf, int buf_size) {
  if (!t || !buf || buf_size < 11) return;
  uint16_t y = t->year;
  buf[0] = '0' + (char)(y / 1000);
  buf[1] = '0' + (char)((y / 100) % 10);
  buf[2] = '0' + (char)((y / 10) % 10);
  buf[3] = '0' + (char)(y % 10);
  buf[4] = '-';
  buf[5] = '0' + (t->month / 10);
  buf[6] = '0' + (t->month % 10);
  buf[7] = '-';
  buf[8] = '0' + (t->day / 10);
  buf[9] = '0' + (t->day % 10);
  buf[10] = '\0';
}

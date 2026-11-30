#include <stdio.h>

#include "../../src/drivers/hyperv/internal/vmbus_mouse_protocol.h"

static int failures = 0;

static void fail(const char *msg) {
  printf("[vmbus_mouse_protocol] FAIL: %s\n", msg);
  failures++;
}

static void test_relative_report(void) {
  uint8_t raw[4] = {0x03u, 0x05u, 0xFEu, 0x01u};
  struct hyperv_mouse_report report;

  if (hyperv_mouse_parse_hid_report(raw, sizeof(raw), &report) != 1) {
    fail("relative report must parse");
    return;
  }
  if (report.absolute || report.buttons != 0x03u || report.dx != 5 ||
      report.dy != -2 || report.dz != 1) {
    fail("relative report fields drifted");
  }
}

static void test_absolute_button_and_wheel(void) {
  uint8_t raw[7] = {0x01u, 0x34u, 0x12u, 0x78u, 0x56u, 0xFFu, 0xFFu};
  struct hyperv_mouse_report report;

  if (hyperv_mouse_parse_hid_report(raw, sizeof(raw), &report) != 1) {
    fail("absolute report must parse");
    return;
  }
  if (!report.absolute || report.buttons != 0x01u || report.abs_x != 0x1234u ||
      report.abs_y != 0x5678u || report.dz != -1) {
    fail("absolute report fields drifted");
  }
}

static void test_device_report_id(void) {
  uint8_t info[45] = {0};
  info[32] = 9u;
  info[33] = 0x21u;
  info[37] = 1u;
  info[38] = 0x22u;
  info[39] = 4u;
  info[41] = 0x05u;
  info[42] = 0x01u;
  info[43] = 0x85u;
  info[44] = 3u;
  uint8_t id = 0u;
  if (!hyperv_mouse_device_info(info, sizeof(info), &id) || id != 3u)
    fail("report ID must come from a HID global item");
  if (hyperv_mouse_device_info(info, sizeof(info) - 1u, &id))
    fail("truncated device info accepted");
  info[39] = 3u;
  if (hyperv_mouse_device_info(info, sizeof(info), &id))
    fail("truncated HID item accepted");
  info[39] = 2u;
  if (!hyperv_mouse_device_info(info, sizeof(info), &id) || id != 0u)
    fail("unnumbered report must preserve button byte");
}

static void test_short_report_rejected(void) {
  uint8_t raw[2] = {0x01u, 0x02u};
  struct hyperv_mouse_report report;

  if (hyperv_mouse_parse_hid_report(raw, sizeof(raw), &report) != 0) {
    fail("short report must be rejected");
  }
}

int run_vmbus_mouse_protocol_tests(void) {
  failures = 0;
  test_relative_report();
  test_absolute_button_and_wheel();
  test_short_report_rejected();
  test_device_report_id();
  if (failures == 0) printf("[tests] vmbus_mouse_protocol OK\n");
  return failures;
}

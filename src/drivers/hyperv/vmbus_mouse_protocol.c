#include "internal/vmbus_mouse_protocol.h"

/* The device attributes precede a HID descriptor and its report descriptor. */
int hyperv_mouse_device_info(const uint8_t *data, uint32_t len, uint8_t *report_id) {
  if (!data || !report_id || len < 41u) return 0;
  const uint8_t *hid = data + 32u;
  if (hid[0] < 9u || hid[0] > len - 32u || hid[1] != 0x21u ||
      hid[5] != 1u || hid[6] != 0x22u) return 0;
  uint32_t size = (uint32_t)hid[7] | ((uint32_t)hid[8] << 8);
  if (!size || size > len - 32u - hid[0]) return 0;
  const uint8_t *desc = hid + hid[0];
  uint8_t id = 0;
  for (uint32_t pos = 0; pos < size;) {
    uint8_t tag = desc[pos++];
    uint32_t n = tag & 3u;
    if (n == 3u) n = 4u;
    if (tag == 0xfeu || n > size - pos) return 0;
    if (tag == 0x85u) {
      if (!desc[pos] || (id && id != desc[pos])) return 0;
      id = desc[pos];
    }
    pos += n;
  }
  *report_id = id;
  return 1;
}

static void mouse_report_zero(struct hyperv_mouse_report *out) {
  uint8_t *p = (uint8_t *)out;
  if (!p) return;
  for (uint32_t i = 0; i < (uint32_t)sizeof(*out); ++i) p[i] = 0;
}

int hyperv_mouse_parse_hid_report(const void *report, uint32_t report_len,
                                  struct hyperv_mouse_report *out) {
  const uint8_t *buf = (const uint8_t *)report;

  if (!buf || !out) return 0;
  mouse_report_zero(out);
  /* SynthHID uses a button byte, two little-endian absolute axes and
   * optionally an 8- or 16-bit wheel. A declared report ID is stripped by
   * the channel before decoding; a left press is also byte value 1. */
  if (report_len >= 5u && report_len <= 7u) {
    out->absolute = 1u;
    out->buttons = buf[0] & 0x07u;
    out->abs_x = (uint16_t)buf[1] | ((uint16_t)buf[2] << 8);
    out->abs_y = (uint16_t)buf[3] | ((uint16_t)buf[4] << 8);
    if (report_len == 7u) {
      int wheel = (int16_t)((uint16_t)buf[5] | ((uint16_t)buf[6] << 8));
      out->dz = wheel > 127 ? 127 : wheel < -128 ? -128 : (int8_t)wheel;
    } else if (report_len == 6u) {
      out->dz = (int8_t)buf[5];
    }
    return 1;
  }
  if (report_len == 3u || report_len == 4u) {
    out->buttons = buf[0] & 0x07u;
    out->dx = (int16_t)(int8_t)buf[1];
    out->dy = (int16_t)(int8_t)buf[2];
    out->dz = report_len >= 4u ? (int8_t)buf[3] : 0;
    return 1;
  }
  return 0;
}

#include "../internal/stack_utils.h"

#include <stddef.h>
#include <stdint.h>

void net_stack_mem_zero(void *ptr, size_t len) {
  if (ptr && len) __builtin_memset(ptr, 0, len);
}

void net_stack_mem_copy(void *dst, const void *src, size_t len) {
  if (dst && src && len) __builtin_memcpy(dst, src, len);
}

uint16_t net_stack_htons16(uint16_t v) {
  return (uint16_t)((v << 8) | (v >> 8));
}

uint32_t net_stack_htonl32(uint32_t v) {
  return ((v & 0x000000FFu) << 24) | ((v & 0x0000FF00u) << 8) |
         ((v & 0x00FF0000u) >> 8) | ((v & 0xFF000000u) >> 24);
}

uint16_t net_stack_ntohs16(uint16_t v) { return net_stack_htons16(v); }

uint32_t net_stack_ntohl32(uint32_t v) { return net_stack_htonl32(v); }

uint16_t net_stack_checksum16(const uint8_t *data, size_t len) {
  uint64_t sum = 0;
  while (len >= 8) {
    uint64_t w = 0;
    __builtin_memcpy(&w, data, 8);
    sum += w;
    if (sum < w) sum++;
    data += 8;
    len -= 8;
  }
  while (len >= 4) {
    uint32_t w = 0;
    __builtin_memcpy(&w, data, 4);
    sum += w;
    if (sum < w) sum++;
    data += 4;
    len -= 4;
  }
  while (len >= 2) {
    uint16_t w = 0;
    __builtin_memcpy(&w, data, 2);
    sum += w;
    if (sum < w) sum++;
    data += 2;
    len -= 2;
  }
  if (len) {
    uint16_t tail = (uint16_t)data[0];
    sum += tail;
    if (sum < tail) sum++;
  }
  while (sum >> 16) {
    sum = (sum & 0xFFFFu) + (sum >> 16);
  }
  return (uint16_t)(~net_stack_ntohs16((uint16_t)sum));
}

static void (*g_net_yield_hook)(void) = (void *)0;

/* The architecture timer is linked by production kernels. Keep it weak so
 * host-side protocol tests can link the network core without an x86 timer. */
extern uint64_t pit_ticks(void) __attribute__((weak));
extern void x64_timebase_wait_us(uint64_t microseconds) __attribute__((weak));

void net_stack_set_yield_hook(void (*hook)(void)) {
  g_net_yield_hook = hook;
}

uint64_t net_stack_clock_ticks_100hz(void) {
  if (pit_ticks) {
    return pit_ticks();
  }
  return UINT64_MAX;
}

void net_stack_delay_us(uint64_t us) {
  if (us >= 50ULL && g_net_yield_hook) {
    g_net_yield_hook();
  }
  if (x64_timebase_wait_us) {
    x64_timebase_wait_us(us);
    return;
  }
  uint64_t loops = us * 6ULL;
  if (loops == 0ULL) loops = 60ULL;
  for (volatile uint64_t i = 0; i < loops; ++i) {
    __asm__ volatile("pause");
  }
}

void net_stack_delay_approx_1ms(void) {
  net_stack_delay_us(1000ULL);
}

void net_ipv4_format(uint32_t ip, char out[16]) {
  if (!out) {
    return;
  }
  {
    uint8_t a = (uint8_t)((ip >> 24) & 0xFFu);
    uint8_t b = (uint8_t)((ip >> 16) & 0xFFu);
    uint8_t c = (uint8_t)((ip >> 8) & 0xFFu);
    uint8_t d = (uint8_t)(ip & 0xFFu);
    char *p = out;
    uint8_t octets[4] = {a, b, c, d};
    for (uint32_t i = 0; i < 4; ++i) {
      uint8_t v = octets[i];
      if (v >= 100u) {
        *p++ = (char)('0' + (v / 100u));
        v %= 100u;
        *p++ = (char)('0' + (v / 10u));
        *p++ = (char)('0' + (v % 10u));
      } else if (v >= 10u) {
        *p++ = (char)('0' + (v / 10u));
        *p++ = (char)('0' + (v % 10u));
      } else {
        *p++ = (char)('0' + v);
      }
      if (i != 3u) {
        *p++ = '.';
      }
    }
    *p = '\0';
  }
}

/* serial_com1.c: COM1 serial UART driver for debug output and input fallback.
 * Hyper-V Gen 2 has no PS/2 so serial is the primary fallback input.
 * Originally drivers/serial/com1.c; renamed to dodge the reserved DOS
 * device name "COM1" that mangled the file on macOS exFAT volumes. */
#include "drivers/serial/serial_com1.h"
#include "drivers/io.h"

#define COM1_PORT 0x3F8
#define COM1_TX_MAX_SPINS 4096u

static int g_com1_absent = 0;
static int g_com1_tx_stalled = 0;

void com1_init(void) {
  uint8_t lsr = inb(COM1_PORT + 5);
  g_com1_tx_stalled = 0;
  if (lsr == 0xFFu) {
    g_com1_absent = 1;
    return;
  }
  g_com1_absent = 0;
  outb(COM1_PORT + 1, 0x00); /* Disable interrupts */
  outb(COM1_PORT + 3, 0x80); /* Enable DLAB (set baud rate divisor) */
  outb(COM1_PORT + 0, 0x03); /* Divisor lo: 38400 baud */
  outb(COM1_PORT + 1, 0x00); /* Divisor hi */
  outb(COM1_PORT + 3, 0x03); /* 8 bits, no parity, one stop bit */
  outb(COM1_PORT + 2, 0xC7); /* Enable FIFO, clear, 14-byte threshold */
  outb(COM1_PORT + 4, 0x0B); /* IRQs enabled, RTS/DSR set */
}

void com1_putc(char c) {
  uint8_t lsr = 0;
  if (g_com1_absent) {
    return;
  }
  lsr = inb(COM1_PORT + 5);
  if (lsr == 0xFFu) {
    g_com1_absent = 1;
    return;
  }
  if (lsr & 0x20u) {
    g_com1_tx_stalled = 0;
    outb(COM1_PORT, (unsigned char)c);
    return;
  }
  if (g_com1_tx_stalled) {
    return;
  }
  for (unsigned spin = 0; spin < COM1_TX_MAX_SPINS; ++spin) {
    lsr = inb(COM1_PORT + 5);
    if (lsr == 0xFFu) {
      g_com1_absent = 1;
      return;
    }
    if (lsr & 0x20u) {
      outb(COM1_PORT, (unsigned char)c);
      return;
    }
    __asm__ volatile("pause");
  }
  g_com1_tx_stalled = 1;
}

void com1_puts(const char *s) {
  if (!s || g_com1_absent) return;
  while (*s) {
    if (*s == '\n')
      com1_putc('\r');
    com1_putc(*s++);
  }
}

int com1_data_ready(void) {
  uint8_t lsr = 0;
  if (g_com1_absent) {
    return 0;
  }
  lsr = inb(COM1_PORT + 5);
  if (lsr == 0xFFu) {
    g_com1_absent = 1;
    return 0;
  }
  return (lsr & 0x01u) ? 1 : 0;
}

char com1_getc(void) {
  if (g_com1_absent) {
    return 0;
  }
  return (char)inb(COM1_PORT);
}

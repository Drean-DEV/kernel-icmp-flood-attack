#include "serial.h"
#include "io.h"
#include "string.h"
#include <stdarg.h>

#define COM1_PORT 0x3F8

static bool g_serial_present = false;

void serial_init(void) {
    /* Probe 16550A scratch register to avoid I/O stalls on laptops without COM1 */
    outb(COM1_PORT + 7, 0x5AU);
    if (inb(COM1_PORT + 7) != 0x5AU) {
        g_serial_present = false;
        return;
    }
    outb(COM1_PORT + 7, 0xA5U);
    if (inb(COM1_PORT + 7) != 0xA5U) {
        g_serial_present = false;
        return;
    }

    g_serial_present = true;
    outb(COM1_PORT + 1, 0x00); /* Disable all interrupts */
    outb(COM1_PORT + 3, 0x80); /* Enable DLAB (set baud rate divisor) */
    outb(COM1_PORT + 0, 0x01); /* 115200 baud (divisor 1 low) */
    outb(COM1_PORT + 1, 0x00); /* divisor high */
    outb(COM1_PORT + 3, 0x03); /* 8 bits, no parity, one stop bit */
    outb(COM1_PORT + 2, 0xC7); /* Enable FIFO, clear, 14-byte threshold */
    outb(COM1_PORT + 4, 0x0B); /* IRQs enabled, RTS/DSR set */
}

static bool serial_tx_empty(void) {
    return (inb(COM1_PORT + 5) & 0x20) != 0;
}

void serial_putc(char c) {
    if (!g_serial_present) {
        return;
    }
    if (c == '\n') {
        serial_putc('\r');
    }
    uint32_t spin = 2000;
    while (!serial_tx_empty() && --spin) {
        cpu_pause();
    }
    outb(COM1_PORT, (uint8_t)c);
}

void serial_puts(const char *s) {
    while (s && *s) {
        serial_putc(*s++);
    }
}

void serial_printf(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    serial_puts(buf);
}

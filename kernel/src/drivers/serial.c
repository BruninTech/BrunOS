#include "drivers/serial.h"

#include <stdbool.h>
#include <stddef.h>
#include "arch/io.h"
#include "arch/spinlock.h"

#define COM1_PORT        0x3F8
#define SERIAL_TX_LIMIT  50000u

static spinlock_t g_serial_lock = SPINLOCK_INIT;
static bool g_serial_present = false;

void serial_init(void) {
    /* Probe scratch register to detect whether a real 16550 UART exists at COM1. */
    uint8_t lsr = inb(COM1_PORT + 5);
    if (lsr == 0xFFu) {
        g_serial_present = false;
        return;
    }
    outb(COM1_PORT + 7, 0xA5u);
    if (inb(COM1_PORT + 7) != 0xA5u) {
        g_serial_present = false;
        return;
    }
    outb(COM1_PORT + 7, 0x5Au);
    if (inb(COM1_PORT + 7) != 0x5Au) {
        g_serial_present = false;
        return;
    }

    outb(COM1_PORT + 1, 0x00); /* Disable interrupts */
    outb(COM1_PORT + 3, 0x80); /* Enable DLAB (set baud rate divisor) */
    outb(COM1_PORT + 0, 0x01); /* Divisor low byte = 1 (115200 baud) */
    outb(COM1_PORT + 1, 0x00); /* Divisor high byte = 0 */
    outb(COM1_PORT + 3, 0x03); /* 8 bits, no parity, 1 stop bit (8N1) */
    outb(COM1_PORT + 2, 0xC7); /* Enable FIFO, clear them, 14-byte threshold */
    outb(COM1_PORT + 4, 0x0B); /* IRQs enabled, RTS/DSR set */
    outb(COM1_PORT + 4, 0x0F); /* Normal operation mode */
    g_serial_present = true;
}

static int serial_tx_empty(void) {
    return inb(COM1_PORT + 5) & 0x20;
}

static void serial_write_raw(char c) {
    if (!g_serial_present) {
        return;
    }
    for (uint32_t i = 0; i < SERIAL_TX_LIMIT; i++) {
        if (serial_tx_empty()) {
            outb(COM1_PORT, (uint8_t)c);
            return;
        }
        __asm__ volatile("pause");
    }
}

void serial_putc(char c) {
    if (!g_serial_present) return;
    uint64_t flags = spin_lock_irqsave(&g_serial_lock);
    if (c == '\n') {
        serial_write_raw('\r');
    }
    serial_write_raw(c);
    spin_unlock_irqrestore(&g_serial_lock, flags);
}

void serial_puts(const char *s) {
    if (!g_serial_present || s == NULL) return;
    uint64_t flags = spin_lock_irqsave(&g_serial_lock);
    while (*s != '\0') {
        char c = *s++;
        if (c == '\n') {
            serial_write_raw('\r');
        }
        serial_write_raw(c);
    }
    spin_unlock_irqrestore(&g_serial_lock, flags);
}

void serial_force_unlock(void) {
    spin_force_unlock(&g_serial_lock);
}

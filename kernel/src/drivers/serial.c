#include "drivers/serial.h"

#include "arch/io.h"
#include "arch/spinlock.h"

#define COM1_PORT 0x3F8

static spinlock_t g_serial_lock = SPINLOCK_INIT;

void serial_init(void) {
    outb(COM1_PORT + 1, 0x00); /* Disable interrupts */
    outb(COM1_PORT + 3, 0x80); /* Enable DLAB (set baud rate divisor) */
    outb(COM1_PORT + 0, 0x01); /* Divisor low byte = 1 (115200 baud) */
    outb(COM1_PORT + 1, 0x00); /* Divisor high byte = 0 */
    outb(COM1_PORT + 3, 0x03); /* 8 bits, no parity, 1 stop bit (8N1) */
    outb(COM1_PORT + 2, 0xC7); /* Enable FIFO, clear them, 14-byte threshold */
    outb(COM1_PORT + 4, 0x0B); /* IRQs enabled, RTS/DSR set */
    outb(COM1_PORT + 4, 0x0F); /* Normal operation mode */
}

static int serial_tx_empty(void) {
    return inb(COM1_PORT + 5) & 0x20;
}

static void serial_write_raw(char c) {
    while (!serial_tx_empty()) {
        __asm__ volatile("pause");
    }
    outb(COM1_PORT, (uint8_t)c);
}

void serial_putc(char c) {
    uint64_t flags = spin_lock_irqsave(&g_serial_lock);
    if (c == '\n') {
        serial_write_raw('\r');
    }
    serial_write_raw(c);
    spin_unlock_irqrestore(&g_serial_lock, flags);
}

void serial_puts(const char *s) {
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

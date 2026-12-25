#include "drivers/pit.h"

#include "arch/io.h"
#include "drivers/pic.h"

#define PIT_BASE_FREQ 1193182UL
#define PIT_CH0_DATA  0x40
#define PIT_CMD       0x43

static volatile uint64_t g_ticks = 0;
static uint32_t g_freq_hz = 1000;
static uint32_t g_divisor = 1193;

static void pit_irq_handler(struct interrupt_frame *frame) {
    (void)frame;
    g_ticks++;
}

void pit_init(uint32_t freq_hz) {
    if (freq_hz < 19 || freq_hz > 10000) {
        freq_hz = 1000;
    }
    g_freq_hz = freq_hz;
    g_divisor = (uint32_t)(PIT_BASE_FREQ / freq_hz);
    g_ticks = 0;

    /* Channel 0, lobyte/hibyte access, Mode 2 (rate generator), binary */
    outb(PIT_CMD, 0x34);
    outb(PIT_CH0_DATA, (uint8_t)(g_divisor & 0xFF));
    io_wait();
    outb(PIT_CH0_DATA, (uint8_t)((g_divisor >> 8) & 0xFF));

    pic_register_irq(0, pit_irq_handler);
    pic_unmask_irq(0);
}

uint64_t pit_ticks(void) {
    return g_ticks;
}

uint64_t pit_uptime_ms(void) {
    uint64_t t = g_ticks;
    if (g_freq_hz == 1000) {
        return t;
    }
    return (t * 1000ULL) / g_freq_hz;
}

uint32_t pit_frequency(void) {
    return g_freq_hz;
}

uint32_t pit_divisor(void) {
    return g_divisor;
}

void pit_sleep_ms(uint64_t ms) {
    uint64_t target = pit_uptime_ms() + ms;
    while (pit_uptime_ms() < target) {
        __asm__ volatile("hlt");
    }
}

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
    io_wait();
    outb(PIT_CH0_DATA, (uint8_t)(g_divisor & 0xFF));
    io_wait();
    outb(PIT_CH0_DATA, (uint8_t)((g_divisor >> 8) & 0xFF));
    io_wait();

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

void pit_delay_us_poll(uint32_t us) {
    /* Port 0x80 io_wait() takes ~1 us on real PC hardware and QEMU.
     * Bounded iteration avoids hanging if PIT counter isn't running. */
    for (uint32_t i = 0; i < us; i++) {
        io_wait();
    }
}

void pit_delay_ms_poll(uint32_t ms) {
    for (uint32_t m = 0; m < ms; m++) {
        /* If IRQs are already ticking, prefer real millisecond progression. */
        uint64_t t0 = g_ticks;
        uint64_t rflags;
        __asm__ volatile("pushfq; pop %0" : "=r"(rflags));
        if ((rflags & (1ULL << 9)) != 0) {
            uint64_t target = pit_uptime_ms() + 1ULL;
            uint32_t guard = 0;
            while (pit_uptime_ms() < target && guard < 2000u) {
                io_wait();
                guard++;
            }
            if (g_ticks != t0) {
                continue;
            }
        }
        pit_delay_us_poll(1000u);
    }
}

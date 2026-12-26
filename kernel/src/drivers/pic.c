#include "drivers/pic.h"

#include <stdbool.h>
#include <stddef.h>
#include "arch/io.h"
#include "drivers/serial.h"
#include "lib/kprintf.h"
#include "proc/sched.h"

#define PIC1_CMD  0x20
#define PIC1_DATA 0x21
#define PIC2_CMD  0xA0
#define PIC2_DATA 0xA1

#define PIC_EOI       0x20
#define PIC_READ_IRR  0x0A
#define PIC_READ_ISR  0x0B

#define ICW1_INIT 0x10
#define ICW1_ICW4 0x01
#define ICW4_8086 0x01

#define IA32_APIC_BASE_MSR 0x1B
#define APIC_BASE_X2APIC   (1ULL << 10)
#define APIC_BASE_ENABLE   (1ULL << 11)

static isr_handler_t g_irq_handlers[16];
static volatile uint64_t g_spurious_irq7 = 0;
static volatile uint64_t g_spurious_irq15 = 0;

static void disable_lapic_for_pic(void) {
    if (!cpuid_has_apic()) {
        return;
    }

    uint64_t apic_base = rdmsr(IA32_APIC_BASE_MSR);
    if (apic_base & APIC_BASE_ENABLE) {
        uint64_t updated = apic_base & ~(APIC_BASE_X2APIC | APIC_BASE_ENABLE);
        wrmsr(IA32_APIC_BASE_MSR, updated);
        char msg[96];
        ksnprintf(msg, sizeof(msg),
                  "[PIC] Disabled LAPIC (IA32_APIC_BASE 0x%016lx -> 0x%016lx)\n",
                  apic_base, updated);
        serial_puts(msg);
    }
}

void pic_send_eoi(uint8_t irq) {
    if (irq >= 8) {
        outb(PIC2_CMD, PIC_EOI);
    }
    outb(PIC1_CMD, PIC_EOI);
}

uint16_t pic_read_isr(void) {
    outb(PIC1_CMD, PIC_READ_ISR);
    outb(PIC2_CMD, PIC_READ_ISR);
    return (uint16_t)inb(PIC1_CMD) | ((uint16_t)inb(PIC2_CMD) << 8);
}

uint16_t pic_read_irr(void) {
    outb(PIC1_CMD, PIC_READ_IRR);
    outb(PIC2_CMD, PIC_READ_IRR);
    return (uint16_t)inb(PIC1_CMD) | ((uint16_t)inb(PIC2_CMD) << 8);
}

static bool pic_is_spurious(uint8_t irq) {
    if (irq == 7) {
        outb(PIC1_CMD, PIC_READ_ISR);
        if ((inb(PIC1_CMD) & 0x80) == 0) {
            g_spurious_irq7++;
            /* Do not send EOI for a spurious master IRQ7. */
            return true;
        }
    } else if (irq == 15) {
        outb(PIC2_CMD, PIC_READ_ISR);
        if ((inb(PIC2_CMD) & 0x80) == 0) {
            g_spurious_irq15++;
            /* Slave IRQ15 is spurious, but cascade IRQ2 reached the master. */
            outb(PIC1_CMD, PIC_EOI);
            return true;
        }
    }
    return false;
}

static void pic_irq_dispatch(struct interrupt_frame *frame) {
    uint8_t irq = (uint8_t)(frame->vector - PIC_MASTER_OFFSET);
    if (irq >= 16) {
        return;
    }

    if ((irq == 7 || irq == 15) && pic_is_spurious(irq)) {
        return;
    }

    if (g_irq_handlers[irq] != NULL) {
        g_irq_handlers[irq](frame);
    }

    /* Send EOI BEFORE calling sched_tick() so preempting inside IRQ0
     * never leaves PIC0 waiting for end-of-interrupt. */
    pic_send_eoi(irq);

    if (irq == 0) {
        sched_tick((frame->cs & 3u) == 3u);
    }
}

void pic_init(void) {
    for (int i = 0; i < 16; i++) {
        g_irq_handlers[i] = NULL;
    }
    g_spurious_irq7 = 0;
    g_spurious_irq15 = 0;

    /* Limine base rev 6 enables LAPIC with LINT0 masked; disable it for 8259A routing. */
    disable_lapic_for_pic();

    /* ICW1: start initialization in cascade mode with ICW4 */
    outb(PIC1_CMD, ICW1_INIT | ICW1_ICW4);
    io_wait();
    outb(PIC2_CMD, ICW1_INIT | ICW1_ICW4);
    io_wait();

    /* ICW2: vector offsets (IRQ0-7 -> 32-39, IRQ8-15 -> 40-47) */
    outb(PIC1_DATA, PIC_MASTER_OFFSET);
    io_wait();
    outb(PIC2_DATA, PIC_SLAVE_OFFSET);
    io_wait();

    /* ICW3: master has slave on IRQ2, slave cascade identity is 2 */
    outb(PIC1_DATA, 0x04);
    io_wait();
    outb(PIC2_DATA, 0x02);
    io_wait();

    /* ICW4: 8086/88 mode */
    outb(PIC1_DATA, ICW4_8086);
    io_wait();
    outb(PIC2_DATA, ICW4_8086);
    io_wait();

    /* Mask all IRQs until individual drivers unmask them. */
    outb(PIC1_DATA, 0xFF);
    io_wait();
    outb(PIC2_DATA, 0xFF);
    io_wait();

    for (uint8_t irq = 0; irq < 16; irq++) {
        idt_register_handler(IRQ_VECTOR(irq), pic_irq_dispatch);
    }
}

void pic_register_irq(uint8_t irq, isr_handler_t handler) {
    if (irq < 16) {
        g_irq_handlers[irq] = handler;
    }
}

void pic_mask_irq(uint8_t irq) {
    if (irq >= 16) {
        return;
    }
    uint16_t port = (irq < 8) ? PIC1_DATA : PIC2_DATA;
    uint8_t bit = (uint8_t)(irq & 7);
    uint8_t mask = inb(port);
    outb(port, (uint8_t)(mask | (1u << bit)));
}

void pic_unmask_irq(uint8_t irq) {
    if (irq >= 16) {
        return;
    }
    if (irq < 8) {
        uint8_t mask = inb(PIC1_DATA);
        outb(PIC1_DATA, (uint8_t)(mask & ~(1u << irq)));
    } else {
        uint8_t mask_master = inb(PIC1_DATA);
        outb(PIC1_DATA, (uint8_t)(mask_master & ~(1u << 2))); /* Enable cascade IRQ2 */
        uint8_t mask_slave = inb(PIC2_DATA);
        outb(PIC2_DATA, (uint8_t)(mask_slave & ~(1u << (irq - 8))));
    }
}

uint64_t pic_spurious_irq7_count(void) {
    return g_spurious_irq7;
}

uint64_t pic_spurious_irq15_count(void) {
    return g_spurious_irq15;
}

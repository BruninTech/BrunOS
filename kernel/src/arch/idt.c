#include "arch/idt.h"

#include <stddef.h>
#include "arch/gdt.h"
#include "arch/panic.h"
#include "lib/kprintf.h"
#include "lib/string.h"

struct idt_entry {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t  ist;
    uint8_t  type_attr;
    uint16_t offset_mid;
    uint32_t offset_high;
    uint32_t reserved;
} __attribute__((packed));

struct idt_ptr {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));

extern void *isr_stub_table[256];

static struct idt_entry g_idt[256] __attribute__((aligned(16)));
static isr_handler_t g_handlers[256];

static void idt_set_gate(uint8_t vector, uint64_t handler_addr, uint8_t ist, uint8_t type_attr) {
    g_idt[vector].offset_low  = (uint16_t)(handler_addr & 0xFFFF);
    g_idt[vector].selector    = GDT_KERNEL_CODE;
    g_idt[vector].ist         = (uint8_t)(ist & 0x07);
    g_idt[vector].type_attr   = type_attr;
    g_idt[vector].offset_mid  = (uint16_t)((handler_addr >> 16) & 0xFFFF);
    g_idt[vector].offset_high = (uint32_t)((handler_addr >> 32) & 0xFFFFFFFF);
    g_idt[vector].reserved    = 0;
}

void idt_register_handler(uint8_t vector, isr_handler_t handler) {
    g_handlers[vector] = handler;
}

void idt_init(void) {
    memset(g_idt, 0, sizeof(g_idt));
    memset(g_handlers, 0, sizeof(g_handlers));

    for (uint32_t i = 0; i < 256; i++) {
        uint8_t ist = (i == 8) ? 1 : 0; /* Use IST1 for Double Fault (#DF) */
        idt_set_gate((uint8_t)i, (uint64_t)(uintptr_t)isr_stub_table[i], ist, 0x8E);
    }

    struct idt_ptr idtr = {
        .limit = (uint16_t)(sizeof(g_idt) - 1),
        .base  = (uint64_t)&g_idt
    };

    __asm__ volatile("lidt %0" : : "m"(idtr));
}

void isr_dispatch(struct interrupt_frame *frame) {
    uint64_t vec = frame->vector;
    if (vec < 256 && g_handlers[vec] != NULL) {
        g_handlers[vec](frame);
        return;
    }

    if (vec < 32) {
        if ((frame->cs & 3u) == 3u) {
            user_handle_exception(frame);
            return;
        }
        panic_exception(frame);
        return;
    }

    static uint64_t unhandled_count = 0;
    if (unhandled_count < 8) {
        kprintf("[WARN] Unhandled interrupt vector %lu\n", vec);
    } else if (unhandled_count == 8) {
        kprintf("[WARN] Suppressing further unhandled interrupt warnings\n");
    }
    unhandled_count++;
}

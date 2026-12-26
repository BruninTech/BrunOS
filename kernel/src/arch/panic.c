#include "arch/panic.h"

#include <stddef.h>
#include <stdint.h>
#include "drivers/console.h"
#include "drivers/fb.h"
#include "drivers/serial.h"
#include "gui/compositor.h"
#include "lib/kprintf.h"
#include "proc/sched.h"

static volatile int g_in_panic = 0;

struct exception_info {
    const char *mnemonic;
    const char *name;
};

static const struct exception_info g_exceptions[32] = {
    { "#DE", "Divide Error" },
    { "#DB", "Debug" },
    { "NMI", "Non-Maskable Interrupt" },
    { "#BP", "Breakpoint" },
    { "#OF", "Overflow" },
    { "#BR", "BOUND Range Exceeded" },
    { "#UD", "Invalid Opcode" },
    { "#NM", "Device Not Available" },
    { "#DF", "Double Fault" },
    { "CSO", "Coprocessor Segment Overrun" },
    { "#TS", "Invalid TSS" },
    { "#NP", "Segment Not Present" },
    { "#SS", "Stack-Segment Fault" },
    { "#GP", "General Protection Fault" },
    { "#PF", "Page Fault" },
    { "RES", "Reserved Exception" },
    { "#MF", "x87 Floating-Point Error" },
    { "#AC", "Alignment Check" },
    { "#MC", "Machine Check" },
    { "#XM", "SIMD Floating-Point Exception" },
    { "#VE", "Virtualization Exception" },
    { "#CP", "Control Protection Exception" },
    { "RES", "Reserved Exception" },
    { "RES", "Reserved Exception" },
    { "RES", "Reserved Exception" },
    { "RES", "Reserved Exception" },
    { "RES", "Reserved Exception" },
    { "RES", "Reserved Exception" },
    { "#HV", "Hypervisor Injection Exception" },
    { "#VC", "VMM Communication Exception" },
    { "#SX", "Security Exception" },
    { "RES", "Reserved Exception" }
};

static uint64_t read_cr0(void) {
    uint64_t val;
    __asm__ volatile("mov %%cr0, %0" : "=r"(val));
    return val;
}

static uint64_t read_cr2(void) {
    uint64_t val;
    __asm__ volatile("mov %%cr2, %0" : "=r"(val));
    return val;
}

static uint64_t read_cr3(void) {
    uint64_t val;
    __asm__ volatile("mov %%cr3, %0" : "=r"(val));
    return val;
}

static uint64_t read_cr4(void) {
    uint64_t val;
    __asm__ volatile("mov %%cr4, %0" : "=r"(val));
    return val;
}

static void halt_forever(void) {
    for (;;) {
        __asm__ volatile("cli; hlt");
    }
}

static void draw_panic_banner(uint32_t *out_bg, uint32_t *out_fg,
                              uint32_t *out_accent, uint32_t *out_muted) {
    uint32_t bg     = fb_pack_rgb(0x00, 0x5A, 0x9E); /* Flat Windows 8.1 BSOD blue */
    uint32_t bar_bg = fb_pack_rgb(0x00, 0x42, 0x75);
    uint32_t accent = fb_pack_rgb(0x38, 0xBD, 0xF8);
    uint32_t white  = fb_pack_rgb(0xFF, 0xFF, 0xFF);
    uint32_t muted  = fb_pack_rgb(0xB3, 0xE5, 0xFC);

    if (fb_address() != NULL) {
        uint64_t w = fb_width();
        fb_clear(bg);
        fb_fill_rect(0, 0, w, 48, bar_bg);
        fb_fill_rect(0, 48, w, 2, accent);

        /* Original 4-tile geometric logo */
        uint64_t lx = 24;
        uint64_t ly = 12;
        fb_fill_rect(lx,      ly,      10, 10, white);
        fb_fill_rect(lx + 13, ly,      10, 10, muted);
        fb_fill_rect(lx,      ly + 13, 10, 10, accent);
        fb_fill_rect(lx + 13, ly + 13, 10, 10, white);

        fb_draw_string(58, 16, "BrunOS 64  |  KERNEL PANIC", white, bar_bg);
        console_init(24, 68, white, bg);
    }

    *out_bg = bg;
    *out_fg = white;
    *out_accent = accent;
    *out_muted = muted;
}

static void print_page_fault_details(uint64_t err, uint64_t cr2) {
    kprintf("Fault Addr : 0x%016lx (CR2)\n", cr2);
    kprintf("PF Details : %s, %s, %s",
            (err & (1ULL << 0)) ? "Protection violation" : "Non-present page",
            (err & (1ULL << 1)) ? "Write" : "Read",
            (err & (1ULL << 2)) ? "User" : "Supervisor");
    if (err & (1ULL << 3)) {
        kprintf(", Reserved bit");
    }
    if (err & (1ULL << 4)) {
        kprintf(", Instruction fetch");
    }
    kprintf("\n");
}

void panic_exception(const struct interrupt_frame *frame) {
    __asm__ volatile("cli");

    if (g_in_panic) {
        serial_puts("[FATAL] Recursive panic detected. Halting.\n");
        halt_forever();
    }
    g_in_panic = 1;
    kprintf_force_unlock();
    serial_force_unlock();
    console_force_unlock();
    gui_force_unlock();

    uint64_t cr0 = read_cr0();
    uint64_t cr2 = read_cr2();
    uint64_t cr3 = read_cr3();
    uint64_t cr4 = read_cr4();

    uint32_t bg, fg, accent, muted;
    draw_panic_banner(&bg, &fg, &accent, &muted);

    uint64_t vec = frame->vector;
    const char *mnemonic = (vec < 32) ? g_exceptions[vec].mnemonic : "INT";
    const char *name     = (vec < 32) ? g_exceptions[vec].name     : "Unknown Exception";

    kprintf("[PANIC] Exception #%lu: %s - %s\n", vec, mnemonic, name);
    console_set_color(muted, bg);
    kprintf("------------------------------------------------------------------------\n\n");

    console_set_color(fg, bg);
    kprintf("Error Code : 0x%016lx\n", frame->error_code);
    if (vec == 14) {
        print_page_fault_details(frame->error_code, cr2);
    }

    kprintf("\n");
    console_set_color(accent, bg);
    kprintf("CPU Registers\n");
    console_set_color(muted, bg);
    kprintf("------------------------------------------------------------------------\n");

    console_set_color(fg, bg);
    kprintf("RAX: 0x%016lx    RBX: 0x%016lx\n", frame->rax, frame->rbx);
    kprintf("RCX: 0x%016lx    RDX: 0x%016lx\n", frame->rcx, frame->rdx);
    kprintf("RSI: 0x%016lx    RDI: 0x%016lx\n", frame->rsi, frame->rdi);
    kprintf("RBP: 0x%016lx    RSP: 0x%016lx\n", frame->rbp, frame->rsp);
    kprintf("R8 : 0x%016lx    R9 : 0x%016lx\n", frame->r8,  frame->r9);
    kprintf("R10: 0x%016lx    R11: 0x%016lx\n", frame->r10, frame->r11);
    kprintf("R12: 0x%016lx    R13: 0x%016lx\n", frame->r12, frame->r13);
    kprintf("R14: 0x%016lx    R15: 0x%016lx\n", frame->r14, frame->r15);

    kprintf("\n");
    console_set_color(accent, bg);
    kprintf("Interrupt Frame & Control Registers\n");
    console_set_color(muted, bg);
    kprintf("------------------------------------------------------------------------\n");

    console_set_color(fg, bg);
    kprintf("RIP: 0x%016lx    RFL: 0x%016lx\n", frame->rip, frame->rflags);
    kprintf("CS : 0x%016lx    SS : 0x%016lx\n", frame->cs,  frame->ss);
    kprintf("CR0: 0x%016lx    CR2: 0x%016lx\n", cr0, cr2);
    kprintf("CR3: 0x%016lx    CR4: 0x%016lx\n", cr3, cr4);

    kprintf("\n");
    console_set_color(muted, bg);
    kprintf("System halted. Reboot or inspect serial log / GDB.\n");

    halt_forever();
}

void user_handle_exception(const struct interrupt_frame *frame) {
    uint64_t cr2 = read_cr2();
    uint64_t vec = frame->vector;
    const char *mnemonic = (vec < 32) ? g_exceptions[vec].mnemonic : "INT";
    const char *name     = (vec < 32) ? g_exceptions[vec].name     : "Unknown Exception";

    kprintf("[USER CRASH] Process '%s' (pid=%lu) killed by #%lu (%s - %s) at RIP=0x%016lx err=0x%lx CR2=0x%016lx\n",
            thread_current_name(), thread_current_id(),
            vec, mnemonic, name,
            frame->rip, frame->error_code, cr2);

    thread_exit_with_status(-(int)(128u + vec));
}

void kernel_panic(const char *message) {
    __asm__ volatile("cli");

    if (g_in_panic) {
        serial_puts("[FATAL] Recursive panic detected. Halting.\n");
        halt_forever();
    }
    g_in_panic = 1;
    kprintf_force_unlock();
    serial_force_unlock();
    console_force_unlock();
    gui_force_unlock();

    uint32_t bg, fg, accent, muted;
    draw_panic_banner(&bg, &fg, &accent, &muted);

    kprintf("[PANIC] %s\n", (message != NULL) ? message : "Kernel panic");
    console_set_color(muted, bg);
    kprintf("------------------------------------------------------------------------\n\n");
    console_set_color(fg, bg);
    kprintf("System halted. Reboot or inspect serial log / GDB.\n");

    halt_forever();
}

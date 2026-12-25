#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "limine.h"
#include "arch/gdt.h"
#include "arch/idt.h"
#include "drivers/console.h"
#include "drivers/fb.h"
#include "drivers/pic.h"
#include "drivers/pit.h"
#include "drivers/serial.h"
#include "lib/kprintf.h"
#include "mm/heap.h"
#include "mm/mm_test.h"
#include "mm/pmm.h"
#include "mm/vmm.h"

/* Limine base revision and requests (delimited by start/end markers). */
__attribute__((used, section(".limine_requests_start")))
static volatile uint64_t limine_requests_start_marker[] = LIMINE_REQUESTS_START_MARKER;

__attribute__((used, section(".limine_requests")))
static volatile uint64_t limine_base_revision[] = LIMINE_BASE_REVISION(6);

__attribute__((used, section(".limine_requests")))
static volatile struct limine_framebuffer_request framebuffer_request = {
    .id = LIMINE_FRAMEBUFFER_REQUEST_ID,
    .revision = 0,
    .response = NULL
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_bootloader_info_request bootloader_info_request = {
    .id = LIMINE_BOOTLOADER_INFO_REQUEST_ID,
    .revision = 0,
    .response = NULL
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_hhdm_request hhdm_request = {
    .id = LIMINE_HHDM_REQUEST_ID,
    .revision = 0,
    .response = NULL
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_memmap_request memmap_request = {
    .id = LIMINE_MEMMAP_REQUEST_ID,
    .revision = 0,
    .response = NULL
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_executable_address_request exec_addr_request = {
    .id = LIMINE_EXECUTABLE_ADDRESS_REQUEST_ID,
    .revision = 0,
    .response = NULL
};

__attribute__((used, section(".limine_requests_end")))
static volatile uint64_t limine_requests_end_marker[] = LIMINE_REQUESTS_END_MARKER;

static void halt_forever(void) {
    for (;;) {
        __asm__ volatile("cli; hlt");
    }
}

static void draw_header(void) {
    uint64_t w = fb_width();
    uint32_t bar_bg = fb_pack_rgb(0x00, 0x78, 0xD7);      /* Flat Windows 8.1 blue */
    uint32_t bar_accent = fb_pack_rgb(0x00, 0xA4, 0xEF);  /* Crisp sky accent */
    uint32_t white = fb_pack_rgb(0xFF, 0xFF, 0xFF);
    uint32_t tile_tl = fb_pack_rgb(0xFF, 0xFF, 0xFF);
    uint32_t tile_tr = fb_pack_rgb(0xB3, 0xE5, 0xFC);
    uint32_t tile_bl = fb_pack_rgb(0x81, 0xD4, 0xFA);
    uint32_t tile_br = fb_pack_rgb(0xE1, 0xF5, 0xFE);

    fb_fill_rect(0, 0, w, 48, bar_bg);
    fb_fill_rect(0, 48, w, 2, bar_accent);

    /* Original 4-tile geometric BrunOS 64 logo */
    uint64_t lx = 24;
    uint64_t ly = 12;
    fb_fill_rect(lx,      ly,      10, 10, tile_tl);
    fb_fill_rect(lx + 13, ly,      10, 10, tile_tr);
    fb_fill_rect(lx,      ly + 13, 10, 10, tile_bl);
    fb_fill_rect(lx + 13, ly + 13, 10, 10, tile_br);

    fb_draw_string(58, 16, "BrunOS 64", white, bar_bg);
    if (w > 220) {
        fb_draw_string(w - 112, 16, "Milestone 4", tile_br, bar_bg);
    }
}

static void draw_clock_card_frame(uint64_t x, uint64_t y, uint64_t w, uint64_t h) {
    uint32_t card_bg = fb_pack_rgb(0x1E, 0x29, 0x3B);
    uint32_t accent  = fb_pack_rgb(0x00, 0xA4, 0xEF);
    uint32_t border  = fb_pack_rgb(0x33, 0x41, 0x55);
    uint32_t title   = fb_pack_rgb(0x38, 0xBD, 0xF8);

    fb_fill_rect(x, y, w, h, card_bg);
    fb_fill_rect(x, y, w, 2, accent);
    fb_fill_rect(x, y + h - 1, w, 1, border);
    fb_fill_rect(x, y, 1, h, border);
    fb_fill_rect(x + w - 1, y, 1, h, border);

    fb_draw_string(x + 20, y + 16, "LIVE SYSTEM CLOCK (PIT @ 1000 Hz)", title, card_bg);
}

static void update_clock_card(uint64_t x, uint64_t y) {
    uint32_t card_bg = fb_pack_rgb(0x1E, 0x29, 0x3B);
    uint32_t fg      = fb_pack_rgb(0xF8, 0xFA, 0xFC);
    uint32_t muted   = fb_pack_rgb(0x9C, 0xA3, 0xAF);

    uint64_t ms    = pit_uptime_ms();
    uint64_t ticks = pit_ticks();
    uint64_t secs  = ms / 1000ULL;
    uint64_t rem   = ms % 1000ULL;
    uint64_t mins  = secs / 60ULL;
    uint64_t hrs   = mins / 60ULL;

    char line[64];
    ksnprintf(line, sizeof(line),
              "Uptime   : %02lu:%02lu:%02lu.%03lu  (%lu ms)          ",
              hrs, mins % 60ULL, secs % 60ULL, rem, ms);
    fb_draw_string(x + 20, y + 44, line, fg, card_bg);

    ksnprintf(line, sizeof(line),
              "PIT Ticks: %lu                              ", ticks);
    fb_draw_string(x + 20, y + 66, line, fg, card_bg);

    ksnprintf(line, sizeof(line),
              "Spurious : IRQ7=%lu   IRQ15=%lu              ",
              pic_spurious_irq7_count(), pic_spurious_irq15_count());
    fb_draw_string(x + 20, y + 88, line, muted, card_bg);
}

void kmain(void) {
    serial_init();
    serial_puts("[BrunOS 64] Kernel entry reached (x86_64 long mode)\n");

    if (!LIMINE_BASE_REVISION_SUPPORTED(limine_base_revision)) {
        serial_puts("[FATAL] Limine base revision not supported.\n");
        halt_forever();
    }

    if (framebuffer_request.response == NULL ||
        framebuffer_request.response->framebuffer_count < 1) {
        serial_puts("[FATAL] No framebuffer provided by Limine.\n");
        halt_forever();
    }

    struct limine_framebuffer *fb = framebuffer_request.response->framebuffers[0];
    fb_init(fb);

    uint32_t bg = fb_pack_rgb(0x11, 0x18, 0x27);     /* Flat dark slate */
    uint32_t fg = fb_pack_rgb(0xE5, 0xE7, 0xEB);     /* Soft white */
    uint32_t accent = fb_pack_rgb(0x38, 0xBD, 0xF8); /* Cyan-blue highlight */
    uint32_t ok_col = fb_pack_rgb(0x4A, 0xDE, 0x80); /* Clean green */
    uint32_t muted = fb_pack_rgb(0x9C, 0xA3, 0xAF);  /* Muted gray */

    fb_clear(bg);
    draw_header();
    console_init(24, 68, fg, bg);

    console_set_color(accent, bg);
    kprintf("BrunOS 64 Operating System\n");
    console_set_color(muted, bg);
    kprintf("------------------------------------------------------------------------\n\n");

    console_set_color(fg, bg);
    kprintf("Architecture : x86_64 Long Mode (freestanding C, higher-half kernel)\n");

    if (bootloader_info_request.response != NULL) {
        kprintf("Bootloader   : %s %s (protocol base rev %lu)\n",
                bootloader_info_request.response->name,
                bootloader_info_request.response->version,
                LIMINE_LOADED_BASE_REVISION_VALID(limine_base_revision)
                    ? LIMINE_LOADED_BASE_REVISION(limine_base_revision)
                    : 0UL);
    } else {
        kprintf("Bootloader   : (info unavailable)\n");
    }

    kprintf("Framebuffer  : %lux%lux%u, pitch %lu bytes, addr %p\n",
            fb_width(), fb_height(), (unsigned)fb_bpp(), fb_pitch(), fb_address());
    kprintf("Pixel format : R(%u@%u) G(%u@%u) B(%u@%u)\n",
            (unsigned)fb_red_size(), (unsigned)fb_red_shift(),
            (unsigned)fb_green_size(), (unsigned)fb_green_shift(),
            (unsigned)fb_blue_size(), (unsigned)fb_blue_shift());

    if (hhdm_request.response != NULL) {
        kprintf("HHDM offset  : 0x%016lx\n", hhdm_request.response->offset);
    }

    if (memmap_request.response != NULL) {
        uint64_t usable_bytes = 0;
        for (uint64_t i = 0; i < memmap_request.response->entry_count; i++) {
            struct limine_memmap_entry *entry = memmap_request.response->entries[i];
            if (entry->type == LIMINE_MEMMAP_USABLE) {
                usable_bytes += entry->length;
            }
        }
        kprintf("Memory map   : %lu entries, %lu KiB (%lu MiB) usable RAM\n",
                memmap_request.response->entry_count,
                usable_bytes / 1024UL,
                usable_bytes / (1024UL * 1024UL));
    }

    kprintf("\n");
    console_set_color(muted, bg);
    kprintf("Glyph check  : ABCDEFGHIJKLMNOPQRSTUVWXYZ abcdefghijklmnopqrstuvwxyz\n");
    kprintf("Symbols      : 0123456789 !\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~\n\n");

    console_set_color(ok_col, bg);
    gdt_init();
    kprintf("[OK] GDT + TSS loaded (kernel/user descriptors + IST1 for #DF)\n");
    idt_init();
    kprintf("[OK] IDT loaded (256 entries, 32 exception handlers)\n");
    pic_init();
    kprintf("[OK] PIC remapped (IRQ 0-7 -> 32-39, IRQ 8-15 -> 40-47, spurious 7/15 handled)\n");
    pit_init(1000);
    kprintf("[OK] PIT initialized at %u Hz (1 ms tick, divisor %u)\n",
            pit_frequency(), pit_divisor());

    if (hhdm_request.response == NULL || memmap_request.response == NULL ||
        exec_addr_request.response == NULL) {
        serial_puts("[FATAL] Missing HHDM, memmap, or executable address response.\n");
        halt_forever();
    }

    pmm_init(memmap_request.response, hhdm_request.response->offset);
    kprintf("[OK] PMM ready: %lu usable pages (%lu MiB), %lu free, bitmap %lu KiB\n",
            pmm_total_usable_pages(),
            (pmm_total_usable_pages() * PAGE_SIZE) / (1024ULL * 1024ULL),
            pmm_free_page_count(),
            pmm_bitmap_bytes() / 1024ULL);

    vmm_init(memmap_request.response, exec_addr_request.response, fb,
             hhdm_request.response->offset);
    kprintf("[OK] VMM active: own CR3=0x%016lx, kernel W^X, NX=%s\n",
            vmm_cr3(), vmm_nx_enabled() ? "on" : "off");

    heap_init(256u * 1024u);
    kprintf("[OK] Heap ready at 0x%016lx (%lu KiB initial, %lu B free)\n",
            KHEAP_BASE, (uint64_t)(heap_total_bytes() / 1024u), (uint64_t)heap_free_bytes());

    mm_run_stress_tests();

    __asm__ volatile("sti");
    pit_sleep_ms(50);
    kprintf("[OK] Timer verified: uptime %lu ms, ticks %lu\n",
            pit_uptime_ms(), pit_ticks());
    kprintf("[OK] Milestone 4 complete: PMM, paging (W^X), heap, stress tests passed.\n");

    const uint64_t card_x = 24;
    const uint64_t card_y = 560;
    const uint64_t card_w = 540;
    const uint64_t card_h = 116;
    draw_clock_card_frame(card_x, card_y, card_w, card_h);
    update_clock_card(card_x, card_y);

    uint64_t last_ui_ms = pit_uptime_ms();
    uint64_t last_log_ms = last_ui_ms;
    for (;;) {
        __asm__ volatile("hlt");
        uint64_t now = pit_uptime_ms();
        if (now - last_ui_ms >= 25) {
            update_clock_card(card_x, card_y);
            last_ui_ms = now;
        }
        if (now - last_log_ms >= 5000) {
            char msg[128];
            ksnprintf(msg, sizeof(msg),
                      "[CLOCK] uptime=%lu ms ticks=%lu spurious7=%lu spurious15=%lu\n",
                      now, pit_ticks(),
                      pic_spurious_irq7_count(), pic_spurious_irq15_count());
            serial_puts(msg);
            last_log_ms = now;
        }
    }
}

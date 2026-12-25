#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "limine.h"
#include "arch/gdt.h"
#include "arch/idt.h"
#include "drivers/console.h"
#include "drivers/fb.h"
#include "drivers/serial.h"
#include "lib/kprintf.h"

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
        fb_draw_string(w - 112, 16, "Milestone 2", tile_br, bar_bg);
    }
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
    kprintf("[OK] Milestone 2 complete: GDT, IDT, exception handlers, panic screen.\n");

    halt_forever();
}

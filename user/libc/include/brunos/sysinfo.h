#ifndef BRUNOS_USER_SYSINFO_H
#define BRUNOS_USER_SYSINFO_H

#include <stdint.h>

struct brunos_sysinfo {
    uint64_t total_pages;
    uint64_t free_pages;
    uint64_t page_size;
    uint64_t heap_total;
    uint64_t heap_used;
    uint64_t heap_free;
    uint64_t uptime_ms;
    uint64_t active_threads;
    uint64_t fb_width;
    uint64_t fb_height;
    uint32_t fb_bpp;
    uint32_t kbd_layout; /* 0 = ABNT2, 1 = US */
    char bootloader[32];
};

#endif

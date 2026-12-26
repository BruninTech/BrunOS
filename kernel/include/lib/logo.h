#ifndef BRUNOS_LIB_LOGO_H
#define BRUNOS_LIB_LOGO_H

#include <stdint.h>
#include "drivers/fb.h"

/* Original BrunOS 5x8 block letter "B" logo */
#define BRUNOS_LOGO_W 8
#define BRUNOS_LOGO_H 5

static const char *const BRUNOS_LOGO_B[BRUNOS_LOGO_H] = {
    "####### ",
    "##    ##",
    "####### ",
    "##    ##",
    "####### "
};

static inline void logo_draw_fb(uint64_t x, uint64_t y, uint64_t scale, uint32_t color) {
    for (int r = 0; r < BRUNOS_LOGO_H; r++) {
        const char *row = BRUNOS_LOGO_B[r];
        for (int c = 0; c < BRUNOS_LOGO_W; c++) {
            if (row[c] == '#') {
                fb_fill_rect(x + (uint64_t)c * scale, y + (uint64_t)r * scale,
                             scale, scale, color);
            }
        }
    }
}

static inline void logo_draw_fb_graded(uint64_t x, uint64_t y, uint64_t scale) {
    uint32_t cols[BRUNOS_LOGO_H] = {
        fb_pack_rgb(0xFF, 0xFF, 0xFF),
        fb_pack_rgb(0xE1, 0xF5, 0xFE),
        fb_pack_rgb(0xB3, 0xE5, 0xFC),
        fb_pack_rgb(0x81, 0xD4, 0xFA),
        fb_pack_rgb(0x38, 0xBD, 0xF8),
    };
    for (int r = 0; r < BRUNOS_LOGO_H; r++) {
        const char *row = BRUNOS_LOGO_B[r];
        for (int c = 0; c < BRUNOS_LOGO_W; c++) {
            if (row[c] == '#') {
                fb_fill_rect(x + (uint64_t)c * scale, y + (uint64_t)r * scale,
                             scale, scale, cols[r]);
            }
        }
    }
}

#endif

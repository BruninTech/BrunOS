#ifndef BRUNOS_DRIVERS_FB_H
#define BRUNOS_DRIVERS_FB_H

#include <stdint.h>
#include "limine.h"

void fb_init(struct limine_framebuffer *fb);
uint32_t fb_pack_rgb(uint8_t r, uint8_t g, uint8_t b);
void fb_put_pixel(uint64_t x, uint64_t y, uint32_t color);
uint32_t fb_get_pixel(uint64_t x, uint64_t y);
void fb_fill_rect(uint64_t x, uint64_t y, uint64_t w, uint64_t h, uint32_t color);
void fb_clear(uint32_t color);
void fb_draw_glyph(uint64_t x, uint64_t y, char c, uint32_t fg, uint32_t bg);
void fb_draw_string(uint64_t x, uint64_t y, const char *s, uint32_t fg, uint32_t bg);
void fb_scroll_region(uint64_t x, uint64_t y, uint64_t w, uint64_t h, uint64_t rows, uint32_t bg);
void fb_blit_xrgb_rect(int32_t x, int32_t y, int32_t w, int32_t h,
                       const uint32_t *src, uint32_t src_stride_px);

uint64_t fb_width(void);
uint64_t fb_height(void);
uint64_t fb_pitch(void);
uint16_t fb_bpp(void);
uint8_t fb_red_shift(void);
uint8_t fb_green_shift(void);
uint8_t fb_blue_shift(void);
uint8_t fb_red_size(void);
uint8_t fb_green_size(void);
uint8_t fb_blue_size(void);
void *fb_address(void);

#endif

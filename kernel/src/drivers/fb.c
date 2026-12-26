#include "drivers/fb.h"

#include "lib/font8x16.h"
#include "lib/string.h"

static struct limine_framebuffer g_fb;
static uint8_t *g_fb_addr = NULL;
static uint64_t g_bytes_per_pixel = 0;

void fb_init(struct limine_framebuffer *fb) {
    g_fb = *fb;
    g_fb_addr = (uint8_t *)fb->address;
    g_bytes_per_pixel = (uint64_t)(fb->bpp / 8);
}

static uint32_t scale_channel(uint8_t value, uint8_t mask_size) {
    if (mask_size == 0) {
        return 0;
    }
    if (mask_size >= 8) {
        return (uint32_t)value << (mask_size - 8);
    }
    return (uint32_t)value >> (8 - mask_size);
}

uint32_t fb_pack_rgb(uint8_t r, uint8_t g, uint8_t b) {
    uint32_t cr = scale_channel(r, g_fb.red_mask_size) << g_fb.red_mask_shift;
    uint32_t cg = scale_channel(g, g_fb.green_mask_size) << g_fb.green_mask_shift;
    uint32_t cb = scale_channel(b, g_fb.blue_mask_size) << g_fb.blue_mask_shift;
    return cr | cg | cb;
}

void fb_put_pixel(uint64_t x, uint64_t y, uint32_t color) {
    if (g_fb_addr == NULL || x >= g_fb.width || y >= g_fb.height) {
        return;
    }
    uint8_t *dst = g_fb_addr + y * g_fb.pitch + x * g_bytes_per_pixel;
    if (g_bytes_per_pixel == 4) {
        *(uint32_t *)dst = color;
    } else if (g_bytes_per_pixel == 3) {
        dst[0] = (uint8_t)(color & 0xFF);
        dst[1] = (uint8_t)((color >> 8) & 0xFF);
        dst[2] = (uint8_t)((color >> 16) & 0xFF);
    } else if (g_bytes_per_pixel == 2) {
        *(uint16_t *)dst = (uint16_t)(color & 0xFFFF);
    }
}

uint32_t fb_get_pixel(uint64_t x, uint64_t y) {
    if (g_fb_addr == NULL || x >= g_fb.width || y >= g_fb.height) {
        return 0;
    }
    const uint8_t *src = g_fb_addr + y * g_fb.pitch + x * g_bytes_per_pixel;
    if (g_bytes_per_pixel == 4) {
        return *(const uint32_t *)src;
    } else if (g_bytes_per_pixel == 3) {
        return (uint32_t)src[0] | ((uint32_t)src[1] << 8) | ((uint32_t)src[2] << 16);
    } else if (g_bytes_per_pixel == 2) {
        return (uint32_t)(*(const uint16_t *)src);
    }
    return 0;
}

void fb_fill_rect(uint64_t x, uint64_t y, uint64_t w, uint64_t h, uint32_t color) {
    if (g_fb_addr == NULL || x >= g_fb.width || y >= g_fb.height) {
        return;
    }
    uint64_t x_end = x + w;
    uint64_t y_end = y + h;
    if (x_end > g_fb.width) {
        x_end = g_fb.width;
    }
    if (y_end > g_fb.height) {
        y_end = g_fb.height;
    }

    if (g_bytes_per_pixel == 4) {
        for (uint64_t row = y; row < y_end; row++) {
            uint32_t *line = (uint32_t *)(g_fb_addr + row * g_fb.pitch);
            for (uint64_t col = x; col < x_end; col++) {
                line[col] = color;
            }
        }
    } else {
        for (uint64_t row = y; row < y_end; row++) {
            for (uint64_t col = x; col < x_end; col++) {
                fb_put_pixel(col, row, color);
            }
        }
    }
}

void fb_clear(uint32_t color) {
    fb_fill_rect(0, 0, g_fb.width, g_fb.height, color);
}

void fb_draw_glyph(uint64_t x, uint64_t y, char c, uint32_t fg, uint32_t bg) {
    if (g_fb_addr == NULL || x + FONT_WIDTH > g_fb.width || y + FONT_HEIGHT > g_fb.height) {
        return;
    }
    const uint8_t *glyph = font8x16_glyph(c);
    if (g_bytes_per_pixel == 4) {
        for (uint64_t row = 0; row < FONT_HEIGHT; row++) {
            uint8_t bits = glyph[row];
            uint32_t *line = (uint32_t *)(g_fb_addr + (y + row) * g_fb.pitch) + x;
            for (uint64_t col = 0; col < FONT_WIDTH; col++) {
                line[col] = (bits & (0x80u >> col)) ? fg : bg;
            }
        }
    } else {
        for (uint64_t row = 0; row < FONT_HEIGHT; row++) {
            uint8_t bits = glyph[row];
            for (uint64_t col = 0; col < FONT_WIDTH; col++) {
                uint32_t color = (bits & (0x80u >> col)) ? fg : bg;
                fb_put_pixel(x + col, y + row, color);
            }
        }
    }
}

void fb_draw_string(uint64_t x, uint64_t y, const char *s, uint32_t fg, uint32_t bg) {
    uint64_t cx = x;
    while (*s != '\0') {
        fb_draw_glyph(cx, y, *s++, fg, bg);
        cx += FONT_WIDTH;
    }
}

void fb_scroll_region(uint64_t x, uint64_t y, uint64_t w, uint64_t h, uint64_t rows, uint32_t bg) {
    if (g_fb_addr == NULL || rows == 0 || w == 0 || h == 0) {
        return;
    }
    if (rows >= h) {
        fb_fill_rect(x, y, w, h, bg);
        return;
    }
    uint64_t copy_bytes = w * g_bytes_per_pixel;
    uint64_t copy_rows = h - rows;
    for (uint64_t r = 0; r < copy_rows; r++) {
        uint8_t *dst = g_fb_addr + (y + r) * g_fb.pitch + x * g_bytes_per_pixel;
        const uint8_t *src = g_fb_addr + (y + r + rows) * g_fb.pitch + x * g_bytes_per_pixel;
        memmove(dst, src, (size_t)copy_bytes);
    }
    fb_fill_rect(x, y + copy_rows, w, rows, bg);
}

void fb_blit_xrgb_rect(int32_t x, int32_t y, int32_t w, int32_t h,
                       const uint32_t *src, uint32_t src_stride_px) {
    if (g_fb_addr == NULL || src == NULL || w <= 0 || h <= 0) {
        return;
    }

    int32_t fb_w = (int32_t)g_fb.width;
    int32_t fb_h = (int32_t)g_fb.height;
    int32_t x0 = x;
    int32_t y0 = y;
    int32_t x1 = x + w;
    int32_t y1 = y + h;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > fb_w) x1 = fb_w;
    if (y1 > fb_h) y1 = fb_h;
    if (x1 <= x0 || y1 <= y0) {
        return;
    }

    int32_t copy_w = x1 - x0;
    int32_t copy_h = y1 - y0;
    const uint32_t *sbase = src + (int64_t)y0 * src_stride_px + x0;

    if (g_bytes_per_pixel == 4 &&
        g_fb.red_mask_shift == 16 && g_fb.red_mask_size == 8 &&
        g_fb.green_mask_shift == 8 && g_fb.green_mask_size == 8 &&
        g_fb.blue_mask_shift == 0 && g_fb.blue_mask_size == 8) {
        size_t row_bytes = (size_t)copy_w * 4u;
        for (int32_t r = 0; r < copy_h; r++) {
            uint8_t *dst = g_fb_addr + (uint64_t)(y0 + r) * g_fb.pitch + (uint64_t)x0 * 4u;
            const uint32_t *srow = sbase + (int64_t)r * src_stride_px;
            memcpy(dst, srow, row_bytes);
        }
        return;
    }

    for (int32_t r = 0; r < copy_h; r++) {
        const uint32_t *srow = sbase + (int64_t)r * src_stride_px;
        for (int32_t c = 0; c < copy_w; c++) {
            uint32_t px = srow[c];
            uint32_t packed = fb_pack_rgb((uint8_t)(px >> 16),
                                          (uint8_t)(px >> 8),
                                          (uint8_t)px);
            fb_put_pixel((uint64_t)(x0 + c), (uint64_t)(y0 + r), packed);
        }
    }
}

uint64_t fb_width(void) { return g_fb.width; }
uint64_t fb_height(void) { return g_fb.height; }
uint64_t fb_pitch(void) { return g_fb.pitch; }
uint16_t fb_bpp(void) { return g_fb.bpp; }
uint8_t fb_red_shift(void) { return g_fb.red_mask_shift; }
uint8_t fb_green_shift(void) { return g_fb.green_mask_shift; }
uint8_t fb_blue_shift(void) { return g_fb.blue_mask_shift; }
uint8_t fb_red_size(void) { return g_fb.red_mask_size; }
uint8_t fb_green_size(void) { return g_fb.green_mask_size; }
uint8_t fb_blue_size(void) { return g_fb.blue_mask_size; }
void *fb_address(void) { return g_fb.address; }

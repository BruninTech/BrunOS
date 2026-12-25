#include "drivers/console.h"

#include "arch/spinlock.h"
#include "drivers/fb.h"
#include "lib/font8x16.h"

static spinlock_t g_console_lock = SPINLOCK_INIT;

static uint64_t g_origin_x = 0;
static uint64_t g_origin_y = 0;
static uint64_t g_cols = 0;
static uint64_t g_rows = 0;
static uint64_t g_col = 0;
static uint64_t g_row = 0;
static uint32_t g_fg = 0;
static uint32_t g_bg = 0;
static int g_ready = 0;

void console_init(uint64_t margin_x, uint64_t margin_y, uint32_t fg, uint32_t bg) {
    uint64_t width = fb_width();
    uint64_t height = fb_height();

    g_origin_x = margin_x;
    g_origin_y = margin_y;
    g_fg = fg;
    g_bg = bg;
    g_col = 0;
    g_row = 0;

    if (width > margin_x * 2) {
        g_cols = (width - margin_x * 2) / FONT_WIDTH;
    } else {
        g_cols = 0;
    }

    if (height > margin_y + 16) {
        g_rows = (height - margin_y - 16) / FONT_HEIGHT;
    } else {
        g_rows = 0;
    }

    g_ready = (g_cols > 0 && g_rows > 0);
}

void console_set_color(uint32_t fg, uint32_t bg) {
    g_fg = fg;
    g_bg = bg;
}

int console_ready(void) {
    return g_ready;
}

static void console_newline(void) {
    g_col = 0;
    g_row++;
    if (g_row >= g_rows) {
        uint64_t region_w = g_cols * FONT_WIDTH;
        uint64_t region_h = g_rows * FONT_HEIGHT;
        fb_scroll_region(g_origin_x, g_origin_y, region_w, region_h, FONT_HEIGHT, g_bg);
        g_row = g_rows - 1;
    }
}

static void console_putc_unlocked(char c) {
    if (!g_ready) {
        return;
    }
    if (c == '\r') {
        g_col = 0;
        return;
    }
    if (c == '\n') {
        console_newline();
        return;
    }
    if (c == '\t') {
        uint64_t spaces = 4 - (g_col % 4);
        for (uint64_t i = 0; i < spaces; i++) {
            console_putc_unlocked(' ');
        }
        return;
    }
    if (c == '\b') {
        if (g_col > 0) {
            g_col--;
            fb_draw_glyph(g_origin_x + g_col * FONT_WIDTH,
                          g_origin_y + g_row * FONT_HEIGHT,
                          ' ', g_fg, g_bg);
        }
        return;
    }

    fb_draw_glyph(g_origin_x + g_col * FONT_WIDTH,
                  g_origin_y + g_row * FONT_HEIGHT,
                  c, g_fg, g_bg);
    g_col++;
    if (g_col >= g_cols) {
        console_newline();
    }
}

void console_putc(char c) {
    uint64_t flags = spin_lock_irqsave(&g_console_lock);
    console_putc_unlocked(c);
    spin_unlock_irqrestore(&g_console_lock, flags);
}

void console_puts(const char *s) {
    uint64_t flags = spin_lock_irqsave(&g_console_lock);
    while (*s != '\0') {
        console_putc_unlocked(*s++);
    }
    spin_unlock_irqrestore(&g_console_lock, flags);
}

void console_force_unlock(void) {
    spin_force_unlock(&g_console_lock);
}

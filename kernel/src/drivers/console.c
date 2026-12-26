#include "drivers/console.h"

#include "arch/spinlock.h"
#include "drivers/fb.h"
#include "lib/font8x16.h"

#define CONSOLE_MAX_ROWS 128u
#define CONSOLE_MAX_COLS 240u
#define CSI_MAX_PARAMS   8u

struct console_cell {
    char ch;
    uint32_t fg;
    uint32_t bg;
};

enum ansi_state {
    ANSI_NORMAL = 0,
    ANSI_ESC    = 1,
    ANSI_CSI    = 2
};

static spinlock_t g_console_lock = SPINLOCK_INIT;

static struct console_cell g_cells[CONSOLE_MAX_ROWS][CONSOLE_MAX_COLS];
static uint64_t g_origin_x = 0;
static uint64_t g_origin_y = 0;
static uint64_t g_cols = 0;
static uint64_t g_rows = 0;
static uint64_t g_col = 0;
static uint64_t g_row = 0;
static uint32_t g_fg = 0;
static uint32_t g_bg = 0;
static uint32_t g_default_fg = 0;
static uint32_t g_default_bg = 0;
static uint32_t g_cursor_color = 0;
static int g_bold = 0;
static int g_cursor_visible = 0;
static int g_ready = 0;

static enum ansi_state g_ansi_state = ANSI_NORMAL;
static uint32_t g_csi_params[CSI_MAX_PARAMS];
static uint32_t g_csi_param_count = 0;
static uint32_t g_csi_cur_param = 0;
static int g_csi_has_digit = 0;

static uint32_t ansi_color(uint32_t idx, int bright) {
    static const uint8_t norm[8][3] = {
        { 0x11, 0x18, 0x27 }, /* 0 black (slate) */
        { 0xDC, 0x26, 0x26 }, /* 1 red */
        { 0x22, 0xC5, 0x5E }, /* 2 green */
        { 0xCA, 0x8A, 0x04 }, /* 3 yellow */
        { 0x3B, 0x82, 0xF6 }, /* 4 blue */
        { 0xA8, 0x55, 0xF7 }, /* 5 magenta */
        { 0x06, 0xB6, 0xD4 }, /* 6 cyan */
        { 0xE5, 0xE7, 0xEB }, /* 7 white */
    };
    static const uint8_t hi[8][3] = {
        { 0x6B, 0x72, 0x80 }, /* 0 bright black */
        { 0xF8, 0x71, 0x71 }, /* 1 bright red */
        { 0x4A, 0xDE, 0x80 }, /* 2 bright green */
        { 0xFB, 0xBF, 0x24 }, /* 3 bright yellow */
        { 0x60, 0xA5, 0xFA }, /* 4 bright blue */
        { 0xC0, 0x84, 0xFC }, /* 5 bright magenta */
        { 0x38, 0xBD, 0xF8 }, /* 6 bright cyan */
        { 0xFF, 0xFF, 0xFF }, /* 7 bright white */
    };
    idx &= 7u;
    const uint8_t *rgb = bright ? hi[idx] : norm[idx];
    return fb_pack_rgb(rgb[0], rgb[1], rgb[2]);
}

static void draw_cell_unlocked(uint64_t r, uint64_t c) {
    if (r >= g_rows || c >= g_cols) {
        return;
    }
    struct console_cell cell = g_cells[r][c];
    fb_draw_glyph(g_origin_x + c * FONT_WIDTH,
                  g_origin_y + r * FONT_HEIGHT,
                  cell.ch, cell.fg, cell.bg);
}

static void cursor_hide_unlocked(void) {
    if (!g_ready || !g_cursor_visible) {
        return;
    }
    draw_cell_unlocked(g_row, g_col);
    g_cursor_visible = 0;
}

static void cursor_show_unlocked(void) {
    if (!g_ready || g_cursor_visible) {
        return;
    }
    if (g_row < g_rows && g_col < g_cols) {
        uint64_t px = g_origin_x + g_col * FONT_WIDTH;
        uint64_t py = g_origin_y + g_row * FONT_HEIGHT + (FONT_HEIGHT - 2);
        fb_fill_rect(px, py, FONT_WIDTH, 2, g_cursor_color);
        g_cursor_visible = 1;
    }
}

static void clear_row_unlocked(uint64_t r, uint64_t start_col) {
    if (r >= g_rows || start_col >= g_cols) {
        return;
    }
    for (uint64_t c = start_col; c < g_cols; c++) {
        g_cells[r][c].ch = ' ';
        g_cells[r][c].fg = g_default_fg;
        g_cells[r][c].bg = g_default_bg;
    }
    fb_fill_rect(g_origin_x + start_col * FONT_WIDTH,
                 g_origin_y + r * FONT_HEIGHT,
                 (g_cols - start_col) * FONT_WIDTH,
                 FONT_HEIGHT, g_default_bg);
}

static void console_clear_unlocked(void) {
    if (!g_ready) {
        return;
    }
    g_cursor_visible = 0;
    for (uint64_t r = 0; r < g_rows; r++) {
        for (uint64_t c = 0; c < g_cols; c++) {
            g_cells[r][c].ch = ' ';
            g_cells[r][c].fg = g_default_fg;
            g_cells[r][c].bg = g_default_bg;
        }
    }
    fb_fill_rect(g_origin_x, g_origin_y,
                 g_cols * FONT_WIDTH, g_rows * FONT_HEIGHT, g_default_bg);
    g_col = 0;
    g_row = 0;
}

void console_init(uint64_t margin_x, uint64_t margin_y, uint32_t fg, uint32_t bg) {
    uint64_t flags = spin_lock_irqsave(&g_console_lock);
    uint64_t width = fb_width();
    uint64_t height = fb_height();

    g_origin_x = margin_x;
    g_origin_y = margin_y;
    g_fg = fg;
    g_bg = bg;
    g_default_fg = fg;
    g_default_bg = bg;
    g_cursor_color = fb_pack_rgb(0x38, 0xBD, 0xF8);
    g_bold = 0;
    g_col = 0;
    g_row = 0;
    g_cursor_visible = 0;
    g_ansi_state = ANSI_NORMAL;
    g_csi_param_count = 0;
    g_csi_cur_param = 0;
    g_csi_has_digit = 0;

    if (width > margin_x * 2) {
        g_cols = (width - margin_x * 2) / FONT_WIDTH;
        if (g_cols > CONSOLE_MAX_COLS) {
            g_cols = CONSOLE_MAX_COLS;
        }
    } else {
        g_cols = 0;
    }

    if (height > margin_y + 16) {
        g_rows = (height - margin_y - 16) / FONT_HEIGHT;
        if (g_rows > CONSOLE_MAX_ROWS) {
            g_rows = CONSOLE_MAX_ROWS;
        }
    } else {
        g_rows = 0;
    }

    g_ready = (g_cols > 0 && g_rows > 0);
    if (g_ready) {
        for (uint64_t r = 0; r < g_rows; r++) {
            for (uint64_t c = 0; c < g_cols; c++) {
                g_cells[r][c].ch = ' ';
                g_cells[r][c].fg = fg;
                g_cells[r][c].bg = bg;
            }
        }
    }
    spin_unlock_irqrestore(&g_console_lock, flags);
}

void console_set_color(uint32_t fg, uint32_t bg) {
    uint64_t flags = spin_lock_irqsave(&g_console_lock);
    g_fg = fg;
    g_bg = bg;
    g_default_fg = fg;
    g_default_bg = bg;
    spin_unlock_irqrestore(&g_console_lock, flags);
}

void console_clear(void) {
    uint64_t flags = spin_lock_irqsave(&g_console_lock);
    console_clear_unlocked();
    cursor_show_unlocked();
    spin_unlock_irqrestore(&g_console_lock, flags);
}

int console_ready(void) {
    return g_ready;
}

static void console_newline_unlocked(void) {
    g_col = 0;
    g_row++;
    if (g_row >= g_rows) {
        for (uint64_t r = 0; r + 1 < g_rows; r++) {
            for (uint64_t c = 0; c < g_cols; c++) {
                g_cells[r][c] = g_cells[r + 1][c];
            }
        }
        for (uint64_t c = 0; c < g_cols; c++) {
            g_cells[g_rows - 1][c].ch = ' ';
            g_cells[g_rows - 1][c].fg = g_default_fg;
            g_cells[g_rows - 1][c].bg = g_default_bg;
        }
        uint64_t region_w = g_cols * FONT_WIDTH;
        uint64_t region_h = g_rows * FONT_HEIGHT;
        fb_scroll_region(g_origin_x, g_origin_y, region_w, region_h, FONT_HEIGHT, g_default_bg);
        g_row = g_rows - 1;
    }
}

static void apply_sgr_unlocked(void) {
    uint32_t count = g_csi_param_count;
    if (count == 0) {
        g_fg = g_default_fg;
        g_bg = g_default_bg;
        g_bold = 0;
        return;
    }
    for (uint32_t i = 0; i < count; i++) {
        uint32_t p = g_csi_params[i];
        if (p == 0) {
            g_fg = g_default_fg;
            g_bg = g_default_bg;
            g_bold = 0;
        } else if (p == 1) {
            g_bold = 1;
        } else if (p == 22) {
            g_bold = 0;
        } else if (p >= 30 && p <= 37) {
            g_fg = ansi_color(p - 30, g_bold);
        } else if (p == 39) {
            g_fg = g_default_fg;
        } else if (p >= 40 && p <= 47) {
            g_bg = ansi_color(p - 40, 0);
        } else if (p == 49) {
            g_bg = g_default_bg;
        } else if (p >= 90 && p <= 97) {
            g_fg = ansi_color(p - 90, 1);
        } else if (p >= 100 && p <= 107) {
            g_bg = ansi_color(p - 100, 1);
        }
    }
}

static void dispatch_csi_unlocked(char final_ch) {
    uint32_t p0 = (g_csi_param_count > 0) ? g_csi_params[0] : 0;
    uint32_t p1 = (g_csi_param_count > 1) ? g_csi_params[1] : 0;

    switch (final_ch) {
    case 'J':
        if (p0 == 2) {
            console_clear_unlocked();
        } else if (p0 == 0) {
            clear_row_unlocked(g_row, g_col);
            for (uint64_t r = g_row + 1; r < g_rows; r++) {
                clear_row_unlocked(r, 0);
            }
        }
        break;
    case 'K':
        if (p0 == 0) {
            clear_row_unlocked(g_row, g_col);
        } else if (p0 == 2) {
            clear_row_unlocked(g_row, 0);
        }
        break;
    case 'H':
    case 'f': {
        uint64_t row = (p0 == 0) ? 0 : (uint64_t)(p0 - 1);
        uint64_t col = (p1 == 0) ? 0 : (uint64_t)(p1 - 1);
        if (row >= g_rows) row = g_rows - 1;
        if (col >= g_cols) col = g_cols - 1;
        g_row = row;
        g_col = col;
        break;
    }
    case 'D': {
        uint64_t n = (p0 == 0) ? 1 : (uint64_t)p0;
        g_col = (n > g_col) ? 0 : (g_col - n);
        break;
    }
    case 'C': {
        uint64_t n = (p0 == 0) ? 1 : (uint64_t)p0;
        g_col += n;
        if (g_col >= g_cols) {
            g_col = g_cols - 1;
        }
        break;
    }
    case 'm':
        apply_sgr_unlocked();
        break;
    default:
        break;
    }
}

static void console_putc_unlocked(char c) {
    if (!g_ready) {
        return;
    }

    unsigned char uc = (unsigned char)c;

    if (g_ansi_state == ANSI_ESC) {
        if (c == '[') {
            g_ansi_state = ANSI_CSI;
            g_csi_param_count = 0;
            g_csi_cur_param = 0;
            g_csi_has_digit = 0;
        } else {
            g_ansi_state = ANSI_NORMAL;
        }
        return;
    }

    if (g_ansi_state == ANSI_CSI) {
        if (c >= '0' && c <= '9') {
            if (g_csi_cur_param < 100000u) {
                g_csi_cur_param = g_csi_cur_param * 10u + (uint32_t)(c - '0');
            }
            g_csi_has_digit = 1;
            return;
        }
        if (c == ';') {
            if (g_csi_param_count < CSI_MAX_PARAMS) {
                g_csi_params[g_csi_param_count++] = g_csi_cur_param;
            }
            g_csi_cur_param = 0;
            g_csi_has_digit = 0;
            return;
        }
        if (c == '?') {
            return;
        }
        if (uc >= 0x40 && uc <= 0x7E) {
            if (g_csi_has_digit || g_csi_param_count > 0) {
                if (g_csi_param_count < CSI_MAX_PARAMS) {
                    g_csi_params[g_csi_param_count++] = g_csi_cur_param;
                }
            }
            g_ansi_state = ANSI_NORMAL;
            dispatch_csi_unlocked(c);
            return;
        }
        g_ansi_state = ANSI_NORMAL;
        return;
    }

    if (uc == 0x1B) {
        g_ansi_state = ANSI_ESC;
        return;
    }
    if (c == '\r') {
        g_col = 0;
        return;
    }
    if (c == '\n') {
        console_newline_unlocked();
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
        }
        return;
    }
    if (uc < 0x20) {
        return;
    }

    g_cells[g_row][g_col].ch = c;
    g_cells[g_row][g_col].fg = g_fg;
    g_cells[g_row][g_col].bg = g_bg;
    draw_cell_unlocked(g_row, g_col);
    g_col++;
    if (g_col >= g_cols) {
        console_newline_unlocked();
    }
}

void console_putc(char c) {
    uint64_t flags = spin_lock_irqsave(&g_console_lock);
    cursor_hide_unlocked();
    console_putc_unlocked(c);
    cursor_show_unlocked();
    spin_unlock_irqrestore(&g_console_lock, flags);
}

void console_puts(const char *s) {
    uint64_t flags = spin_lock_irqsave(&g_console_lock);
    cursor_hide_unlocked();
    while (*s != '\0') {
        console_putc_unlocked(*s++);
    }
    cursor_show_unlocked();
    spin_unlock_irqrestore(&g_console_lock, flags);
}

void console_write(const char *buf, size_t len) {
    uint64_t flags = spin_lock_irqsave(&g_console_lock);
    cursor_hide_unlocked();
    for (size_t i = 0; i < len; i++) {
        console_putc_unlocked(buf[i]);
    }
    cursor_show_unlocked();
    spin_unlock_irqrestore(&g_console_lock, flags);
}

void console_disable(void) {
    uint64_t flags = spin_lock_irqsave(&g_console_lock);
    g_ready = 0;
    spin_unlock_irqrestore(&g_console_lock, flags);
}

void console_force_unlock(void) {
    spin_force_unlock(&g_console_lock);
}

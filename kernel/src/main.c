#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "limine.h"
#include "arch/fpu.h"
#include "arch/gdt.h"
#include "arch/hwinfo.h"
#include "arch/idt.h"
#include "arch/io.h"
#include "audio/mixer.h"
#include "drivers/ac97.h"
#include "drivers/ata.h"
#include "drivers/console.h"
#include "drivers/fb.h"
#include "drivers/keyboard.h"
#include "drivers/mouse.h"
#include "drivers/pci.h"
#include "drivers/pic.h"
#include "drivers/pit.h"
#include "drivers/ps2.h"
#include "drivers/rtc.h"
#include "drivers/serial.h"
#include "drivers/tty.h"
#include "drivers/usb/usb.h"
#include "drivers/usb/xhci.h"
#include "fs/vfs.h"
#include "gui/compositor.h"
#include "lib/font8x16.h"
#include "lib/kprintf.h"
#include "lib/logo.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "mm/mm_test.h"
#include "mm/pmm.h"
#include "mm/vmm.h"
#include "proc/elf.h"
#include "proc/sched.h"
#include "proc/sched_test.h"
#include "proc/syscall.h"
#include "proc/user_test.h"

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

__attribute__((used, section(".limine_requests")))
static volatile struct limine_module_request module_request = {
    .id = LIMINE_MODULE_REQUEST_ID,
    .revision = 0,
    .response = NULL
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_executable_cmdline_request cmdline_request = {
    .id = LIMINE_EXECUTABLE_CMDLINE_REQUEST_ID,
    .revision = 0,
    .response = NULL
};

__attribute__((used, section(".limine_requests_end")))
static volatile uint64_t limine_requests_end_marker[] = LIMINE_REQUESTS_END_MARKER;

enum boot_mode {
    BOOT_MODE_GUI       = 0,
    BOOT_MODE_SHELL     = 1,
    BOOT_MODE_TEST      = 2,
    BOOT_MODE_HWINFO    = 3,
    BOOT_MODE_INPUTDIAG = 4
};

static enum boot_mode g_boot_mode = BOOT_MODE_GUI;
static bool g_safe_mode     = false;
static bool g_disable_disk  = false;
static bool g_disable_audio = false;
static bool g_disable_usb   = false;
static bool g_verbose_boot  = false;

static bool cmdline_has_token(const char *cmdline, const char *needle) {
    if (cmdline == NULL || needle == NULL) {
        return false;
    }
    size_t nlen = strlen(needle);
    if (nlen == 0) {
        return false;
    }
    for (const char *p = cmdline; *p != '\0'; p++) {
        if (strncmp(p, needle, nlen) == 0) {
            return true;
        }
    }
    return false;
}

static void halt_forever(void) {
    for (;;) {
        __asm__ volatile("cli; hlt");
    }
}

/* =========================================================================
 * Software Mouse Cursor (12x19 arrow, save/restore underlying pixels)
 * X = black, . = white, space = transparent, hotspot at top-left (0, 0).
 * ========================================================================= */
#define CURSOR_W 12
#define CURSOR_H 19

static const char *const g_cursor_shape[CURSOR_H] = {
    "X           ",
    "XX          ",
    "X.X         ",
    "X..X        ",
    "X...X       ",
    "X....X      ",
    "X.....X     ",
    "X......X    ",
    "X.......X   ",
    "X........X  ",
    "X.........X ",
    "X......XXXXX",
    "X...X..X    ",
    "X..XX..X    ",
    "X.X  X..X   ",
    "XX   X..X   ",
    "X     X..X  ",
    "      X..X  ",
    "       XX   "
};

static uint32_t g_cursor_under[CURSOR_H][CURSOR_W];
static int32_t  g_cursor_x = 0;
static int32_t  g_cursor_y = 0;
static bool     g_cursor_visible = false;

static void cursor_hide(void) {
    if (!g_cursor_visible) {
        return;
    }
    int32_t w = (int32_t)fb_width();
    int32_t h = (int32_t)fb_height();
    for (int32_t row = 0; row < CURSOR_H; row++) {
        int32_t py = g_cursor_y + row;
        if (py < 0 || py >= h) continue;
        for (int32_t col = 0; col < CURSOR_W; col++) {
            int32_t px = g_cursor_x + col;
            if (px < 0 || px >= w) continue;
            if (g_cursor_shape[row][col] != ' ') {
                fb_put_pixel((uint64_t)px, (uint64_t)py, g_cursor_under[row][col]);
            }
        }
    }
    g_cursor_visible = false;
}

static void cursor_show(void) {
    if (g_cursor_visible) {
        return;
    }
    uint32_t black = fb_pack_rgb(0x00, 0x00, 0x00);
    uint32_t white = fb_pack_rgb(0xFF, 0xFF, 0xFF);
    int32_t w = (int32_t)fb_width();
    int32_t h = (int32_t)fb_height();
    for (int32_t row = 0; row < CURSOR_H; row++) {
        int32_t py = g_cursor_y + row;
        if (py < 0 || py >= h) continue;
        for (int32_t col = 0; col < CURSOR_W; col++) {
            int32_t px = g_cursor_x + col;
            if (px < 0 || px >= w) continue;
            char ch = g_cursor_shape[row][col];
            if (ch != ' ') {
                g_cursor_under[row][col] = fb_get_pixel((uint64_t)px, (uint64_t)py);
                fb_put_pixel((uint64_t)px, (uint64_t)py, (ch == 'X') ? black : white);
            }
        }
    }
    g_cursor_visible = true;
}

static void cursor_move(int32_t nx, int32_t ny) {
    if (nx == g_cursor_x && ny == g_cursor_y && g_cursor_visible) {
        return;
    }
    cursor_hide();
    g_cursor_x = nx;
    g_cursor_y = ny;
    cursor_show();
}

/* =========================================================================
 * Milestone 5 Input Test Dashboard State & Layout
 * ========================================================================= */
#define TEXT_BUF_MAX  512
#define HIST_MAX      14

struct ui_rect {
    uint64_t x, y, w, h;
};

struct ui_colors {
    uint32_t bg, card_bg, bar_bg, bar_accent, border, accent;
    uint32_t fg, muted, ok, warn, red, white, btn_bg, btn_active, pad_bg;
};

struct ui_state {
    struct ui_colors c;
    struct ui_rect text_card;
    struct ui_rect hist_card;
    struct ui_rect mouse_card;
    struct ui_rect toggle_btn;
    struct ui_rect target_btn;
    struct ui_rect pad_rect;
    uint64_t status_y;

    uint8_t text_buf[TEXT_BUF_MAX];
    size_t  text_len;

    struct key_event hist[HIST_MAX];
    uint32_t hist_seq[HIST_MAX];
    size_t hist_count;
    uint32_t next_seq;

    int32_t  last_dx, last_dy;
    uint32_t clicks_l, clicks_m, clicks_r;
    uint32_t target_hits;
};

static struct ui_state g_ui;

static bool point_in_rect(int32_t px, int32_t py, struct ui_rect r) {
    return px >= (int32_t)r.x && px < (int32_t)(r.x + r.w) &&
           py >= (int32_t)r.y && py < (int32_t)(r.y + r.h);
}

static void draw_card_frame(struct ui_rect r, const char *title) {
    fb_fill_rect(r.x, r.y, r.w, r.h, g_ui.c.card_bg);
    fb_fill_rect(r.x, r.y, r.w, 2, g_ui.c.bar_accent);
    fb_fill_rect(r.x, r.y + r.h - 1, r.w, 1, g_ui.c.border);
    fb_fill_rect(r.x, r.y, 1, r.h, g_ui.c.border);
    fb_fill_rect(r.x + r.w - 1, r.y, 1, r.h, g_ui.c.border);
    fb_draw_string(r.x + 16, r.y + 12, title, g_ui.c.accent, g_ui.c.card_bg);
}

static void draw_header(void) {
    uint64_t w = fb_width();
    uint32_t tile_br = fb_pack_rgb(0xE1, 0xF5, 0xFE);

    fb_fill_rect(0, 0, w, 48, g_ui.c.bar_bg);
    fb_fill_rect(0, 48, w, 2, g_ui.c.bar_accent);

    logo_draw_fb_graded(20, 14, 4);

    fb_draw_string(62, 16, "BrunOS  |  PS/2 Input Test", g_ui.c.white, g_ui.c.bar_bg);

    char badge[32];
    ksnprintf(badge, sizeof(badge), "[%s]  Milestone 8", kbd_layout_name(kbd_get_layout()));
    size_t blen = strlen(badge);
    uint64_t bx = (w > blen * FONT_WIDTH + 24) ? (w - blen * FONT_WIDTH - 24) : 24;
    fb_draw_string(bx, 16, badge, tile_br, g_ui.c.bar_bg);
}

static void draw_typed_card(void) {
    struct ui_rect r = g_ui.text_card;
    fb_fill_rect(r.x + 1, r.y + 34, r.w - 2, r.h - 35, g_ui.c.card_bg);

    uint64_t cols = (r.w > 32) ? (r.w - 32) / FONT_WIDTH : 1;
    uint64_t rows = (r.h > 70) ? (r.h - 70) / 20 : 1;
    uint64_t x0 = r.x + 16;
    uint64_t y0 = r.y + 40;

    uint64_t cx = 0;
    uint64_t cy = 0;
    for (size_t i = 0; i < g_ui.text_len; i++) {
        uint8_t ch = g_ui.text_buf[i];
        if (ch == '\n') {
            cx = 0;
            cy++;
            if (cy >= rows) break;
            continue;
        }
        if (ch == '\t') {
            cx += 4 - (cx % 4);
            if (cx >= cols) {
                cx = 0;
                cy++;
            }
            if (cy >= rows) break;
            continue;
        }
        fb_draw_glyph(x0 + cx * FONT_WIDTH, y0 + cy * 20, (char)ch, g_ui.c.white, g_ui.c.card_bg);
        cx++;
        if (cx >= cols) {
            cx = 0;
            cy++;
            if (cy >= rows) break;
        }
    }

    if (cy < rows && cx < cols) {
        fb_fill_rect(x0 + cx * FONT_WIDTH, y0 + cy * 20 + 2, 7, 13, g_ui.c.bar_accent);
    }

    char hint[96];
    ksnprintf(hint, sizeof(hint),
              "Layout: %s (default ABNT2) | Press F2 or click Toggle Layout to switch ABNT2/US",
              kbd_layout_name(kbd_get_layout()));
    fb_draw_string(r.x + 16, r.y + r.h - 24, hint, g_ui.c.muted, g_ui.c.card_bg);
}

static void format_mods(uint8_t m, char out[8]) {
    out[0] = (m & KEY_MOD_SHIFT) ? 'S' : '-';
    out[1] = (m & KEY_MOD_LCTRL) ? 'c' : ((m & KEY_MOD_RCTRL) ? 'C' : '-');
    out[2] = (m & KEY_MOD_LALT)  ? 'a' : '-';
    out[3] = (m & KEY_MOD_RALT)  ? 'G' : '-';
    out[4] = (m & KEY_MOD_CAPS)  ? 'K' : '-';
    out[5] = '\0';
}

static void draw_mod_pill(uint64_t x, uint64_t y, const char *label, bool active) {
    uint32_t bg = active ? g_ui.c.bar_bg : g_ui.c.pad_bg;
    uint32_t fg = active ? g_ui.c.white  : g_ui.c.muted;
    uint64_t w = strlen(label) * FONT_WIDTH + 16;
    fb_fill_rect(x, y, w, 24, bg);
    fb_fill_rect(x, y, w, 1, active ? g_ui.c.bar_accent : g_ui.c.border);
    fb_draw_string(x + 8, y + 4, label, fg, bg);
}

static void draw_hist_card(void) {
    struct ui_rect r = g_ui.hist_card;
    fb_fill_rect(r.x + 1, r.y + 34, r.w - 2, r.h - 35, g_ui.c.card_bg);

    fb_draw_string(r.x + 16, r.y + 38,
                   "#    EVT  KEY      SCAN   MODS  CH",
                   g_ui.c.muted, g_ui.c.card_bg);
    fb_fill_rect(r.x + 16, r.y + 56, r.w - 32, 1, g_ui.c.border);

    size_t max_rows = (r.h > 110) ? (r.h - 110) / 20 : 1;
    if (max_rows > HIST_MAX) max_rows = HIST_MAX;

    for (size_t i = 0; i < g_ui.hist_count && i < max_rows; i++) {
        const struct key_event *ev = &g_ui.hist[i];
        char mods[8];
        format_mods(ev->modifiers, mods);

        char sc_buf[12];
        if (ev->extended) {
            ksnprintf(sc_buf, sizeof(sc_buf), "E0 %02X", ev->scancode);
        } else {
            ksnprintf(sc_buf, sizeof(sc_buf), "   %02X", ev->scancode);
        }

        char ch_buf[8];
        if ((ev->ch >= 0x20 && ev->ch <= 0x7E) || ev->ch >= 0xA0) {
            ch_buf[0] = (char)ev->ch;
            ch_buf[1] = '\0';
        } else if (ev->ch == '\n') {
            ch_buf[0] = '\\'; ch_buf[1] = 'n'; ch_buf[2] = '\0';
        } else if (ev->ch == '\b') {
            ch_buf[0] = '\\'; ch_buf[1] = 'b'; ch_buf[2] = '\0';
        } else if (ev->ch == '\t') {
            ch_buf[0] = '\\'; ch_buf[1] = 't'; ch_buf[2] = '\0';
        } else {
            ch_buf[0] = '-'; ch_buf[1] = '\0';
        }

        char row[80];
        ksnprintf(row, sizeof(row), "%03u  %4s %-8s %s  %s  %s",
                  g_ui.hist_seq[i] % 1000u,
                  ev->pressed ? "DOWN" : "UP",
                  kbd_keycode_name(ev->keycode),
                  sc_buf,
                  mods,
                  ch_buf);
        uint32_t col = ev->pressed ? g_ui.c.ok : g_ui.c.warn;
        fb_draw_string(r.x + 16, r.y + 64 + i * 20, row, col, g_ui.c.card_bg);
    }

    uint8_t m = kbd_modifiers();
    uint64_t py = r.y + r.h - 38;
    uint64_t px = r.x + 16;
    draw_mod_pill(px, py, "SHIFT", (m & KEY_MOD_SHIFT) != 0); px += 64;
    draw_mod_pill(px, py, "LCTL",  (m & KEY_MOD_LCTRL) != 0); px += 56;
    draw_mod_pill(px, py, "RCTL",  (m & KEY_MOD_RCTRL) != 0); px += 56;
    draw_mod_pill(px, py, "ALT",   (m & KEY_MOD_LALT)  != 0); px += 48;
    draw_mod_pill(px, py, "ALTGR", (m & KEY_MOD_RALT)  != 0); px += 64;
    draw_mod_pill(px, py, "CAPS",  (m & KEY_MOD_CAPS)  != 0);
}

static void draw_mouse_stats(void) {
    struct ui_rect r = g_ui.mouse_card;
    char line[64];

    ksnprintf(line, sizeof(line), "Position : (%d, %d)             ", mouse_x(), mouse_y());
    fb_draw_string(r.x + 16, r.y + 40, line, g_ui.c.white, g_ui.c.card_bg);

    ksnprintf(line, sizeof(line), "Delta    : (%d, %d)             ", g_ui.last_dx, g_ui.last_dy);
    fb_draw_string(r.x + 16, r.y + 62, line, g_ui.c.muted, g_ui.c.card_bg);

    uint8_t b = mouse_buttons();
    uint64_t bx = r.x + 16;
    uint64_t by = r.y + 88;
    draw_mod_pill(bx,       by, "LEFT",  (b & MOUSE_BTN_LEFT)   != 0);
    draw_mod_pill(bx + 62,  by, "MID",   (b & MOUSE_BTN_MIDDLE) != 0);
    draw_mod_pill(bx + 116, by, "RIGHT", (b & MOUSE_BTN_RIGHT)  != 0);

    ksnprintf(line, sizeof(line), "Clicks   : L=%u  M=%u  R=%u          ",
              g_ui.clicks_l, g_ui.clicks_m, g_ui.clicks_r);
    fb_draw_string(r.x + 16, r.y + 122, line, g_ui.c.fg, g_ui.c.card_bg);

    ksnprintf(line, sizeof(line), "Target   : %u hits  |  Mouse: %s  ",
              g_ui.target_hits, ps2_mouse_present() ? "OK" : "NO");
    fb_draw_string(r.x + 16, r.y + 144, line, g_ui.c.muted, g_ui.c.card_bg);

    /* Interactive buttons */
    fb_fill_rect(g_ui.toggle_btn.x, g_ui.toggle_btn.y,
                 g_ui.toggle_btn.w, g_ui.toggle_btn.h, g_ui.c.btn_bg);
    fb_fill_rect(g_ui.toggle_btn.x, g_ui.toggle_btn.y,
                 g_ui.toggle_btn.w, 2, g_ui.c.bar_accent);
    fb_draw_string(g_ui.toggle_btn.x + 14, g_ui.toggle_btn.y + 9,
                   "Toggle Layout", g_ui.c.white, g_ui.c.btn_bg);

    fb_fill_rect(g_ui.target_btn.x, g_ui.target_btn.y,
                 g_ui.target_btn.w, g_ui.target_btn.h, g_ui.c.btn_active);
    fb_draw_string(g_ui.target_btn.x + 18, g_ui.target_btn.y + 9,
                   "Click Target", g_ui.c.white, g_ui.c.btn_active);
}

static void draw_mouse_pad_frame(void) {
    struct ui_rect p = g_ui.pad_rect;
    uint32_t light_bg = fb_pack_rgb(0xF1, 0xF5, 0xF9);
    fb_fill_rect(p.x, p.y, p.w, p.h, g_ui.c.pad_bg);
    if (p.h > 30 && p.w > 4) {
        uint64_t half_w = (p.w - 2) / 2;
        fb_fill_rect(p.x + 1 + half_w, p.y + 28, p.w - 2 - half_w, p.h - 29, light_bg);
    }
    fb_fill_rect(p.x, p.y, p.w, 1, g_ui.c.border);
    fb_fill_rect(p.x, p.y + p.h - 1, p.w, 1, g_ui.c.border);
    fb_fill_rect(p.x, p.y, 1, p.h, g_ui.c.border);
    fb_fill_rect(p.x + p.w - 1, p.y, 1, p.h, g_ui.c.border);
    fb_draw_string(p.x + 10, p.y + 8, "Click Pad (L=blue M=green R=red)", g_ui.c.muted, g_ui.c.pad_bg);
}

static void draw_status_bar(void) {
    uint64_t w = fb_width();
    uint64_t y = g_ui.status_y;
    uint32_t sbg = g_ui.c.bar_bg;

    uint64_t ms = pit_uptime_ms();
    uint64_t secs = ms / 1000ULL;
    uint64_t rem  = ms % 1000ULL;
    uint64_t mins = secs / 60ULL;
    uint64_t hrs  = mins / 60ULL;

    char line[128];
    ksnprintf(line, sizeof(line),
              "Up %02lu:%02lu:%02lu.%03lu | Free %lu MiB | Thr %lu | Sw %lu | Pre %lu | Reap %lu     ",
              hrs, mins % 60ULL, secs % 60ULL, rem,
              (pmm_free_page_count() * PAGE_SIZE) / (1024ULL * 1024ULL),
              sched_active_thread_count(),
              sched_context_switches(),
              sched_preempt_count(),
              sched_reaped_count());

    fb_fill_rect(0, y, w, 32, sbg);
    fb_draw_string(16, y + 8, line, g_ui.c.white, sbg);
}

static void ui_init_layout(void) {
    uint64_t w = fb_width();
    uint64_t h = fb_height();
    uint64_t pad = 20;

    g_ui.c.bg         = fb_pack_rgb(0x11, 0x18, 0x27);
    g_ui.c.card_bg    = fb_pack_rgb(0x1E, 0x29, 0x3B);
    g_ui.c.bar_bg     = fb_pack_rgb(0x00, 0x78, 0xD7);
    g_ui.c.bar_accent = fb_pack_rgb(0x00, 0xA4, 0xEF);
    g_ui.c.border     = fb_pack_rgb(0x33, 0x41, 0x55);
    g_ui.c.accent     = fb_pack_rgb(0x38, 0xBD, 0xF8);
    g_ui.c.fg         = fb_pack_rgb(0xE5, 0xE7, 0xEB);
    g_ui.c.muted      = fb_pack_rgb(0x9C, 0xA3, 0xAF);
    g_ui.c.ok         = fb_pack_rgb(0x4A, 0xDE, 0x80);
    g_ui.c.warn       = fb_pack_rgb(0xFB, 0xBF, 0x24);
    g_ui.c.red        = fb_pack_rgb(0xF8, 0x71, 0x71);
    g_ui.c.white      = fb_pack_rgb(0xFF, 0xFF, 0xFF);
    g_ui.c.btn_bg     = fb_pack_rgb(0x25, 0x63, 0xEB);
    g_ui.c.btn_active = fb_pack_rgb(0x0D, 0x94, 0x88);
    g_ui.c.pad_bg     = fb_pack_rgb(0x0F, 0x17, 0x2A);

    g_ui.status_y = h - 32;

    uint64_t content_w = (w > pad * 2) ? (w - pad * 2) : w;
    g_ui.text_card = (struct ui_rect){ pad, 68, content_w, 152 };

    uint64_t lower_y = g_ui.text_card.y + g_ui.text_card.h + pad;
    uint64_t lower_h = (g_ui.status_y > lower_y + pad) ? (g_ui.status_y - lower_y - pad) : 200;
    uint64_t left_w  = (content_w * 56) / 100;
    uint64_t right_x = pad + left_w + pad;
    uint64_t right_w = (content_w > left_w + pad) ? (content_w - left_w - pad) : 200;

    g_ui.hist_card  = (struct ui_rect){ pad, lower_y, left_w, lower_h };
    g_ui.mouse_card = (struct ui_rect){ right_x, lower_y, right_w, lower_h };

    g_ui.toggle_btn = (struct ui_rect){ right_x + 16, lower_y + 174, 134, 34 };
    g_ui.target_btn = (struct ui_rect){ right_x + 162, lower_y + 174, 134, 34 };

    uint64_t pad_y = lower_y + 224;
    uint64_t pad_h = (lower_y + lower_h > pad_y + 16) ? (lower_y + lower_h - pad_y - 16) : 80;
    g_ui.pad_rect   = (struct ui_rect){ right_x + 16, pad_y, right_w - 32, pad_h };

    g_ui.text_len = 0;
    g_ui.hist_count = 0;
    g_ui.next_seq = 1;
    g_ui.last_dx = 0;
    g_ui.last_dy = 0;
    g_ui.clicks_l = 0;
    g_ui.clicks_m = 0;
    g_ui.clicks_r = 0;
    g_ui.target_hits = 0;
}

static void draw_full_dashboard(void) {
    fb_clear(g_ui.c.bg);
    draw_header();
    draw_card_frame(g_ui.text_card,  "TYPED TEXT (ABNT2 / US)");
    draw_card_frame(g_ui.hist_card,  "LAST KEY EVENTS (PRESS & RELEASE)");
    draw_card_frame(g_ui.mouse_card, "PS/2 MOUSE STATE");
    draw_typed_card();
    draw_hist_card();
    draw_mouse_stats();
    draw_mouse_pad_frame();
    draw_status_bar();
}

static void log_key_event_serial(const struct key_event *ev) {
    char ch_str[12];
    if (ev->ch >= 0x80) {
        ch_str[0] = (char)(0xC0u | (ev->ch >> 6));
        ch_str[1] = (char)(0x80u | (ev->ch & 0x3Fu));
        ch_str[2] = '\0';
    } else if (ev->ch >= 0x20 && ev->ch <= 0x7E) {
        ch_str[0] = (char)ev->ch;
        ch_str[1] = '\0';
    } else {
        ch_str[0] = '-';
        ch_str[1] = '\0';
    }

    char msg[128];
    ksnprintf(msg, sizeof(msg),
              "[KEY] %s key=%s scan=0x%02x ext=%u mods=0x%02x layout=%s ch=%s\n",
              ev->pressed ? "DOWN" : "UP",
              kbd_keycode_name(ev->keycode),
              ev->scancode,
              ev->extended,
              ev->modifiers,
              kbd_layout_name(kbd_get_layout()),
              ch_str);
    serial_puts(msg);
}

static void push_history(const struct key_event *ev) {
    size_t move_count = (g_ui.hist_count < HIST_MAX) ? g_ui.hist_count : (HIST_MAX - 1);
    for (size_t i = move_count; i > 0; i--) {
        g_ui.hist[i] = g_ui.hist[i - 1];
        g_ui.hist_seq[i] = g_ui.hist_seq[i - 1];
    }
    g_ui.hist[0] = *ev;
    g_ui.hist_seq[0] = g_ui.next_seq++;
    if (g_ui.hist_count < HIST_MAX) {
        g_ui.hist_count++;
    }
}

static void handle_key_event(const struct key_event *ev) {
    log_key_event_serial(ev);
    push_history(ev);

    bool layout_changed = false;
    if (ev->pressed && ev->keycode == KEY_F2) {
        kbd_toggle_layout();
        layout_changed = true;
        char msg[64];
        ksnprintf(msg, sizeof(msg), "[LAYOUT] Switched to %s\n",
                  kbd_layout_name(kbd_get_layout()));
        serial_puts(msg);
    }

    if (ev->pressed) {
        if (ev->ch == '\b') {
            if (g_ui.text_len > 0) {
                g_ui.text_len--;
            }
        } else if (ev->ch != 0) {
            if (g_ui.text_len + 1 < TEXT_BUF_MAX) {
                g_ui.text_buf[g_ui.text_len++] = ev->ch;
            }
        }
    }

    cursor_hide();
    if (layout_changed) {
        draw_header();
    }
    draw_typed_card();
    draw_hist_card();
    cursor_show();
}

static void handle_mouse_event(const struct mouse_event *ev) {
    g_ui.last_dx = ev->dx;
    g_ui.last_dy = ev->dy;

    bool layout_changed = false;
    cursor_hide();

    if (ev->changed) {
        char msg[128];
        ksnprintf(msg, sizeof(msg),
                  "[MOUSE] pos=(%d,%d) delta=(%d,%d) buttons=0x%02x changed=0x%02x\n",
                  ev->x, ev->y, ev->dx, ev->dy, ev->buttons, ev->changed);
        serial_puts(msg);

        if ((ev->changed & MOUSE_BTN_LEFT) && (ev->buttons & MOUSE_BTN_LEFT)) {
            g_ui.clicks_l++;
            if (point_in_rect(ev->x, ev->y, g_ui.toggle_btn)) {
                kbd_toggle_layout();
                layout_changed = true;
            } else if (point_in_rect(ev->x, ev->y, g_ui.target_btn)) {
                g_ui.target_hits++;
            } else if (point_in_rect(ev->x, ev->y, g_ui.pad_rect)) {
                fb_fill_rect((uint64_t)ev->x - 3, (uint64_t)ev->y - 3, 7, 7, g_ui.c.bar_accent);
            }
        }
        if ((ev->changed & MOUSE_BTN_MIDDLE) && (ev->buttons & MOUSE_BTN_MIDDLE)) {
            g_ui.clicks_m++;
            if (point_in_rect(ev->x, ev->y, g_ui.pad_rect)) {
                fb_fill_rect((uint64_t)ev->x - 3, (uint64_t)ev->y - 3, 7, 7, g_ui.c.ok);
            }
        }
        if ((ev->changed & MOUSE_BTN_RIGHT) && (ev->buttons & MOUSE_BTN_RIGHT)) {
            g_ui.clicks_r++;
            if (point_in_rect(ev->x, ev->y, g_ui.pad_rect)) {
                fb_fill_rect((uint64_t)ev->x - 3, (uint64_t)ev->y - 3, 7, 7, g_ui.c.red);
            }
        }
    } else if (ev->dx != 0 || ev->dy != 0) {
        char msg[96];
        ksnprintf(msg, sizeof(msg),
                  "[MOUSE] move pos=(%d,%d) delta=(%d,%d)\n",
                  ev->x, ev->y, ev->dx, ev->dy);
        serial_puts(msg);
    }

    if (layout_changed) {
        draw_header();
        draw_typed_card();
    }
    draw_mouse_stats();
    g_cursor_x = ev->x;
    g_cursor_y = ev->y;
    cursor_show();
}

static void draw_shell_header(void) {
    uint64_t w = fb_width();
    uint32_t bar_bg     = fb_pack_rgb(0x00, 0x78, 0xD7);
    uint32_t bar_accent = fb_pack_rgb(0x00, 0xA4, 0xEF);
    uint32_t white      = fb_pack_rgb(0xFF, 0xFF, 0xFF);
    uint32_t tile_br    = fb_pack_rgb(0xE1, 0xF5, 0xFE);

    fb_fill_rect(0, 0, w, 44, bar_bg);
    fb_fill_rect(0, 44, w, 2, bar_accent);

    logo_draw_fb_graded(18, 14, 3);

    fb_draw_string(52, 14, "BrunOS  |  brunsh", white, bar_bg);

    char badge[40];
    ksnprintf(badge, sizeof(badge), "[%s]  F2: Layout", kbd_layout_name(kbd_get_layout()));
    size_t blen = strlen(badge);
    uint64_t bx = (w > blen * FONT_WIDTH + 20) ? (w - blen * FONT_WIDTH - 20) : 20;
    fb_draw_string(bx, 14, badge, tile_br, bar_bg);
}

static bool run_shell_mode(void) {
    uint32_t bg = fb_pack_rgb(0x11, 0x18, 0x27);
    uint32_t fg = fb_pack_rgb(0xE5, 0xE7, 0xEB);

    fb_clear(bg);
    draw_shell_header();
    console_init(16, 60, fg, bg);
    tty_set_screen_enabled(true);

    serial_puts("[BrunOS] Booting into brunsh (Ring 3)\n");
    int64_t shell_pid = process_spawn_path("/initrd/bin/brunsh.elf", 0, NULL);
    if (shell_pid < 0) {
        kprintf("[FATAL] Failed to spawn /initrd/bin/brunsh.elf (%ld)\n", shell_pid);
        halt_forever();
    }

    for (;;) {
        if (gui_wants_desktop()) {
            tty_set_screen_enabled(false);
            console_disable();
            (void)thread_kill((uint64_t)shell_pid, 0);
            int st = 0;
            (void)thread_join_status((uint64_t)shell_pid, &st);
            return true;
        }
        int exit_st = 0;
        if (thread_try_join_status((uint64_t)shell_pid, &exit_st)) {
            if (gui_is_initialized()) {
                tty_set_screen_enabled(false);
                console_disable();
                return true;
            }
            const char *msg = "\n[brunsh exited; restarting shell]\n";
            console_write(msg, strlen(msg));
            serial_puts(msg);
            shell_pid = process_spawn_path("/initrd/bin/brunsh.elf", 0, NULL);
            if (shell_pid < 0) {
                kprintf("[FATAL] Failed to respawn /initrd/bin/brunsh.elf (%ld)\n", shell_pid);
                halt_forever();
            }
        }
        ps2_poll_service();
        tty_poll_input();
        if (tty_consume_layout_changed()) {
            draw_shell_header();
        }
        thread_sleep_ms(10);
    }
}

static void run_gui_mode(void) {
    tty_set_screen_enabled(false);
    gui_init();
    gui_benchmark_full_redraw();

    serial_puts("[BrunOS] Booting into GUI desktop\n");

    for (;;) {
        while (!gui_wants_shell()) {
            gui_step();
            gui_compose();
            thread_sleep_ms(10);
        }

        gui_suspend();
        bool back = run_shell_mode();
        if (!back) {
            break;
        }
        tty_set_screen_enabled(false);
        console_disable();
        gui_resume();
    }
}

static void do_reboot_hw(void) {
    serial_puts("[SYS] Reboot requested\n");
    __asm__ volatile("cli");
    for (uint32_t i = 0; i < 100000u; i++) {
        if ((inb(0x64) & 0x02u) == 0) break;
    }
    outb(0x64, 0xFE);
    io_wait();
    outb(0xCF9, 0x02);
    io_wait();
    outb(0xCF9, 0x06);
    io_wait();
    halt_forever();
}

static void run_hwinfo_mode(void) {
    tty_set_screen_enabled(false);
    console_disable();

    static struct brunos_hwinfo hw;
    hwinfo_collect(&hw);

    uint64_t w = fb_width();
    uint64_t h = fb_height();
    uint32_t bg     = fb_pack_rgb(0x0B, 0x12, 0x20);
    uint32_t bar    = fb_pack_rgb(0x00, 0x78, 0xD7);
    uint32_t acc    = fb_pack_rgb(0x38, 0xBD, 0xF8);
    uint32_t card   = fb_pack_rgb(0x16, 0x20, 0x32);
    uint32_t rowalt = fb_pack_rgb(0x1E, 0x29, 0x3B);
    uint32_t white  = fb_pack_rgb(0xFF, 0xFF, 0xFF);
    uint32_t fg     = fb_pack_rgb(0xE5, 0xE7, 0xEB);
    uint32_t muted  = fb_pack_rgb(0x94, 0xA3, 0xB8);
    uint32_t ok     = fb_pack_rgb(0x4A, 0xDE, 0x80);
    uint32_t warn   = fb_pack_rgb(0xFB, 0xBF, 0x24);

    fb_clear(bg);
    fb_fill_rect(0, 0, w, 46, bar);
    fb_fill_rect(0, 44, w, 2, acc);
    logo_draw_fb_graded(18, 15, 3);
    fb_draw_string(52, 14, "BrunOS  |  Hardware Info (Real PC Diagnostics)", white, bar);

    uint64_t y = 60;
    char line[160];
    uint64_t tot_mib  = (hw.total_pages * hw.page_size) / (1024ULL * 1024ULL);
    uint64_t free_mib = (hw.free_pages * hw.page_size) / (1024ULL * 1024ULL);
    uint64_t hi_mib   = (hw.above_4g_pages * hw.page_size) / (1024ULL * 1024ULL);

    ksnprintf(line, sizeof(line), "CPU     : %s (%s, Fam %u Mod %u Step %u, %u logical CPUs)",
              hw.cpu_brand, hw.cpu_vendor, hw.cpu_family, hw.cpu_model,
              hw.cpu_stepping, hw.logical_cpus);
    fb_draw_string(20, y, line, white, bg); y += 18;

    ksnprintf(line, sizeof(line), "RAM     : %lu MiB usable (%lu MiB free, %lu MiB >4 GiB, %lu memmap entries, max=0x%012lx)",
              tot_mib, free_mib, hi_mib, hw.memmap_entries, hw.highest_phys);
    fb_draw_string(20, y, line, acc, bg); y += 18;

    ksnprintf(line, sizeof(line), "Display : %lux%lux%u  pitch=%lu B  RGB=%u/%u/%u shifts=%u/%u/%u  PAT=%s",
              hw.fb_width, hw.fb_height, hw.fb_bpp, hw.fb_pitch,
              hw.fb_r_size, hw.fb_g_size, hw.fb_b_size,
              hw.fb_r_shift, hw.fb_g_shift, hw.fb_b_shift,
              hw.fb_pat_wc ? "WC" : "off");
    fb_draw_string(20, y, line, fg, bg); y += 18;

    ksnprintf(line, sizeof(line), "Devices : PS2=%s KBD=%s MOUSE=%s | AC97=%s (%u Hz) | Safe=%s",
              hw.ps2_ctrl ? "OK" : "NO",
              hw.ps2_kbd ? "OK" : "LEGACY",
              hw.ps2_mouse ? "OK" : "NO",
              hw.ac97_ok ? "OK" : (hw.noaudio ? "OFF" : "NO"),
              hw.ac97_ok ? hw.ac97_rate : 0u,
              hw.safe_mode ? "YES" : "NO");
    fb_draw_string(20, y, line, fg, bg); y += 18;

    ksnprintf(line, sizeof(line), "Storage : %s  (ATA drives: %u)",
              hw.disk_status, hw.ata_count);
    fb_draw_string(20, y, line, hw.disk_mounted ? ok : warn, bg); y += 22;

    for (uint32_t i = 0; i < hw.ata_count && y + 40 < h; i++) {
        const struct brunos_ata_entry *a = &hw.ata[i];
        ksnprintf(line, sizeof(line), "  ATA %u (ch%u/%u): %s  %lu MiB  label='%s'  %s",
                  i, a->channel, a->slave, a->model[0] ? a->model : "ATA-HDD",
                  (a->sectors * 512ULL) / (1024ULL * 1024ULL),
                  a->label[0] ? a->label : "-",
                  a->mounted_rw ? "[MOUNTED RW]" : "[UNTOUCHED]");
        fb_draw_string(20, y, line, a->mounted_rw ? ok : muted, bg);
        y += 16;
    }

    y += 8;
    ksnprintf(line, sizeof(line), "PCI Devices (%u detected):", hw.pci_count);
    fb_draw_string(20, y, line, acc, bg); y += 20;

    fb_fill_rect(20, y, (w > 40) ? (w - 40) : w, 20, bar);
    fb_draw_string(28, y + 2, "BUS:DV.F   VID :DID    CLS:SB  IRQ  TYPE", white, bar);
    y += 20;

    uint32_t max_rows = (h > y + 44) ? (uint32_t)((h - y - 44) / 18) : 0;
    for (uint32_t i = 0; i < hw.pci_count && i < max_rows; i++) {
        const struct brunos_pci_entry *p = &hw.pci[i];
        uint32_t rbg = (i & 1u) ? rowalt : card;
        fb_fill_rect(20, y, (w > 40) ? (w - 40) : w, 18, rbg);
        ksnprintf(line, sizeof(line), "%02X:%02X.%u    %04X:%04X   %02X :%02X  %3u  %s",
                  p->bus, p->slot, p->func,
                  p->vendor_id, p->device_id,
                  p->class_code, p->subclass,
                  p->irq_line,
                  hwinfo_pci_class_name(p->class_code, p->subclass));
        fb_draw_string(28, y + 1, line, fg, rbg);
        y += 18;
    }

    fb_fill_rect(0, h - 30, w, 30, bar);
    fb_draw_string(20, h - 22, "Keys: [D] Desktop   [Enter/Esc] Shell   [R] Reboot", white, bar);
    kprintf("[HWINFO] Screen ready: cpu='%s' ram=%luMiB (>4G=%luMiB) pci=%u\n",
            hw.cpu_brand, tot_mib, hi_mib, hw.pci_count);

    for (;;) {
        struct key_event kev;
        while (kbd_pop_event(&kev)) {
            if (!kev.pressed) continue;
            if (kev.keycode == KEY_ENTER || kev.keycode == KEY_ESC) {
                if (run_shell_mode()) {
                    run_gui_mode();
                }
                return;
            }
            if (kev.ch == 'd' || kev.ch == 'D') {
                run_gui_mode();
                return;
            }
            if (kev.ch == 'r' || kev.ch == 'R') {
                do_reboot_hw();
            }
        }
        thread_sleep_ms(20);
    }
}

static void draw_inputdiag_screen(const struct brunos_input_diag *d) {
    uint64_t w = fb_width();
    uint64_t h = fb_height();
    uint32_t bg     = fb_pack_rgb(0x0B, 0x12, 0x20);
    uint32_t bar    = fb_pack_rgb(0x00, 0x78, 0xD7);
    uint32_t acc    = fb_pack_rgb(0x38, 0xBD, 0xF8);
    uint32_t card   = fb_pack_rgb(0x16, 0x20, 0x32);
    uint32_t rowalt = fb_pack_rgb(0x1E, 0x29, 0x3B);
    uint32_t white  = fb_pack_rgb(0xFF, 0xFF, 0xFF);
    uint32_t fg     = fb_pack_rgb(0xE5, 0xE7, 0xEB);
    uint32_t muted  = fb_pack_rgb(0x94, 0xA3, 0xB8);
    uint32_t ok     = fb_pack_rgb(0x4A, 0xDE, 0x80);
    uint32_t warn   = fb_pack_rgb(0xFB, 0xBF, 0x24);
    uint32_t err    = fb_pack_rgb(0xF8, 0x71, 0x71);

    fb_clear(bg);
    fb_fill_rect(0, 0, w, 44, bar);
    fb_fill_rect(0, 42, w, 2, acc);
    logo_draw_fb_graded(18, 14, 3);
    fb_draw_string(52, 13, "BrunOS  |  Input Diagnostics (PS/2 Raw Packets & Errors)", white, bar);

    char line[160];
    uint64_t y = 56;
    ksnprintf(line, sizeof(line),
              "PS/2: CTRL=%s KBD=%s MOUSE=%s [%s, ID 0x%02x, %uB, cyc=%u]  |  USB: K=%u M=%u",
              d->ps2_ctrl ? "OK" : "NO",
              d->ps2_kbd ? "OK" : "LEG",
              d->ps2_mouse ? "OK" : "NO",
              d->touchpad_name[0] ? d->touchpad_name : "Standard PS/2",
              d->mouse_id, d->pkt_size, d->cycle,
              d->usb_kbd_count, d->usb_mouse_count);
    fb_draw_string(20, y, line, white, bg); y += 20;

    ksnprintf(line, sizeof(line),
              "Cursor: (%d, %d)   Buttons: [%c %c %c]   Layout: %s",
              d->mouse_x, d->mouse_y,
              (d->buttons & MOUSE_BTN_LEFT) ? 'L' : '-',
              (d->buttons & MOUSE_BTN_MIDDLE) ? 'M' : '-',
              (d->buttons & MOUSE_BTN_RIGHT) ? 'R' : '-',
              kbd_layout_name(kbd_get_layout()));
    fb_draw_string(20, y, line, acc, bg); y += 24;

    /* Error & Traffic Counter Card */
    uint64_t cw = (w > 40) ? (w - 40) : w;
    fb_fill_rect(20, y, cw, 62, card);
    fb_fill_rect(20, y, cw, 2, acc);
    ksnprintf(line, sizeof(line),
              "PS/2 Bytes: %-7lu  PS/2 Valid: %-7lu  USB Pkts: %-7lu  Resyncs: %-5lu",
              d->total_bytes, d->total_packets, d->usb_packets, d->resync_count);
    fb_draw_string(30, y + 12, line,
                   (d->resync_count || d->overflow_count) ? warn : ok, card);

    ksnprintf(line, sizeof(line),
              "Ovf: %-5lu  Quarant: %-5lu  StatErr: %-4lu  BATRst: %-4lu  ACK: %-4lu  Drop: %-4lu",
              d->overflow_count, d->quarantine_drops, d->status_err_count,
              d->bat_reset_count, d->ack_discard_count, d->queue_drop_count);
    fb_draw_string(30, y + 34, line,
                   (d->status_err_count || d->non_aux_count || d->bat_reset_count || d->queue_drop_count) ? err : fg,
                   card);
    y += 76;

    fb_draw_string(20, y, "Recent Raw Packets (newest first):", acc, bg); y += 20;
    fb_fill_rect(20, y, cw, 20, bar);
    fb_draw_string(28, y + 2, "TIME(ms)   RAW BYTES        FLAGS     DX     DY     STATUS", white, bar);
    y += 20;

    uint32_t max_rows = (h > y + 42) ? (uint32_t)((h - y - 42) / 18) : 0;
    if (d->pkt_count == 0) {
        fb_fill_rect(20, y, cw, 22, card);
        fb_draw_string(28, y + 3, "(No mouse packets received yet -- move touchpad or mouse)", muted, card);
    } else {
        uint32_t shown = 0;
        for (int i = (int)d->pkt_count - 1; i >= 0 && shown < max_rows; i--, shown++) {
            const struct brunos_raw_pkt *p = &d->pkts[i];
            uint32_t rbg = (shown & 1u) ? rowalt : card;
            fb_fill_rect(20, y, cw, 18, rbg);

            char hexbuf[20];
            if (p->len >= 4) {
                ksnprintf(hexbuf, sizeof(hexbuf), "%02X %02X %02X %02X",
                          p->bytes[0], p->bytes[1], p->bytes[2], p->bytes[3]);
            } else if (p->len == 3) {
                ksnprintf(hexbuf, sizeof(hexbuf), "%02X %02X %02X   ",
                          p->bytes[0], p->bytes[1], p->bytes[2]);
            } else if (p->len == 2) {
                ksnprintf(hexbuf, sizeof(hexbuf), "%02X %02X      ",
                          p->bytes[0], p->bytes[1]);
            } else {
                ksnprintf(hexbuf, sizeof(hexbuf), "%02X         ", p->bytes[0]);
            }

            const char *st = "OK";
            uint32_t scol = ok;
            if (p->err_flags & INPUT_PKT_ERR_USB)      { st = "USB";      scol = acc; }
            else if (p->err_flags & INPUT_PKT_ERR_BAT) { st = "BAT_RST";  scol = err; }
            else if (p->err_flags & INPUT_PKT_ERR_STATUS)   { st = "STAT_ERR"; scol = err; }
            else if (p->err_flags & INPUT_PKT_ERR_OVERFLOW) { st = "OVERFLOW"; scol = warn; }
            else if (p->err_flags & INPUT_PKT_ERR_SANITY)   { st = "SANITY";   scol = warn; }
            else if (p->err_flags & INPUT_PKT_ERR_QUARANTINE) { st = "QUARANT"; scol = warn; }
            else if (p->err_flags & INPUT_PKT_ERR_RESYNC)     { st = "RESYNC";  scol = warn; }
            else if (p->err_flags & INPUT_PKT_ERR_ACK)      { st = "ACK_DROP"; scol = muted; }

            uint8_t b0 = p->bytes[0];
            char fl[10];
            fl[0] = (b0 & 0x80u) ? 'Y' : '.';
            fl[1] = (b0 & 0x40u) ? 'X' : '.';
            fl[2] = (b0 & 0x20u) ? 'y' : '.';
            fl[3] = (b0 & 0x10u) ? 'x' : '.';
            fl[4] = (b0 & 0x08u) ? '1' : '0';
            fl[5] = (b0 & 0x04u) ? 'M' : '.';
            fl[6] = (b0 & 0x02u) ? 'R' : '.';
            fl[7] = (b0 & 0x01u) ? 'L' : '.';
            fl[8] = '\0';

            ksnprintf(line, sizeof(line), "%8lu   %-14s   %s  %5d  %5d   %s",
                      p->ts_ms, hexbuf, fl, (int)p->dx, (int)p->dy, st);
            fb_draw_string(28, y + 1, line, p->valid ? fg : scol, rbg);
            y += 18;
        }
    }

    fb_fill_rect(0, h - 30, w, 30, bar);
    fb_draw_string(20, h - 22, "Keys: [C] Clear Counters   [D] Desktop   [Enter/Esc] Shell   [R] Reboot", white, bar);
}

static void run_inputdiag_mode(void) {
    tty_set_screen_enabled(false);
    console_disable();

    static struct brunos_input_diag diag;
    mouse_get_diag(&diag);
    draw_inputdiag_screen(&diag);
    kprintf("[INPUTDIAG] Screen ready\n");

    uint64_t last_bytes = diag.total_bytes;
    uint64_t last_pkts = diag.total_packets;
    uint64_t last_errs = diag.resync_count + diag.overflow_count + diag.status_err_count +
                         diag.non_aux_count + diag.bat_reset_count + diag.ack_discard_count;
    uint64_t last_refresh = pit_uptime_ms();

    for (;;) {
        ps2_poll_service();
        bool force = false;
        struct key_event kev;
        while (kbd_pop_event(&kev)) {
            if (!kev.pressed) continue;
            if (kev.ch == 'c' || kev.ch == 'C') {
                mouse_reset_diag();
                force = true;
            } else if (kev.keycode == KEY_ENTER || kev.keycode == KEY_ESC) {
                if (run_shell_mode()) {
                    run_gui_mode();
                }
                return;
            } else if (kev.ch == 'd' || kev.ch == 'D') {
                run_gui_mode();
                return;
            } else if (kev.ch == 'r' || kev.ch == 'R') {
                do_reboot_hw();
            }
        }

        uint64_t now = pit_uptime_ms();
        if (force || (now - last_refresh) >= 60ULL) {
            mouse_get_diag(&diag);
            uint64_t errs = diag.resync_count + diag.overflow_count + diag.status_err_count +
                            diag.non_aux_count + diag.bat_reset_count + diag.ack_discard_count;
            if (force || diag.total_bytes != last_bytes || diag.total_packets != last_pkts || errs != last_errs) {
                last_bytes = diag.total_bytes;
                last_pkts = diag.total_packets;
                last_errs = errs;
                draw_inputdiag_screen(&diag);
            }
            last_refresh = now;
        }
        thread_sleep_ms(20);
    }
}

static void init_thread(void *arg) {
    (void)arg;

    if (!g_disable_usb && xhci_controller_count() > 0) {
        usb_enumerate_initial();
        usb_start_poll_thread();
    }

    if (g_boot_mode == BOOT_MODE_INPUTDIAG) {
        run_inputdiag_mode();
        return;
    }
    if (g_boot_mode == BOOT_MODE_HWINFO) {
        run_hwinfo_mode();
        return;
    }
    if (g_boot_mode == BOOT_MODE_GUI) {
        if (g_verbose_boot) {
            thread_sleep_ms(800);
        }
        console_disable();
        run_gui_mode();
        return;
    }
    if (g_boot_mode == BOOT_MODE_SHELL) {
        if (run_shell_mode()) {
            run_gui_mode();
        }
        return;
    }

    tty_set_screen_enabled(false);
    console_disable();
    sched_run_tests();
    user_run_tests();

    ui_init_layout();
    draw_full_dashboard();
    cursor_move(mouse_x(), mouse_y());

    uint64_t last_status_ms = pit_uptime_ms();
    for (;;) {
        bool did_work = false;

        struct key_event kev;
        while (kbd_pop_event(&kev)) {
            handle_key_event(&kev);
            did_work = true;
        }

        struct mouse_event mev;
        while (mouse_pop_event(&mev)) {
            handle_mouse_event(&mev);
            did_work = true;
        }

        uint64_t now = pit_uptime_ms();
        if (now - last_status_ms >= 100) {
            cursor_hide();
            draw_status_bar();
            cursor_show();
            last_status_ms = now;
        }

        if (!did_work) {
            thread_sleep_ms(10);
        }
    }
}

void kmain(void) {
    serial_init();
    serial_puts("[BrunOS] Kernel entry reached (x86_64 long mode)\n");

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

    /* Enable verbose on-screen boot log immediately on the framebuffer. */
    uint32_t boot_bg = fb_pack_rgb(0x0B, 0x12, 0x20);
    uint32_t boot_fg = fb_pack_rgb(0xE5, 0xE7, 0xEB);
    fb_clear(boot_bg);
    console_init(16, 16, boot_fg, boot_bg);

    if (hhdm_request.response == NULL || memmap_request.response == NULL ||
        exec_addr_request.response == NULL) {
        kprintf("[FATAL] Missing HHDM, memmap, or executable address response.\n");
        halt_forever();
    }

    kprintf("=== BrunOS Verbose Boot Log ===\n");
    kprintf("Framebuffer  : %lux%lux%u, pitch %lu bytes, addr %p\n",
            fb_width(), fb_height(), (unsigned)fb_bpp(), fb_pitch(), fb_address());
    kprintf("HHDM offset  : 0x%016lx\n", hhdm_request.response->offset);

    const char *cmdline = (cmdline_request.response != NULL) ? cmdline_request.response->cmdline : NULL;
    if (cmdline_has_token(cmdline, "mode=inputdiag")) {
        g_boot_mode = BOOT_MODE_INPUTDIAG;
    } else if (cmdline_has_token(cmdline, "mode=hwinfo")) {
        g_boot_mode = BOOT_MODE_HWINFO;
    } else if (cmdline_has_token(cmdline, "mode=test")) {
        g_boot_mode = BOOT_MODE_TEST;
    } else if (cmdline_has_token(cmdline, "mode=shell")) {
        g_boot_mode = BOOT_MODE_SHELL;
    } else {
        g_boot_mode = BOOT_MODE_GUI;
    }
    g_safe_mode     = cmdline_has_token(cmdline, "safe");
    g_disable_disk  = g_safe_mode || cmdline_has_token(cmdline, "nodisk");
    g_disable_audio = g_safe_mode || cmdline_has_token(cmdline, "noaudio");
    g_disable_usb   = g_safe_mode || cmdline_has_token(cmdline, "nousb");
    g_verbose_boot  = g_safe_mode || cmdline_has_token(cmdline, "verbose");

    hwinfo_set_boot_flags(g_safe_mode, g_disable_disk, g_disable_audio);
    gui_set_safe_mode(g_safe_mode);

    const char *mode_name = (g_boot_mode == BOOT_MODE_INPUTDIAG) ? "inputdiag" :
                            (g_boot_mode == BOOT_MODE_HWINFO ? "hwinfo" :
                            (g_boot_mode == BOOT_MODE_TEST ? "test" :
                            (g_boot_mode == BOOT_MODE_SHELL ? "shell" : "gui")));
    kprintf("Boot mode    : %s (cmdline: %s)\n", mode_name, cmdline ? cmdline : "<none>");
    if (g_safe_mode) {
        kprintf("[SAFE] Safe mode active: disk, audio & USB takeover disabled\n");
    }

    gdt_init();
    kprintf("[OK] GDT + TSS loaded (kernel/user descriptors + IST1 for #DF)\n");
    idt_init();
    kprintf("[OK] IDT loaded (256 entries, 32 exception handlers)\n");
    pic_init();
    kprintf("[OK] PIC remapped (IRQ 0-7 -> 32-39, IRQ 8-15 -> 40-47, spurious 7/15 handled)\n");
    pit_init(1000);
    kprintf("[OK] PIT initialized at %u Hz (1 ms tick, divisor %u)\n",
            pit_frequency(), pit_divisor());
    rtc_init();

    pmm_init(memmap_request.response, hhdm_request.response->offset);
    kprintf("[OK] PMM ready: %lu usable pages (%lu MiB, %lu MiB >4G), %lu free, bitmap %lu KiB\n",
            pmm_total_usable_pages(),
            (pmm_total_usable_pages() * PAGE_SIZE) / (1024ULL * 1024ULL),
            (pmm_above_4g_pages() * PAGE_SIZE) / (1024ULL * 1024ULL),
            pmm_free_page_count(),
            pmm_bitmap_bytes() / 1024ULL);

    vmm_init(memmap_request.response, exec_addr_request.response, fb,
             hhdm_request.response->offset);
    kprintf("[OK] VMM active: own CR3=0x%016lx, kernel W^X, NX=%s, PAT=%s\n",
            vmm_cr3(), vmm_nx_enabled() ? "on" : "off",
            vmm_pat_wc_enabled() ? "WC" : "off");

    heap_init(256u * 1024u);
    kprintf("[OK] Heap ready at 0x%016lx (%lu KiB initial, %lu B free)\n",
            KHEAP_BASE, (uint64_t)(heap_total_bytes() / 1024u), (uint64_t)heap_free_bytes());

    if (g_boot_mode == BOOT_MODE_TEST) {
        mm_run_stress_tests();
    }

    pci_enumerate_all();
    kprintf("[OK] PCI bus scan complete: %d device(s) found\n", pci_device_count());

    vfs_init(module_request.response, g_disable_disk);
    if (vfs_disk_mounted()) {
        rtc_load_config();
    }
    tty_init();

    ps2_init((int32_t)fb_width(), (int32_t)fb_height());
    kprintf("[OK] PS/2 initialized: ctrl=%s kbd=%s(%s) mouse=%s\n",
            ps2_ctrl_present() ? "ok" : "missing",
            ps2_kbd_present() ? "ok" : "legacy/timeout",
            kbd_layout_name(kbd_get_layout()),
            ps2_mouse_present() ? "present" : "missing");

    if (g_disable_usb) {
        kprintf("[INFO] USB xHCI takeover skipped (safe/nousb mode; BIOS legacy preserved)\n");
    } else {
        xhci_init();
    }

    if (g_disable_audio) {
        kprintf("[INFO] Audio probing skipped (safe/noaudio mode)\n");
    } else {
        ac97_init();
    }
    audio_mixer_init();

    fpu_init();
    kprintf("[OK] FPU/SSE enabled (OSFXSR + OSXMMEXCPT, clean fxsave template)\n");
    syscall_init();
    if (bootloader_info_request.response != NULL) {
        syscall_set_bootloader_info(bootloader_info_request.response->name,
                                    bootloader_info_request.response->version);
    }
    kprintf("[OK] SYSCALL/SYSRET enabled (STAR/LSTAR/FMASK + canonical check)\n");

    sched_init();
    if (!g_disable_audio) {
        audio_mixer_start_thread();
    }
    if (thread_create("init", init_thread, NULL) == UINT64_MAX) {
        serial_puts("[FATAL] Failed to create init kernel thread.\n");
        halt_forever();
    }
    kprintf("[OK] Scheduler initialized (idle + init threads, guarded stacks); entering scheduler.\n");

    sched_start();
}

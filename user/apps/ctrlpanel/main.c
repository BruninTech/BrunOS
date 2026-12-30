#include <brunos/gui.h>
#include <brunos/input.h>
#include <brunos/syscall.h>
#include <brunos/sysinfo.h>
#include <brunos/theme.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define WIN_W       520
#define WIN_H       360
#define TASKBAR_H   38
#define ITEM_COUNT  5

#define CARD_X      18
#define CARD_W      (WIN_W - 36)
#define CARD_Y0     64
#define CARD_H      48
#define CARD_GAP    8

struct cp_item {
    const char *title;
    const char *desc;
    const char *path;
    uint32_t    swatch;
};

static const struct cp_item g_items[ITEM_COUNT] = {
    { "Theme Settings",       "Colors, Dark/Light/Luna XP presets & wallpaper", "/initrd/bin/wallpaper.elf", 0x00EC4899u },
    { "Date & Time Settings", "Timezone offset & UTC/Local hardware clock",     "/initrd/bin/timeset.elf",   0x00F59E0Bu },
    { "Hardware Info",        "CPU, memory map, display & PCI devices",         "/initrd/bin/hwinfo.elf",    0x0022C55Eu },
    { "Input Diagnostics",    "Raw PS/2 packets, USB HID & error counters",     "/initrd/bin/inputdiag.elf", 0x0038BDF8u },
    { "About BrunOS",         "System version, memory & keyboard shortcuts",    "/initrd/bin/about.elf",     0x000078D7u },
};

static struct win_info g_win;
static struct brunos_theme g_theme;
static int g_sel = 0;

static int pt_in(int32_t px, int32_t py, int32_t x, int32_t y, int32_t w, int32_t h) {
    return px >= x && px < x + w && py >= y && py < y + h;
}

static void render(void) {
    gfx_fill_rect(&g_win, 0, 0, WIN_W, WIN_H, g_theme.win_bg);

    gfx_fill_rect(&g_win, 0, 0, WIN_W, 50, g_theme.title_active);
    gfx_fill_rect(&g_win, 0, 48, WIN_W, 2, g_theme.border_active);
    gfx_draw_text(&g_win, 18, 8,  "Control Panel", g_theme.title_text, g_theme.title_active);
    gfx_draw_text(&g_win, 18, 28, "System settings & diagnostics",
                  theme_blend(g_theme.title_active, g_theme.title_text, 85u),
                  g_theme.title_active);

    for (int i = 0; i < ITEM_COUNT; i++) {
        int32_t y = CARD_Y0 + i * (CARD_H + CARD_GAP);
        int sel = (i == g_sel);
        uint32_t bg = sel ? theme_blend(g_theme.panel_bg, g_theme.accent, 22u) : g_theme.panel_bg;
        uint32_t bdr = sel ? g_theme.border_active : g_theme.border_inactive;
        uint32_t fg = theme_contrast_text(bg);
        uint32_t sub = theme_blend(bg, fg, 68u);

        gfx_fill_rect(&g_win, CARD_X, y, CARD_W, CARD_H, bg);
        gfx_draw_border(&g_win, CARD_X, y, CARD_W, CARD_H, bdr);

        /* Colored badge icon */
        gfx_fill_rect(&g_win, CARD_X + 12, y + 10, 28, 28, g_items[i].swatch);
        gfx_draw_border(&g_win, CARD_X + 12, y + 10, 28, 28, 0x00000000u);
        char num[4] = { (char)('1' + i), '\0' };
        gfx_draw_text(&g_win, CARD_X + 22, y + 16, num,
                      theme_contrast_text(g_items[i].swatch), g_items[i].swatch);

        gfx_draw_text(&g_win, CARD_X + 52, y + 7,  g_items[i].title, fg, bg);
        gfx_draw_text(&g_win, CARD_X + 52, y + 25, g_items[i].desc, sub, bg);
        gfx_draw_text(&g_win, CARD_X + CARD_W - 22, y + 16, ">", sub, bg);
    }

    gfx_draw_text(&g_win, 18, WIN_H - 22,
                  "Click or press 1-5 / Enter to open  |  Esc to close",
                  g_theme.text_muted, g_theme.win_bg);
    gfx_draw_border(&g_win, 0, 0, WIN_W, WIN_H, g_theme.border_inactive);
    (void)win_present(g_win.id, NULL);
}

static void launch_item(int idx) {
    if (idx < 0 || idx >= ITEM_COUNT) return;
    (void)spawn(g_items[idx].path, NULL);
}

int main(void) {
    (void)theme_get(&g_theme);
    struct brunos_sysinfo si;
    memset(&si, 0, sizeof(si));
    (void)sysinfo(&si);
    int32_t sw = (si.fb_width > 0) ? (int32_t)si.fb_width : 1024;
    int32_t sh = (si.fb_height > 0) ? (int32_t)si.fb_height : 768;
    int32_t wx = (sw - WIN_W) / 2;
    int32_t wy = (sh - TASKBAR_H - WIN_H) / 2;
    if (wx < 0) wx = 0;
    if (wy < 0) wy = 0;

    int64_t wc = win_create_flags(wx, wy, WIN_W, WIN_H, WIN_FLAG_SINGLE_INSTANCE,
                                  "Control Panel", &g_win);
    if (wc == -BRUNOS_EEXIST) {
        return 0;
    }
    if (wc < 0) {
        return 1;
    }

    render();

    for (;;) {
        struct win_event ev;
        int64_t r = win_wait_event(g_win.id, &ev, 100);
        if (r < 0) break;

        int dirty = 0;
        if (r == 0) {
            struct brunos_theme nt;
            if (theme_get(&nt) == 0 && nt.generation != g_theme.generation) {
                g_theme = nt;
                dirty = 1;
            }
            if (dirty) render();
            continue;
        }

        if (ev.type == WIN_EV_CLOSE) break;
        if (ev.type == WIN_EV_KEY_DOWN) {
            if (ev.keycode == KEY_ESC) break;
            if (ev.keycode == KEY_UP && g_sel > 0) { g_sel--; dirty = 1; }
            else if (ev.keycode == KEY_DOWN && g_sel + 1 < ITEM_COUNT) { g_sel++; dirty = 1; }
            else if (ev.keycode == KEY_ENTER) { launch_item(g_sel); }
            else if (ev.ch >= '1' && ev.ch <= (char)('0' + ITEM_COUNT)) {
                g_sel = ev.ch - '1';
                dirty = 1;
                launch_item(g_sel);
            }
        } else if (ev.type == WIN_EV_MOUSE_MOVE) {
            for (int i = 0; i < ITEM_COUNT; i++) {
                int32_t y = CARD_Y0 + i * (CARD_H + CARD_GAP);
                if (pt_in(ev.mouse_x, ev.mouse_y, CARD_X, y, CARD_W, CARD_H)) {
                    if (g_sel != i) { g_sel = i; dirty = 1; }
                    break;
                }
            }
        } else if (ev.type == WIN_EV_MOUSE_DOWN && (ev.changed & MOUSE_BTN_LEFT)) {
            for (int i = 0; i < ITEM_COUNT; i++) {
                int32_t y = CARD_Y0 + i * (CARD_H + CARD_GAP);
                if (pt_in(ev.mouse_x, ev.mouse_y, CARD_X, y, CARD_W, CARD_H)) {
                    g_sel = i;
                    dirty = 1;
                    launch_item(i);
                    break;
                }
            }
        }

        if (dirty) render();
    }

    (void)win_destroy(g_win.id);
    return 0;
}

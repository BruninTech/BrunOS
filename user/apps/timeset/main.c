#include <brunos/fs.h>
#include <brunos/gui.h>
#include <brunos/input.h>
#include <brunos/syscall.h>
#include <brunos/theme.h>
#include <brunos/time.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define WIN_W       440
#define WIN_H       340

static struct brunos_theme g_theme;

#define COL_BG      (g_theme.win_bg)
#define COL_HEADER  (g_theme.title_active)
#define COL_ACCENT  (g_theme.accent)
#define COL_CARD    (g_theme.panel_bg)
#define COL_BORDER  (g_theme.border_inactive)
#define COL_BTN     (g_theme.btn_bg)
#define COL_BTN_SEL (g_theme.accent)
#define COL_SAVE    0x0016A34Au
#define COL_WHITE   (g_theme.text_primary)
#define COL_FG      (g_theme.text_primary)
#define COL_MUTED   (g_theme.text_muted)
#define COL_OK      (theme_luma(g_theme.panel_bg) >= 145u ? 0x0015803Du : 0x004ADE80u)
#define COL_WARN    (theme_luma(g_theme.win_bg) >= 145u ? 0x00B45309u : 0x00FBBF24u)

#define CFG_PATH    "/disk/System/time.cfg"

static struct win_info g_win;
static int32_t g_tz_min = TIME_TZ_DEFAULT;
static uint32_t g_rtc_local = 0;
static bool g_has_disk = false;
static char g_status[64] = "";
static uint32_t g_status_col = 0x0094A3B8u;

static int pt_in(int32_t px, int32_t py, int32_t x, int32_t y, int32_t w, int32_t h) {
    return px >= x && px < x + w && py >= y && py < y + h;
}

static void draw_btn(int32_t x, int32_t y, int32_t w, int32_t h,
                     const char *lbl, uint32_t bg, uint32_t border) {
    gfx_fill_rect(&g_win, x, y, w, h, bg);
    if (border != 0) {
        gfx_draw_border(&g_win, x, y, w, h, border);
    }
    int32_t tx = x + (w - (int32_t)strlen(lbl) * FONT_WIDTH) / 2;
    int32_t ty = y + (h - FONT_HEIGHT) / 2;
    gfx_draw_text(&g_win, tx, ty, lbl, theme_contrast_text(bg), bg);
}

static void format_tz(int32_t tz_min, char *out, size_t sz) {
    int32_t mag = (tz_min < 0) ? -tz_min : tz_min;
    (void)snprintf(out, sz, "UTC%c%02d:%02d",
                   (tz_min < 0) ? '-' : '+',
                   mag / 60, mag % 60);
}

static void render(void) {
    (void)theme_get(&g_theme);
    g_status_col = COL_MUTED;
    struct brunos_time_info ti;
    (void)time_get(&ti);

    /* Preview what time will look like with the currently selected settings */
    gfx_fill_rect(&g_win, 0, 0, WIN_W, WIN_H, COL_BG);
    gfx_fill_rect(&g_win, 0, 0, WIN_W, 52, COL_HEADER);
    gfx_fill_rect(&g_win, 0, 50, WIN_W, 2, COL_ACCENT);
    gfx_draw_text(&g_win, 18, 10, "Date & Time Settings", g_theme.title_text, COL_HEADER);
    gfx_draw_text(&g_win, 18, 30, "Timezone & Hardware Clock (UTC / Local)",
                  theme_blend(COL_HEADER, g_theme.title_text, 85u), COL_HEADER);

    /* Live clock card */
    gfx_fill_rect(&g_win, 18, 66, WIN_W - 36, 70, COL_CARD);
    gfx_draw_border(&g_win, 18, 66, WIN_W - 36, 70, COL_BORDER);

    char line[80];
    char tz_str[16];
    format_tz(ti.tz_offset_min, tz_str, sizeof(tz_str));
    snprintf(line, sizeof(line), "Active Local : %04u-%02u-%02u  %02u:%02u:%02u  (%s)",
             ti.year, ti.month, ti.day, ti.hour, ti.minute, ti.second, tz_str);
    gfx_draw_text(&g_win, 30, 80, line, COL_OK, COL_CARD);

    snprintf(line, sizeof(line), "Hardware RTC : %04u-%02u-%02u  %02u:%02u:%02u  (%s)",
             ti.hw_year, ti.hw_month, ti.hw_day, ti.hw_hour, ti.hw_minute, ti.hw_second,
             ti.rtc_local ? "LOCAL" : "UTC");
    gfx_draw_text(&g_win, 30, 106, line, COL_MUTED, COL_CARD);

    /* Timezone selector */
    gfx_draw_text(&g_win, 18, 152, "Timezone Offset:", COL_FG, COL_BG);
    char sel_tz[24];
    format_tz(g_tz_min, sel_tz, sizeof(sel_tz));
    draw_btn(18,  174, 52, 30, "-1h", COL_BTN, COL_BORDER);
    draw_btn(76,  174, 52, 30, "-30m", COL_BTN, COL_BORDER);
    gfx_fill_rect(&g_win, 134, 174, 120, 30, COL_CARD);
    gfx_draw_border(&g_win, 134, 174, 120, 30, COL_ACCENT);
    int32_t tzx = 134 + (120 - (int32_t)strlen(sel_tz) * FONT_WIDTH) / 2;
    gfx_draw_text(&g_win, tzx, 181, sel_tz, COL_WHITE, COL_CARD);
    draw_btn(260, 174, 52, 30, "+30m", COL_BTN, COL_BORDER);
    draw_btn(318, 174, 52, 30, "+1h", COL_BTN, COL_BORDER);
    draw_btn(376, 174, 46, 30, "-3", (g_tz_min == -180) ? COL_BTN_SEL : COL_BTN, COL_BORDER);

    /* Hardware clock mode toggle */
    gfx_draw_text(&g_win, 18, 218, "Hardware Clock (CMOS RTC) Mode:", COL_FG, COL_BG);
    draw_btn(18,  240, 196, 32, "UTC (QEMU / Linux)",
             (g_rtc_local == 0) ? COL_BTN_SEL : COL_BTN,
             (g_rtc_local == 0) ? COL_ACCENT : COL_BORDER);
    draw_btn(226, 240, 196, 32, "Local Time (Windows)",
             (g_rtc_local != 0) ? COL_BTN_SEL : COL_BTN,
             (g_rtc_local != 0) ? COL_ACCENT : COL_BORDER);

    /* Status line + Apply/Close buttons */
    if (g_status[0] != '\0') {
        gfx_draw_text(&g_win, 18, 282, g_status, g_status_col, COL_BG);
    } else if (!g_has_disk) {
        gfx_draw_text(&g_win, 18, 282, "No /disk mounted (changes apply to RAM only)", COL_WARN, COL_BG);
    } else {
        gfx_draw_text(&g_win, 18, 282, "Saves to /disk/System/time.cfg", COL_MUTED, COL_BG);
    }

    draw_btn(18,  302, 240, 28, "Apply & Save", COL_SAVE, 0);
    draw_btn(272, 302, 150, 28, "Close", COL_BTN, COL_BORDER);
    gfx_draw_border(&g_win, 0, 0, WIN_W, WIN_H, COL_BORDER);
}

static void apply_and_save(void) {
    if (time_set(g_tz_min, g_rtc_local) < 0) {
        snprintf(g_status, sizeof(g_status), "Failed to set time config");
        g_status_col = 0x00F87171u;
        return;
    }

    struct vfs_stat st;
    g_has_disk = (stat("/disk", &st) == 0);
    if (!g_has_disk) {
        snprintf(g_status, sizeof(g_status), "Applied (RAM only - no /disk)");
        g_status_col = COL_WARN;
        return;
    }

    (void)mkdir("/disk/System");
    int64_t fd = open(CFG_PATH, O_CREAT | O_WRONLY | O_TRUNC);
    if (fd < 0) {
        snprintf(g_status, sizeof(g_status), "Applied; save failed (err=%ld)", fd);
        g_status_col = 0x00F87171u;
        return;
    }
    char buf[96];
    int n = snprintf(buf, sizeof(buf), "tz_offset_min=%d\nrtc_local=%u\n",
                     (int)g_tz_min, (unsigned)g_rtc_local);
    if (n > 0) (void)write((int)fd, buf, (size_t)n);
    close((int)fd);

    char tz_str[16];
    format_tz(g_tz_min, tz_str, sizeof(tz_str));
    snprintf(g_status, sizeof(g_status), "Saved: %s, RTC=%s",
             tz_str, g_rtc_local ? "LOCAL" : "UTC");
    g_status_col = COL_OK;
}

int main(void) {
    (void)theme_get(&g_theme);
    g_status_col = COL_MUTED;
    struct brunos_time_info ti;
    if (time_get(&ti) == 0) {
        g_tz_min = ti.tz_offset_min;
        g_rtc_local = ti.rtc_local;
    }
    struct vfs_stat st;
    g_has_disk = (stat("/disk", &st) == 0);

    int64_t wc = win_create_flags(290, 180, WIN_W, WIN_H, WIN_FLAG_SINGLE_INSTANCE,
                                  "Date & Time Settings", &g_win);
    if (wc == -BRUNOS_EEXIST) {
        return 0;
    }
    if (wc < 0) {
        return 1;
    }

    render();
    (void)win_present(g_win.id, NULL);

    uint32_t last_sec = ti.second;
    for (;;) {
        struct win_event ev;
        int64_t r = win_wait_event(g_win.id, &ev, 250);
        if (r < 0) break;

        bool dirty = false;
        if (r == 1) {
            if (ev.type == WIN_EV_CLOSE) break;
            if (ev.type == WIN_EV_KEY_DOWN) {
                if (ev.keycode == KEY_ESC) break;
                if (ev.keycode == KEY_ENTER) { apply_and_save(); dirty = true; }
                else if (ev.keycode == KEY_LEFT) {
                    if (g_tz_min - 60 >= TIME_TZ_MIN_OFFSET) g_tz_min -= 60;
                    dirty = true;
                } else if (ev.keycode == KEY_RIGHT) {
                    if (g_tz_min + 60 <= TIME_TZ_MAX_OFFSET) g_tz_min += 60;
                    dirty = true;
                }
            }
            if (ev.type == WIN_EV_MOUSE_DOWN && (ev.changed & MOUSE_BTN_LEFT)) {
                int32_t mx = ev.mouse_x, my = ev.mouse_y;
                if (pt_in(mx, my, 18, 174, 52, 30)) {
                    g_tz_min -= 60;
                    if (g_tz_min < TIME_TZ_MIN_OFFSET) g_tz_min = TIME_TZ_MIN_OFFSET;
                    dirty = true;
                } else if (pt_in(mx, my, 76, 174, 52, 30)) {
                    g_tz_min -= 30;
                    if (g_tz_min < TIME_TZ_MIN_OFFSET) g_tz_min = TIME_TZ_MIN_OFFSET;
                    dirty = true;
                } else if (pt_in(mx, my, 260, 174, 52, 30)) {
                    g_tz_min += 30;
                    if (g_tz_min > TIME_TZ_MAX_OFFSET) g_tz_min = TIME_TZ_MAX_OFFSET;
                    dirty = true;
                } else if (pt_in(mx, my, 318, 174, 52, 30)) {
                    g_tz_min += 60;
                    if (g_tz_min > TIME_TZ_MAX_OFFSET) g_tz_min = TIME_TZ_MAX_OFFSET;
                    dirty = true;
                } else if (pt_in(mx, my, 376, 174, 46, 30)) {
                    g_tz_min = TIME_TZ_DEFAULT;
                    dirty = true;
                } else if (pt_in(mx, my, 18, 240, 196, 32)) {
                    g_rtc_local = 0;
                    dirty = true;
                } else if (pt_in(mx, my, 226, 240, 196, 32)) {
                    g_rtc_local = 1;
                    dirty = true;
                } else if (pt_in(mx, my, 18, 302, 240, 28)) {
                    apply_and_save();
                    dirty = true;
                } else if (pt_in(mx, my, 272, 302, 150, 28)) {
                    break;
                }
            }
        }

        struct brunos_theme nt;
        if (theme_get(&nt) == 0 && nt.generation != g_theme.generation) {
            g_theme = nt;
            dirty = true;
        }
        if (time_get(&ti) == 0 && ti.second != last_sec) {
            last_sec = ti.second;
            dirty = true;
        }
        if (dirty) {
            render();
            (void)win_present(g_win.id, NULL);
        }
    }

    (void)win_destroy(g_win.id);
    return 0;
}

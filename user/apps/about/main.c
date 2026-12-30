#include <brunos/fs.h>
#include <brunos/gui.h>
#include <brunos/syscall.h>
#include <brunos/sysinfo.h>
#include <brunos/theme.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static struct brunos_theme g_theme;

#define BG      (g_theme.win_bg)
#define HEADER  (g_theme.title_active)
#define CARD    (g_theme.panel_bg)
#define BORDER  (g_theme.border_inactive)
#define ACCENT  (g_theme.accent)
#define WHITE   (g_theme.btn_text)
#define HDR_FG  (g_theme.title_text)
#define HDR_SUB (theme_blend(g_theme.title_active, g_theme.title_text, 85u))
#define BTN_BG  (g_theme.btn_bg)
#define FG      (g_theme.text_primary)
#define MUTED   (g_theme.text_muted)

static const char *const ABOUT_LOGO_B[5] = {
    "####### ",
    "##    ##",
    "####### ",
    "##    ##",
    "####### "
};

static int g_show_shortcuts = 0;

static void draw_about(const struct win_info *win) {
    gfx_fill_rect(win, 0, 0, (int32_t)win->width, (int32_t)win->height, BG);

    /* Flat Windows 8.1-styled header banner with BrunOS block "B" logo */
    gfx_fill_rect(win, 0, 0, (int32_t)win->width, 64, HEADER);
    gfx_fill_rect(win, 0, 64, (int32_t)win->width, 2, ACCENT);
    static const uint32_t logo_cols[5] = {
        0x00FFFFFFu, 0x00E1F5FEu, 0x00B3E5FCu, 0x0081D4FAu, 0x0038BDF8u
    };
    for (int r = 0; r < 5; r++) {
        for (int c = 0; c < 8; c++) {
            if (ABOUT_LOGO_B[r][c] == '#') {
                uint32_t lc = (theme_luma(HEADER) >= 145u) ? ACCENT : logo_cols[r];
                gfx_fill_rect(win, 18 + c * 5, 19 + r * 5, 5, 5, lc);
            }
        }
    }
    gfx_draw_text(win, 72, 16, "BrunOS", HDR_FG, HEADER);
    gfx_draw_text(win, 72, 36,
                  g_show_shortcuts ? "Keyboard Shortcuts Reference"
                                   : "Hobby x86_64 OS written from scratch",
                  HDR_SUB, HEADER);

    /* Card */
    gfx_fill_rect(win, 16, 78, 388, 152, CARD);
    gfx_draw_border(win, 16, 78, 388, 152, BORDER);

    if (g_show_shortcuts) {
        gfx_draw_text(win, 26, 84,  "Global: Alt+Tab / Shift Switch | Alt+F4 Close", ACCENT, CARD);
        gfx_draw_text(win, 26, 102, "  Super Start | Esc Close menu | Ctrl+Alt+T Term", FG, CARD);
        gfx_draw_text(win, 26, 120, "  Alt+F1 brunsh | F2 Toggle ABNT2/US layout", FG, CARD);
        gfx_draw_text(win, 26, 140, "Editor: Ctrl+N New | Ctrl+O Open | Ctrl+S Save", ACCENT, CARD);
        gfx_draw_text(win, 26, 158, "  Ctrl+A Select All | Arrows/Click move cursor", FG, CARD);
        gfx_draw_text(win, 26, 178, "Files : Enter Open | Bksp Up | F5 Refresh | Del", ACCENT, CARD);
        gfx_draw_text(win, 26, 198, "Music : Space Play/Pause | L/R Seek | U/D Vol", ACCENT, CARD);
        gfx_draw_text(win, 26, 214, "  N/P or Ctrl+L/R Next/Prev track", FG, CARD);
    } else {
        struct brunos_sysinfo info;
        if (sysinfo(&info) == 0) {
            uint64_t total_mib = (info.total_pages * info.page_size) / (1024ULL * 1024ULL);
            uint64_t free_mib  = (info.free_pages * info.page_size) / (1024ULL * 1024ULL);
            uint64_t used_mib  = total_mib - free_mib;
            uint64_t secs      = info.uptime_ms / 1000ULL;
            uint64_t mins      = secs / 60ULL;
            uint64_t hrs       = mins / 60ULL;
            struct vfs_stat disk_st;
            int has_disk = (stat("/disk", &disk_st) == 0);
            char line[64];

            gfx_draw_text(win, 28, 86,  "Architecture : x86_64 Long Mode (Ring 3)", FG, CARD);
            snprintf(line, sizeof(line), "Bootloader   : %s", info.bootloader);
            gfx_draw_text(win, 28, 106, line, FG, CARD);
            snprintf(line, sizeof(line), "Display      : %lux%lux%u (PAT WC)",
                     info.fb_width, info.fb_height, info.fb_bpp);
            gfx_draw_text(win, 28, 126, line, FG, CARD);
            snprintf(line, sizeof(line), "Memory       : %lu / %lu MiB used (%lu free)",
                     used_mib, total_mib, free_mib);
            gfx_draw_text(win, 28, 146, line, ACCENT, CARD);
            snprintf(line, sizeof(line), "Keyboard     : %s (F2 to switch)",
                     (info.kbd_layout == 0) ? "ABNT2" : "US");
            gfx_draw_text(win, 28, 166, line, FG, CARD);
            snprintf(line, sizeof(line), "Storage      : %s",
                     has_disk ? "/disk (BRUNOS64 FAT32)" : "RAM only (no BRUNOS64)");
            gfx_draw_text(win, 28, 186, line, has_disk ? 0x004ADE80u : 0x00FBBF24u, CARD);
            snprintf(line, sizeof(line), "Uptime       : %02lu:%02lu:%02lu  |  Threads: %lu",
                     hrs, mins % 60ULL, secs % 60ULL, info.active_threads);
            gfx_draw_text(win, 28, 206, line, MUTED, CARD);
        }
    }

    /* Shortcuts / Hardware Info / OK buttons (preserve Hardware Info & OK coords!) */
    gfx_fill_rect(win, 16, 240, 114, 28, BTN_BG);
    gfx_draw_border(win, 16, 240, 114, 28, BORDER);
    gfx_draw_text(win, g_show_shortcuts ? 29 : 37, 246,
                  g_show_shortcuts ? "System Info" : "Shortcuts", WHITE, BTN_BG);

    gfx_fill_rect(win, 180, 240, 124, 28, BTN_BG);
    gfx_draw_border(win, 180, 240, 124, 28, BORDER);
    gfx_draw_text(win, 190, 246, "Hardware Info", WHITE, BTN_BG);
    gfx_fill_rect(win, 314, 240, 90, 28, HEADER);
    gfx_draw_text(win, 351, 246, "OK", HDR_FG, HEADER);
    gfx_draw_border(win, 0, 0, (int32_t)win->width, (int32_t)win->height, BORDER);
}

int main(int argc, char **argv) {
    if (argc > 1 && argv[1] != NULL && strcmp(argv[1], "--shortcuts") == 0) {
        g_show_shortcuts = 1;
    }
    (void)theme_get(&g_theme);
    struct win_info win;
    int64_t wc = win_create_flags(290, 170, 420, 280, WIN_FLAG_SINGLE_INSTANCE,
                                  "About BrunOS", &win);
    if (wc == -BRUNOS_EEXIST) {
        return 0;
    }
    if (wc < 0) {
        return 1;
    }

    draw_about(&win);
    (void)win_present(win.id, NULL);

    uint64_t last_sec = 0;
    for (;;) {
        struct win_event ev;
        int64_t r = win_wait_event(win.id, &ev, 250);
        if (r < 0) break;
        int need_redraw = 0;
        if (r == 1) {
            if (ev.type == WIN_EV_CLOSE) break;
            if (ev.type == WIN_EV_KEY_DOWN &&
                (ev.keycode == KEY_ENTER || ev.keycode == KEY_ESC)) {
                break;
            }
            if (ev.type == WIN_EV_MOUSE_DOWN && (ev.changed & MOUSE_BTN_LEFT) &&
                ev.mouse_y >= 238 && ev.mouse_y < 268) {
                if (ev.mouse_x >= 16 && ev.mouse_x < 130) {
                    g_show_shortcuts = !g_show_shortcuts;
                    need_redraw = 1;
                } else if (ev.mouse_x >= 180 && ev.mouse_x < 304) {
                    (void)spawn("/initrd/bin/hwinfo.elf", NULL);
                } else if (ev.mouse_x >= 314 && ev.mouse_x < 404) {
                    break;
                }
            }
        }
        struct brunos_theme nt;
        if (theme_get(&nt) == 0 && nt.generation != g_theme.generation) {
            g_theme = nt;
            need_redraw = 1;
        }
        struct brunos_sysinfo info;
        if (!g_show_shortcuts && sysinfo(&info) == 0 && (info.uptime_ms / 1000ULL) != last_sec) {
            last_sec = info.uptime_ms / 1000ULL;
            need_redraw = 1;
        }
        if (need_redraw) {
            draw_about(&win);
            (void)win_present(win.id, NULL);
        }
    }

    (void)win_destroy(win.id);
    return 0;
}

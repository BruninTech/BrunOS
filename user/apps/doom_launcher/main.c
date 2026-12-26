#include <brunos/fs.h>
#include <brunos/gui.h>
#include <brunos/input.h>
#include <brunos/sysinfo.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define WIN_W       460
#define WIN_H       380

#define BG          0x00111827u
#define HEADER_BG   0x00991B1Bu
#define HEADER_ACC  0x00DC2626u
#define CARD_BG     0x001E293Bu
#define BORDER      0x00334155u
#define BTN_BG      0x00263549u
#define BTN_SEL     0x00DC2626u
#define PLAY_BG     0x0016A34Au
#define QUIT_BG     0x00334155u
#define AMBER       0x00FBBF24u
#define WHITE       0x00FFFFFFu
#define FG          0x00E5E7EBu
#define MUTED       0x0094A3B8u
#define OK_GREEN    0x004ADE80u
#define ERR_RED     0x00F87171u

static struct win_info g_win;
static int g_scale = 2;
static bool g_wad_ok = false;
static uint64_t g_wad_size = 0;
static char g_status[64] = "";

static void draw_btn(int32_t x, int32_t y, int32_t w, int32_t h,
                     const char *lbl, uint32_t bg, uint32_t border) {
    gfx_fill_rect(&g_win, x, y, w, h, bg);
    if (border != 0) {
        gfx_draw_border(&g_win, x, y, w, h, border);
    }
    int32_t tx = x + (w - (int32_t)strlen(lbl) * FONT_WIDTH) / 2;
    int32_t ty = y + (h - FONT_HEIGHT) / 2;
    if (tx < x + 2) tx = x + 2;
    gfx_draw_text(&g_win, tx, ty, lbl, WHITE, bg);
}

static void render(void) {
    gfx_fill_rect(&g_win, 0, 0, WIN_W, WIN_H, BG);

    /* Crimson header banner */
    gfx_fill_rect(&g_win, 0, 0, WIN_W, 64, HEADER_BG);
    gfx_fill_rect(&g_win, 0, 62, WIN_W, 2, HEADER_ACC);
    /* Stylized flat emblem */
    gfx_fill_rect(&g_win, 18, 15, 34, 34, HEADER_ACC);
    gfx_fill_rect(&g_win, 23, 21, 24, 10, AMBER);
    gfx_fill_rect(&g_win, 26, 24, 6, 4, BG);
    gfx_fill_rect(&g_win, 38, 24, 6, 4, BG);
    gfx_fill_rect(&g_win, 28, 34, 14, 9, BG);
    gfx_fill_rect(&g_win, 31, 37, 8, 4, 0x00F59E0Bu);

    gfx_draw_text(&g_win, 66, 16, "DOOM for BrunOS 64", WHITE, HEADER_BG);
    gfx_draw_text(&g_win, 66, 36, "doomgeneric  |  Ring 3  |  35 tics/s", AMBER, HEADER_BG);

    /* WAD status row */
    char wad_line[72];
    if (g_wad_ok) {
        snprintf(wad_line, sizeof(wad_line), "IWAD: /initrd/DOOM.WAD (%lu MB)",
                 g_wad_size / (1024ULL * 1024ULL));
    } else {
        snprintf(wad_line, sizeof(wad_line), "IWAD missing: /initrd/DOOM.WAD");
    }
    gfx_draw_text(&g_win, 18, 78, wad_line, g_wad_ok ? OK_GREEN : ERR_RED, BG);

    /* Window scale selector */
    gfx_draw_text(&g_win, 18, 106, "Window Scale:", FG, BG);
    draw_btn(18,  128, 134, 32, "1x (320x200)", (g_scale == 1) ? BTN_SEL : BTN_BG,
             (g_scale == 1) ? AMBER : BORDER);
    draw_btn(163, 128, 134, 32, "2x (640x400)", (g_scale == 2) ? BTN_SEL : BTN_BG,
             (g_scale == 2) ? AMBER : BORDER);
    draw_btn(308, 128, 134, 32, "3x (960x600)", (g_scale == 3) ? BTN_SEL : BTN_BG,
             (g_scale == 3) ? AMBER : BORDER);

    /* Controls help card */
    gfx_fill_rect(&g_win, 18, 174, WIN_W - 36, 132, CARD_BG);
    gfx_draw_border(&g_win, 18, 174, WIN_W - 36, 132, BORDER);
    gfx_draw_text(&g_win, 30, 184, "Controls", AMBER, CARD_BG);
    gfx_draw_text(&g_win, 30, 208, "Arrows : Move / Turn     Ctrl : Fire", FG, CARD_BG);
    gfx_draw_text(&g_win, 30, 228, "Space  : Use / Door      Shift: Run", FG, CARD_BG);
    gfx_draw_text(&g_win, 30, 248, "Alt    : Strafe          1-7  : Weapons", FG, CARD_BG);
    gfx_draw_text(&g_win, 30, 268, "Esc    : Menu            Enter: Select", FG, CARD_BG);
    struct vfs_stat disk_st;
    bool has_disk = (stat("/disk", &disk_st) == 0);
    gfx_draw_text(&g_win, 30, 286,
                  has_disk ? "Saves & config stored in /disk/doom/" : "Saves & config stored in /doom/ (RAMFS)",
                  has_disk ? OK_GREEN : MUTED, CARD_BG);

    /* Action buttons */
    draw_btn(18,  322, 204, 38, "Play DOOM", g_wad_ok ? PLAY_BG : BTN_BG,
             g_wad_ok ? 0x004ADE80u : BORDER);
    draw_btn(238, 322, 204, 38, "Quit", QUIT_BG, BORDER);

    if (g_status[0] != '\0') {
        gfx_draw_text(&g_win, 18, 363, g_status, AMBER, BG);
    }

    gfx_draw_border(&g_win, 0, 0, WIN_W, WIN_H, BORDER);
    (void)win_present(g_win.id, NULL);
}

static void launch_doom(void) {
    if (!g_wad_ok) {
        strcpy(g_status, "Cannot launch: DOOM.WAD missing");
        render();
        return;
    }
    const char *scale_arg = (g_scale == 1) ? "1" : ((g_scale == 3) ? "3" : "2");
    const char *argv[4] = { "doom", "--scale", scale_arg, NULL };
    int64_t pid = spawn("/initrd/bin/doom.elf", argv);
    if (pid < 0) {
        snprintf(g_status, sizeof(g_status), "Failed to launch (err=%ld)", pid);
    } else {
        snprintf(g_status, sizeof(g_status), "Launched DOOM (%dx, pid=%ld)", g_scale, pid);
    }
    render();
}

int main(void) {
    struct brunos_sysinfo info;
    memset(&info, 0, sizeof(info));
    (void)sysinfo(&info);

    int32_t sw = (info.fb_width > 0) ? (int32_t)info.fb_width : 1024;
    int32_t sh = (info.fb_height > 0) ? (int32_t)info.fb_height : 768;
    int32_t wx = (sw - WIN_W) / 2;
    int32_t wy = (sh - 38 - WIN_H - 28) / 2;
    if (wx < 0) wx = 0;
    if (wy < 0) wy = 0;

    if (win_create(wx, wy, WIN_W, WIN_H, "DOOM Launcher", &g_win) < 0) {
        return 1;
    }

    struct vfs_stat st;
    if (stat("/initrd/DOOM.WAD", &st) == 0 && st.size > 0) {
        g_wad_ok = true;
        g_wad_size = st.size;
    }

    render();

    bool exit_app = false;
    while (!exit_app) {
        struct win_event ev;
        int64_t r = win_wait_event(g_win.id, &ev, 100);
        if (r < 0) break;
        if (r == 0) continue;

        if (ev.type == WIN_EV_CLOSE) {
            exit_app = true;
        } else if (ev.type == WIN_EV_KEY_DOWN) {
            if (ev.keycode == KEY_ESC) {
                exit_app = true;
            } else if (ev.keycode == KEY_ENTER || ev.keycode == KEY_KP_ENTER) {
                launch_doom();
            } else if (ev.keycode == KEY_1) {
                g_scale = 1;
                render();
            } else if (ev.keycode == KEY_2) {
                g_scale = 2;
                render();
            } else if (ev.keycode == KEY_3) {
                g_scale = 3;
                render();
            }
        } else if (ev.type == WIN_EV_MOUSE_DOWN && (ev.changed & MOUSE_BTN_LEFT)) {
            if (ev.mouse_y >= 128 && ev.mouse_y < 160) {
                if (ev.mouse_x >= 18 && ev.mouse_x < 152) {
                    g_scale = 1;
                    render();
                } else if (ev.mouse_x >= 163 && ev.mouse_x < 297) {
                    g_scale = 2;
                    render();
                } else if (ev.mouse_x >= 308 && ev.mouse_x < 442) {
                    g_scale = 3;
                    render();
                }
            } else if (ev.mouse_y >= 322 && ev.mouse_y < 360) {
                if (ev.mouse_x >= 18 && ev.mouse_x < 222) {
                    launch_doom();
                } else if (ev.mouse_x >= 238 && ev.mouse_x < 442) {
                    exit_app = true;
                }
            }
        }
    }

    (void)win_destroy(g_win.id);
    return 0;
}

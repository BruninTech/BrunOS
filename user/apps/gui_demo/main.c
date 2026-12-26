#include <brunos/gui.h>
#include <brunos/syscall.h>
#include <brunos/sysinfo.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define BLINK_MS 500ULL

#define BG      0x001E293Bu
#define CARD    0x000F172Au
#define BORDER  0x00334155u
#define ACCENT  0x0038BDF8u
#define BTN_BG  0x000078D7u
#define FG      0x00E5E7EBu
#define MUTED   0x0094A3B8u
#define OK_COL  0x004ADE80u
#define WARN    0x00FBBF24u
#define WHITE   0x00FFFFFFu

static struct win_info g_win;
static int g_focused = 1;
static uint8_t g_typed[40];
static int g_typed_len = 0;
static int g_tcursor = 0;
static uint64_t g_blink_base_ms = 0;
static bool g_cursor_vis = true;
static char g_last_key[40] = "none";
static int32_t g_mx = 0, g_my = 0;
static int g_clicks = 0;

static void blink_reset(void) {
    g_blink_base_ms = sys_uptime_ms();
    g_cursor_vis = true;
}

static bool compute_blink_vis(void) {
    if (!g_focused) return false;
    return (((sys_uptime_ms() - g_blink_base_ms) / BLINK_MS) % 2ULL) == 0ULL;
}

static void draw_content(void) {
    gfx_fill_rect(&g_win, 0, 0, (int32_t)g_win.width, (int32_t)g_win.height, BG);

    /* Focus badge */
    gfx_fill_rect(&g_win, 12, 12, 110, 24, g_focused ? 0x000D9488u : BORDER);
    gfx_draw_text(&g_win, 24, 16, g_focused ? "FOCUSED" : "UNFOCUSED", WHITE,
                  g_focused ? 0x000D9488u : BORDER);

    /* Ping button */
    gfx_fill_rect(&g_win, 248, 12, 100, 24, BTN_BG);
    gfx_draw_text(&g_win, 266, 16, "Click Me", WHITE, BTN_BG);

    /* Typed text box */
    gfx_fill_rect(&g_win, 12, 48, 336, 52, CARD);
    gfx_draw_border(&g_win, 12, 48, 336, 52, BORDER);
    gfx_draw_text(&g_win, 20, 54, "Typed (ABNT2):", ACCENT, CARD);
    char tbuf[42];
    int i;
    for (i = 0; i < g_typed_len; i++) tbuf[i] = (char)g_typed[i];
    tbuf[i] = '\0';
    gfx_draw_text(&g_win, 20, 74, tbuf, WHITE, CARD);
    if (g_focused && g_cursor_vis) {
        gfx_fill_rect(&g_win, 20 + g_tcursor * FONT_WIDTH, 75, 2, FONT_HEIGHT - 2, ACCENT);
    }

    /* Last key & mouse info */
    char line[64];
    gfx_draw_text(&g_win, 14, 112, "Key  :", MUTED, BG);
    gfx_draw_text(&g_win, 70, 112, g_last_key, OK_COL, BG);

    snprintf(line, sizeof(line), "Mouse: (%d, %d)  Clicks: %d", g_mx, g_my, g_clicks);
    gfx_draw_text(&g_win, 14, 134, line, FG, BG);

    /* Live sysinfo */
    struct brunos_sysinfo info;
    if (sysinfo(&info) == 0) {
        uint64_t free_mib = (info.free_pages * info.page_size) / (1024ULL * 1024ULL);
        uint64_t tot_mib  = (info.total_pages * info.page_size) / (1024ULL * 1024ULL);
        uint64_t secs     = info.uptime_ms / 1000ULL;
        snprintf(line, sizeof(line), "RAM  : %lu / %lu MiB free", free_mib, tot_mib);
        gfx_draw_text(&g_win, 14, 160, line, ACCENT, BG);
        snprintf(line, sizeof(line), "Up   : %lus | Layout: %s",
                 secs, (info.kbd_layout == 0) ? "ABNT2" : "US");
        gfx_draw_text(&g_win, 14, 182, line, WARN, BG);
    }

    gfx_draw_border(&g_win, 0, 0, (int32_t)g_win.width, (int32_t)g_win.height, BORDER);
}

int main(void) {
    if (win_create(70, 60, 360, 220, "BrunOS Monitor", &g_win) < 0) {
        return 1;
    }

    blink_reset();
    draw_content();
    (void)win_present(g_win.id, NULL);

    uint64_t last_refresh = 0;
    for (;;) {
        struct win_event ev;
        int64_t r = win_wait_event(g_win.id, &ev, 80);
        int dirty = 0;

        if (r == 1) {
            if (ev.type == WIN_EV_CLOSE) {
                break;
            } else if (ev.type == WIN_EV_FOCUS_IN) {
                g_focused = 1;
                blink_reset();
                dirty = 1;
            } else if (ev.type == WIN_EV_FOCUS_OUT) {
                g_focused = 0;
                g_cursor_vis = false;
                dirty = 1;
            } else if (ev.type == WIN_EV_KEY_DOWN) {
                blink_reset();
                snprintf(g_last_key, sizeof(g_last_key), "DOWN sc=0x%02x mod=0x%02x",
                         ev.scancode, ev.modifiers);
                if (ev.keycode == KEY_LEFT) {
                    if (g_tcursor > 0) g_tcursor--;
                } else if (ev.keycode == KEY_RIGHT) {
                    if (g_tcursor < g_typed_len) g_tcursor++;
                } else if (ev.keycode == KEY_HOME) {
                    g_tcursor = 0;
                } else if (ev.keycode == KEY_END) {
                    g_tcursor = g_typed_len;
                } else if (ev.keycode == KEY_DELETE) {
                    if (g_tcursor < g_typed_len) {
                        memmove(g_typed + g_tcursor, g_typed + g_tcursor + 1,
                                (size_t)(g_typed_len - g_tcursor - 1));
                        g_typed_len--;
                    }
                } else if (ev.ch == '\b') {
                    if (g_tcursor > 0) {
                        memmove(g_typed + g_tcursor - 1, g_typed + g_tcursor,
                                (size_t)(g_typed_len - g_tcursor));
                        g_tcursor--;
                        g_typed_len--;
                    }
                } else if ((ev.ch >= 0x20 && ev.ch <= 0x7E) || ev.ch >= 0xA0) {
                    if (g_typed_len < 36) {
                        memmove(g_typed + g_tcursor + 1, g_typed + g_tcursor,
                                (size_t)(g_typed_len - g_tcursor));
                        g_typed[g_tcursor++] = ev.ch;
                        g_typed_len++;
                    }
                }
                dirty = 1;
            } else if (ev.type == WIN_EV_KEY_UP) {
                snprintf(g_last_key, sizeof(g_last_key), "UP   sc=0x%02x mod=0x%02x",
                         ev.scancode, ev.modifiers);
                dirty = 1;
            } else if (ev.type == WIN_EV_MOUSE_MOVE) {
                g_mx = ev.mouse_x;
                g_my = ev.mouse_y;
                dirty = 1;
            } else if (ev.type == WIN_EV_MOUSE_DOWN) {
                g_mx = ev.mouse_x;
                g_my = ev.mouse_y;
                if (ev.mouse_x >= 248 && ev.mouse_x < 348 &&
                    ev.mouse_y >= 12 && ev.mouse_y < 36) {
                    g_clicks++;
                } else if (ev.mouse_x >= 12 && ev.mouse_x < 348 &&
                           ev.mouse_y >= 48 && ev.mouse_y < 100) {
                    int col = (ev.mouse_x - 20 + FONT_WIDTH / 2) / FONT_WIDTH;
                    if (col < 0) col = 0;
                    if (col > g_typed_len) col = g_typed_len;
                    g_tcursor = col;
                    blink_reset();
                }
                dirty = 1;
            }
        } else if (r < 0) {
            break;
        }

        bool vis = compute_blink_vis();
        if (vis != g_cursor_vis) {
            g_cursor_vis = vis;
            dirty = 1;
        }

        struct brunos_sysinfo info;
        if (sysinfo(&info) == 0 && (info.uptime_ms - last_refresh) >= 1000ULL) {
            last_refresh = info.uptime_ms;
            dirty = 1;
        }

        if (dirty) {
            draw_content();
            (void)win_present(g_win.id, NULL);
        }
    }

    (void)win_destroy(g_win.id);
    return 0;
}

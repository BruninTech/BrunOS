#include <brunos/gui.h>
#include <stddef.h>
#include <stdint.h>

#define BG      0x001E293Bu
#define TOOLBAR 0x000F172Au
#define CANVAS  0x00FFFFFFu
#define BORDER  0x00334155u
#define WHITE   0x00FFFFFFu

static const uint32_t g_palette[6] = {
    0x00000000u, /* black */
    0x000078D7u, /* blue */
    0x00E81123u, /* red */
    0x0010B981u, /* green */
    0x00F59E0Bu, /* amber */
    0x00A855F7u  /* purple */
};

static struct win_info g_win;
static uint32_t g_color = 0x000078D7u;
static int g_drawing = 0;

static void draw_toolbar(int focused) {
    gfx_fill_rect(&g_win, 0, 0, (int32_t)g_win.width, 38, TOOLBAR);
    for (int i = 0; i < 6; i++) {
        int32_t bx = 10 + i * 30;
        gfx_fill_rect(&g_win, bx, 8, 22, 22, g_palette[i]);
        if (g_color == g_palette[i]) {
            gfx_draw_border(&g_win, bx - 1, 7, 24, 24, WHITE);
        }
    }

    /* Clear button */
    gfx_fill_rect(&g_win, 200, 8, 60, 22, 0x00334155u);
    gfx_draw_text(&g_win, 210, 11, "Clear", WHITE, 0x00334155u);

    /* Focus dot */
    gfx_fill_rect(&g_win, 314, 13, 12, 12, focused ? 0x004ADE80u : 0x0064748Bu);
}

static void draw_full(int focused) {
    gfx_fill_rect(&g_win, 0, 0, (int32_t)g_win.width, (int32_t)g_win.height, BG);
    draw_toolbar(focused);
    gfx_fill_rect(&g_win, 8, 42, 324, 190, CANVAS);
    gfx_draw_border(&g_win, 8, 42, 324, 190, BORDER);
}

static void paint_dot(int32_t mx, int32_t my) {
    if (mx < 11 || mx >= 329 || my < 45 || my >= 229) {
        return;
    }
    gfx_fill_rect(&g_win, mx - 3, my - 3, 6, 6, g_color);
    struct win_rect dmg = { mx - 3, my - 3, 6, 6 };
    (void)win_present(g_win.id, &dmg);
}

int main(void) {
    if (win_create(290, 140, 340, 240, "Mini Paint", &g_win) < 0) {
        return 1;
    }

    int focused = 1;
    draw_full(focused);
    /* Draw a small original 4-tile sample on startup so canvas looks alive. */
    gfx_fill_rect(&g_win, 140, 100, 26, 26, 0x000078D7u);
    gfx_fill_rect(&g_win, 170, 100, 26, 26, 0x0038BDF8u);
    gfx_fill_rect(&g_win, 140, 130, 26, 26, 0x000D9488u);
    gfx_fill_rect(&g_win, 170, 130, 26, 26, 0x0060A5FAu);
    (void)win_present(g_win.id, NULL);

    for (;;) {
        struct win_event ev;
        int64_t r = win_wait_event(g_win.id, &ev, 100);
        if (r < 0) {
            break;
        }
        if (r == 0) {
            continue;
        }
        if (ev.type == WIN_EV_CLOSE) {
            break;
        } else if (ev.type == WIN_EV_FOCUS_IN) {
            focused = 1;
            draw_toolbar(focused);
            struct win_rect dmg = { 0, 0, (int32_t)g_win.width, 38 };
            (void)win_present(g_win.id, &dmg);
        } else if (ev.type == WIN_EV_FOCUS_OUT) {
            focused = 0;
            g_drawing = 0;
            draw_toolbar(focused);
            struct win_rect dmg = { 0, 0, (int32_t)g_win.width, 38 };
            (void)win_present(g_win.id, &dmg);
        } else if (ev.type == WIN_EV_MOUSE_DOWN && (ev.changed & MOUSE_BTN_LEFT)) {
            if (ev.mouse_y < 38) {
                for (int i = 0; i < 6; i++) {
                    int32_t bx = 10 + i * 30;
                    if (ev.mouse_x >= bx && ev.mouse_x < bx + 22 &&
                        ev.mouse_y >= 8 && ev.mouse_y < 30) {
                        g_color = g_palette[i];
                        draw_toolbar(focused);
                        struct win_rect dmg = { 0, 0, (int32_t)g_win.width, 38 };
                        (void)win_present(g_win.id, &dmg);
                    }
                }
                if (ev.mouse_x >= 200 && ev.mouse_x < 260 &&
                    ev.mouse_y >= 8 && ev.mouse_y < 30) {
                    gfx_fill_rect(&g_win, 9, 43, 322, 188, CANVAS);
                    struct win_rect dmg = { 9, 43, 322, 188 };
                    (void)win_present(g_win.id, &dmg);
                }
            } else {
                g_drawing = 1;
                paint_dot(ev.mouse_x, ev.mouse_y);
            }
        } else if (ev.type == WIN_EV_MOUSE_UP) {
            g_drawing = 0;
        } else if (ev.type == WIN_EV_MOUSE_MOVE && g_drawing) {
            paint_dot(ev.mouse_x, ev.mouse_y);
        }
    }

    (void)win_destroy(g_win.id);
    return 0;
}

#include <brunos/fs.h>
#include <brunos/gui.h>
#include <brunos/input.h>
#include <brunos/syscall.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define WIN_W       520
#define WIN_H       460
#define WIN_INIT_X  250
#define WIN_INIT_Y  90

#define GRID_W      24
#define GRID_H      18
#define CELL        20
#define MAX_CELLS   (GRID_W * GRID_H)

#define BOARD_W     (GRID_W * CELL) /* 480 */
#define BOARD_H     (GRID_H * CELL) /* 360 */
#define BOARD_X     20
#define BOARD_Y     72

#define CFG_DIR     "/disk/System"
#define CFG_PATH    "/disk/System/snake.cfg"

/* Flat Windows 8.1 palette matching BrunOS apps */
#define COL_BG          0x001E293Bu
#define COL_HEADER      0x000078D7u
#define COL_ACCENT      0x0038BDF8u
#define COL_PANEL       0x000F172Au
#define COL_BORDER      0x00334155u
#define COL_BTN         0x00263549u
#define COL_BTN_SEL     0x000078D7u
#define COL_BTN_ON      0x00B91C1Cu
#define COL_BTN_OFF     0x00334155u
#define COL_WHITE       0x00FFFFFFu
#define COL_FG          0x00E5E7EBu
#define COL_MUTED       0x0094A3B8u
#define COL_SUBTLE      0x00E1F5FEu

#define COL_CELL_A      0x000B1220u
#define COL_CELL_B      0x00101A2Du

#define COL_WALL_OUT    0x00DC2626u
#define COL_WALL_MID    0x00EF4444u
#define COL_WALL_IN     0x00F97316u
#define COL_WRAP_DASH   0x00475569u

#define COL_HEAD        0x004ADE80u
#define COL_HEAD_HI     0x0086EFACu
#define COL_EYE         0x00052E16u
#define COL_BODY_A      0x0022C55Eu
#define COL_BODY_B      0x0016A34Au

#define COL_FOOD        0x00EF4444u
#define COL_FOOD_HI     0x00FCA5A5u
#define COL_FOOD_LEAF   0x004ADE80u

#define COL_STATE_PLAY  0x004ADE80u
#define COL_STATE_PAUSE 0x00FBBF24u
#define COL_STATE_OVER  0x00F87171u
#define COL_STATE_READY 0x0038BDF8u

#define SPEED_SLOW_MS   160u
#define SPEED_NORM_MS   110u
#define SPEED_FAST_MS   70u

enum game_state {
    STATE_READY = 0,
    STATE_PLAYING,
    STATE_PAUSED,
    STATE_GAME_OVER
};

enum direction {
    DIR_RIGHT = 0,
    DIR_DOWN  = 1,
    DIR_LEFT  = 2,
    DIR_UP    = 3
};

struct cell_pos {
    int16_t x;
    int16_t y;
};

/* Top control bar button rects (row 2: y = 38, h = 26, aligned x = 20..500) */
#define BTN_Y           38
#define BTN_H           26
#define BTN_WALLS_X     20
#define BTN_WALLS_W     104
#define BTN_SLOW_X      140
#define BTN_SLOW_W      54
#define BTN_NORM_X      198
#define BTN_NORM_W      54
#define BTN_FAST_X      256
#define BTN_FAST_W      54
#define BTN_PAUSE_X     332
#define BTN_PAUSE_W     80
#define BTN_RESTART_X   420
#define BTN_RESTART_W   80

static struct win_info g_win;
static struct cell_pos g_snake[MAX_CELLS];
static int g_len = 0;
static int g_food_x = 0;
static int g_food_y = 0;

static enum direction g_dir = DIR_RIGHT;
static enum direction g_turn_q[2];
static int g_turn_cnt = 0;

static enum game_state g_state = STATE_PLAYING;
static bool g_walls = true;
static bool g_won = false;
static bool g_new_best = false;
static bool g_had_focus = false;
static bool g_best_dirty = false;

static uint32_t g_speed_ms = SPEED_NORM_MS;
static int g_score = 0;
static int g_best = 0;

static uint64_t g_rng = 0x9E3779B97F4A7C15ULL;

static uint64_t rng_next(void) {
    uint64_t x = g_rng;
    if (x == 0) {
        x = 0x9E3779B97F4A7C15ULL;
    }
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    g_rng = x;
    return x;
}

static bool has_disk(void) {
    struct vfs_stat st;
    return stat("/disk", &st) == 0;
}

static void load_best_score(void) {
    if (!has_disk()) {
        return;
    }
    int64_t fd = open(CFG_PATH, O_RDONLY);
    if (fd < 0) {
        return;
    }
    char buf[64];
    int64_t n = read((int)fd, buf, sizeof(buf) - 1);
    (void)close((int)fd);
    if (n <= 0) {
        return;
    }
    buf[n] = '\0';

    const char *p = strstr(buf, "best=");
    if (p == NULL) {
        return;
    }
    p += 5;
    int val = 0;
    bool any = false;
    while (*p >= '0' && *p <= '9') {
        any = true;
        if (val < MAX_CELLS) {
            val = val * 10 + (*p - '0');
            if (val > MAX_CELLS) {
                val = MAX_CELLS;
            }
        }
        p++;
    }
    if (any && val >= 0) {
        g_best = val;
    }
}

static void save_best_score(void) {
    if (!has_disk()) {
        return;
    }
    (void)mkdir(CFG_DIR);
    int64_t fd = open(CFG_PATH, O_CREAT | O_WRONLY | O_TRUNC);
    if (fd < 0) {
        return;
    }
    char buf[32];
    int n = snprintf(buf, sizeof(buf), "best=%d\n", g_best);
    if (n > 0) {
        (void)write((int)fd, buf, (size_t)n);
    }
    (void)close((int)fd);
    g_best_dirty = false;
}

static bool pt_in(int32_t px, int32_t py, int32_t x, int32_t y, int32_t w, int32_t h) {
    return px >= x && px < x + w && py >= y && py < y + h;
}

static bool is_opposite(enum direction a, enum direction b) {
    return ((int)a ^ 2) == (int)b;
}

static void queue_direction(enum direction d) {
    if (g_state == STATE_READY) {
        g_state = STATE_PLAYING;
    }
    if (g_state != STATE_PLAYING) {
        return;
    }
    enum direction ref = (g_turn_cnt > 0) ? g_turn_q[g_turn_cnt - 1] : g_dir;
    if (d == ref || is_opposite(ref, d)) {
        return;
    }
    if (g_turn_cnt < 2) {
        g_turn_q[g_turn_cnt++] = d;
    }
}

static bool cell_occupied(int x, int y) {
    for (int i = 0; i < g_len; i++) {
        if (g_snake[i].x == x && g_snake[i].y == y) {
            return true;
        }
    }
    return false;
}

static void spawn_food(void) {
    struct cell_pos free_cells[MAX_CELLS];
    int count = 0;
    for (int y = 0; y < GRID_H; y++) {
        for (int x = 0; x < GRID_W; x++) {
            if (!cell_occupied(x, y)) {
                free_cells[count].x = (int16_t)x;
                free_cells[count].y = (int16_t)y;
                count++;
            }
        }
    }
    if (count <= 0) {
        g_food_x = -1;
        g_food_y = -1;
        return;
    }
    uint64_t idx = rng_next() % (uint64_t)count;
    g_food_x = free_cells[idx].x;
    g_food_y = free_cells[idx].y;
}

static void reset_game(void) {
    int cx = GRID_W / 2; /* 12 */
    int cy = GRID_H / 2; /* 9 */

    g_len = 4;
    for (int i = 0; i < g_len; i++) {
        g_snake[i].x = (int16_t)(cx - i);
        g_snake[i].y = (int16_t)cy;
    }

    g_dir = DIR_RIGHT;
    g_turn_cnt = 0;
    g_score = 0;
    g_won = false;
    g_new_best = false;
    g_state = STATE_PLAYING;
    spawn_food();
}

static void step_game(void) {
    if (g_state != STATE_PLAYING) {
        return;
    }

    if (g_turn_cnt > 0) {
        g_dir = g_turn_q[0];
        g_turn_cnt--;
        if (g_turn_cnt > 0) {
            g_turn_q[0] = g_turn_q[1];
        }
    }

    int nx = g_snake[0].x;
    int ny = g_snake[0].y;
    switch (g_dir) {
        case DIR_RIGHT: nx++; break;
        case DIR_LEFT:  nx--; break;
        case DIR_DOWN:  ny++; break;
        case DIR_UP:    ny--; break;
    }

    if (g_walls) {
        if (nx < 0 || nx >= GRID_W || ny < 0 || ny >= GRID_H) {
            g_state = STATE_GAME_OVER;
            return;
        }
    } else {
        if (nx < 0) {
            nx = GRID_W - 1;
        } else if (nx >= GRID_W) {
            nx = 0;
        }
        if (ny < 0) {
            ny = GRID_H - 1;
        } else if (ny >= GRID_H) {
            ny = 0;
        }
    }

    bool growing = (nx == g_food_x && ny == g_food_y);
    int check_len = growing ? g_len : (g_len - 1);
    for (int i = 0; i < check_len; i++) {
        if (g_snake[i].x == nx && g_snake[i].y == ny) {
            g_state = STATE_GAME_OVER;
            return;
        }
    }

    if (growing) {
        if (g_len < MAX_CELLS) {
            for (int i = g_len; i > 0; i--) {
                g_snake[i] = g_snake[i - 1];
            }
            g_len++;
        }
        g_snake[0].x = (int16_t)nx;
        g_snake[0].y = (int16_t)ny;
        g_score++;
        if (g_score > g_best) {
            g_best = g_score;
            g_new_best = true;
            g_best_dirty = true;
            save_best_score();
        }
        if (g_len >= MAX_CELLS) {
            g_won = true;
            g_state = STATE_GAME_OVER;
        } else {
            spawn_food();
        }
    } else {
        for (int i = g_len - 1; i > 0; i--) {
            g_snake[i] = g_snake[i - 1];
        }
        g_snake[0].x = (int16_t)nx;
        g_snake[0].y = (int16_t)ny;
    }
}

static void draw_btn(int32_t x, int32_t y, int32_t w, int32_t h,
                     const char *lbl, uint32_t bg, uint32_t fg, uint32_t border) {
    gfx_fill_rect(&g_win, x, y, w, h, bg);
    if (border != 0) {
        gfx_draw_border(&g_win, x, y, w, h, border);
    }
    int32_t tw = (int32_t)strlen(lbl) * FONT_WIDTH;
    int32_t tx = x + (w - tw) / 2;
    int32_t ty = y + (h - FONT_HEIGHT) / 2;
    gfx_draw_text(&g_win, tx, ty, lbl, fg, bg);
}

static void draw_arena_border(void) {
    if (g_walls) {
        gfx_draw_border(&g_win, BOARD_X - 3, BOARD_Y - 3, BOARD_W + 6, BOARD_H + 6, COL_WALL_OUT);
        gfx_draw_border(&g_win, BOARD_X - 2, BOARD_Y - 2, BOARD_W + 4, BOARD_H + 4, COL_WALL_MID);
        gfx_draw_border(&g_win, BOARD_X - 1, BOARD_Y - 1, BOARD_W + 2, BOARD_H + 2, COL_WALL_IN);
    } else {
        /* Muted dashed border indicating wrap-around edges */
        for (int32_t x = BOARD_X - 2; x < BOARD_X + BOARD_W + 2; x += 16) {
            int32_t dw = 8;
            if (x + dw > BOARD_X + BOARD_W + 2) {
                dw = (BOARD_X + BOARD_W + 2) - x;
            }
            gfx_fill_rect(&g_win, x, BOARD_Y - 2, dw, 2, COL_WRAP_DASH);
            gfx_fill_rect(&g_win, x, BOARD_Y + BOARD_H, dw, 2, COL_WRAP_DASH);
        }
        for (int32_t y = BOARD_Y - 2; y < BOARD_Y + BOARD_H + 2; y += 16) {
            int32_t dh = 8;
            if (y + dh > BOARD_Y + BOARD_H + 2) {
                dh = (BOARD_Y + BOARD_H + 2) - y;
            }
            gfx_fill_rect(&g_win, BOARD_X - 2, y, 2, dh, COL_WRAP_DASH);
            gfx_fill_rect(&g_win, BOARD_X + BOARD_W, y, 2, dh, COL_WRAP_DASH);
        }
    }
}

static void draw_snake_head(int32_t px, int32_t py) {
    gfx_fill_rect(&g_win, px + 1, py + 1, CELL - 2, CELL - 2, COL_HEAD);
    gfx_fill_rect(&g_win, px + 2, py + 2, CELL - 4, 3, COL_HEAD_HI);

    int32_t e1x = px + 12, e1y = py + 5;
    int32_t e2x = px + 12, e2y = py + 12;
    switch (g_dir) {
        case DIR_RIGHT:
            e1x = px + 12; e1y = py + 5;
            e2x = px + 12; e2y = py + 12;
            break;
        case DIR_LEFT:
            e1x = px + 5; e1y = py + 5;
            e2x = px + 5; e2y = py + 12;
            break;
        case DIR_DOWN:
            e1x = px + 5;  e1y = py + 12;
            e2x = px + 12; e2y = py + 12;
            break;
        case DIR_UP:
            e1x = px + 5;  e1y = py + 5;
            e2x = px + 12; e2y = py + 5;
            break;
    }
    gfx_fill_rect(&g_win, e1x, e1y, 3, 3, COL_EYE);
    gfx_fill_rect(&g_win, e2x, e2y, 3, 3, COL_EYE);
}

static void draw_food(void) {
    if (g_food_x < 0 || g_food_y < 0) {
        return;
    }
    int32_t px = BOARD_X + g_food_x * CELL;
    int32_t py = BOARD_Y + g_food_y * CELL;
    gfx_fill_rect(&g_win, px + 3, py + 4, CELL - 6, CELL - 6, COL_FOOD);
    gfx_fill_rect(&g_win, px + 4, py + 3, CELL - 8, CELL - 4, COL_FOOD);
    gfx_fill_rect(&g_win, px + 6, py + 6, 4, 4, COL_FOOD_HI);
    gfx_fill_rect(&g_win, px + 9, py + 1, 2, 3, COL_FOOD_LEAF);
    gfx_fill_rect(&g_win, px + 11, py + 2, 3, 2, COL_FOOD_LEAF);
}

static void draw_overlay(void) {
    if (g_state != STATE_PAUSED && g_state != STATE_GAME_OVER) {
        return;
    }

    int32_t ow = 244;
    int32_t oh = (g_state == STATE_GAME_OVER) ? 94 : 68;
    int32_t ox = BOARD_X + (BOARD_W - ow) / 2;
    int32_t oy = BOARD_Y + (BOARD_H - oh) / 2;

    uint32_t accent = (g_state == STATE_PAUSED) ? COL_STATE_PAUSE :
                      (g_won ? COL_STATE_PLAY : COL_STATE_OVER);

    gfx_fill_rect(&g_win, ox, oy, ow, oh, COL_PANEL);
    gfx_draw_border(&g_win, ox, oy, ow, oh, accent);
    gfx_fill_rect(&g_win, ox + 1, oy + 1, ow - 2, 3, accent);

    if (g_state == STATE_PAUSED) {
        const char *title = "PAUSED";
        const char *hint = "Space / P to Resume";
        gfx_draw_text(&g_win, ox + (ow - (int32_t)strlen(title) * FONT_WIDTH) / 2,
                      oy + 16, title, COL_STATE_PAUSE, COL_PANEL);
        gfx_draw_text(&g_win, ox + (ow - (int32_t)strlen(hint) * FONT_WIDTH) / 2,
                      oy + 40, hint, COL_FG, COL_PANEL);
    } else {
        const char *title = g_won ? "YOU WIN!" : "GAME OVER";
        char sub[40];
        if (g_new_best) {
            (void)snprintf(sub, sizeof(sub), "NEW BEST: %d!", g_score);
        } else {
            (void)snprintf(sub, sizeof(sub), "Score: %d  Best: %d", g_score, g_best);
        }
        const char *hint = "Press R or Enter";

        gfx_draw_text(&g_win, ox + (ow - (int32_t)strlen(title) * FONT_WIDTH) / 2,
                      oy + 14, title, accent, COL_PANEL);
        gfx_draw_text(&g_win, ox + (ow - (int32_t)strlen(sub) * FONT_WIDTH) / 2,
                      oy + 38, sub, g_new_best ? COL_STATE_PLAY : COL_WHITE, COL_PANEL);
        gfx_draw_text(&g_win, ox + (ow - (int32_t)strlen(hint) * FONT_WIDTH) / 2,
                      oy + 64, hint, COL_MUTED, COL_PANEL);
    }
}

static void render(void) {
    /* Background */
    gfx_fill_rect(&g_win, 0, 0, WIN_W, WIN_H, COL_BG);

    /* Top header banner with Score & Best readout */
    gfx_fill_rect(&g_win, 0, 0, WIN_W, 30, COL_HEADER);
    gfx_fill_rect(&g_win, 0, 30, WIN_W, 2, COL_ACCENT);

    char score_line[48];
    (void)snprintf(score_line, sizeof(score_line), "Score: %d  Best: %d", g_score, g_best);
    gfx_draw_text(&g_win, 20, 7, score_line, COL_WHITE, COL_HEADER);

    char meta_line[32];
    (void)snprintf(meta_line, sizeof(meta_line), "Len: %d  %ums", g_len, (unsigned)g_speed_ms);
    int32_t mx = 500 - (int32_t)strlen(meta_line) * FONT_WIDTH;
    gfx_draw_text(&g_win, mx, 7, meta_line, COL_SUBTLE, COL_HEADER);

    /* Top control bar */
    gfx_fill_rect(&g_win, 0, 32, WIN_W, 34, COL_PANEL);
    gfx_fill_rect(&g_win, 0, 65, WIN_W, 1, COL_BORDER);

    draw_btn(BTN_WALLS_X, BTN_Y, BTN_WALLS_W, BTN_H,
             g_walls ? "Walls: ON" : "Walls: OFF",
             g_walls ? COL_BTN_ON : COL_BTN_OFF,
             COL_WHITE,
             g_walls ? COL_WALL_IN : COL_BORDER);

    draw_btn(BTN_SLOW_X, BTN_Y, BTN_SLOW_W, BTN_H, "Slow",
             (g_speed_ms == SPEED_SLOW_MS) ? COL_BTN_SEL : COL_BTN,
             COL_WHITE,
             (g_speed_ms == SPEED_SLOW_MS) ? COL_ACCENT : COL_BORDER);
    draw_btn(BTN_NORM_X, BTN_Y, BTN_NORM_W, BTN_H, "Norm",
             (g_speed_ms == SPEED_NORM_MS) ? COL_BTN_SEL : COL_BTN,
             COL_WHITE,
             (g_speed_ms == SPEED_NORM_MS) ? COL_ACCENT : COL_BORDER);
    draw_btn(BTN_FAST_X, BTN_Y, BTN_FAST_W, BTN_H, "Fast",
             (g_speed_ms == SPEED_FAST_MS) ? COL_BTN_SEL : COL_BTN,
             COL_WHITE,
             (g_speed_ms == SPEED_FAST_MS) ? COL_ACCENT : COL_BORDER);

    draw_btn(BTN_PAUSE_X, BTN_Y, BTN_PAUSE_W, BTN_H,
             (g_state == STATE_PAUSED) ? "Resume" : "Pause",
             (g_state == STATE_PAUSED) ? COL_BTN_SEL : COL_BTN,
             COL_WHITE,
             (g_state == STATE_PAUSED) ? COL_ACCENT : COL_BORDER);
    draw_btn(BTN_RESTART_X, BTN_Y, BTN_RESTART_W, BTN_H,
             "Restart", COL_BTN, COL_WHITE, COL_BORDER);

    /* Board background grid */
    for (int gy = 0; gy < GRID_H; gy++) {
        for (int gx = 0; gx < GRID_W; gx++) {
            uint32_t col = ((gx + gy) & 1) ? COL_CELL_B : COL_CELL_A;
            gfx_fill_rect(&g_win, BOARD_X + gx * CELL, BOARD_Y + gy * CELL, CELL, CELL, col);
        }
    }

    draw_arena_border();
    draw_food();

    /* Snake body (tail to neck) then head on top */
    for (int i = g_len - 1; i >= 1; i--) {
        int32_t px = BOARD_X + g_snake[i].x * CELL;
        int32_t py = BOARD_Y + g_snake[i].y * CELL;
        uint32_t col = (i & 1) ? COL_BODY_A : COL_BODY_B;
        gfx_fill_rect(&g_win, px + 1, py + 1, CELL - 2, CELL - 2, col);
    }
    if (g_len > 0) {
        draw_snake_head(BOARD_X + g_snake[0].x * CELL,
                        BOARD_Y + g_snake[0].y * CELL);
    }

    draw_overlay();

    /* Bottom status bar */
    gfx_fill_rect(&g_win, 0, 436, WIN_W, 24, COL_PANEL);
    gfx_fill_rect(&g_win, 0, 436, WIN_W, 1, COL_BORDER);
    gfx_draw_text(&g_win, 10, 440,
                  "Arrows/WASD Move | B Walls | Space Pause | R Restart",
                  COL_MUTED, COL_PANEL);

    const char *state_str = "PLAYING";
    uint32_t state_col = COL_STATE_PLAY;
    switch (g_state) {
        case STATE_READY:
            state_str = "READY";
            state_col = COL_STATE_READY;
            break;
        case STATE_PLAYING:
            state_str = "PLAYING";
            state_col = COL_STATE_PLAY;
            break;
        case STATE_PAUSED:
            state_str = "PAUSED";
            state_col = COL_STATE_PAUSE;
            break;
        case STATE_GAME_OVER:
            state_str = "GAME OVER";
            state_col = COL_STATE_OVER;
            break;
    }
    int32_t sx = 510 - (int32_t)strlen(state_str) * FONT_WIDTH;
    gfx_draw_text(&g_win, sx, 440, state_str, state_col, COL_PANEL);

    /* Outer window border */
    gfx_draw_border(&g_win, 0, 0, WIN_W, WIN_H, COL_BORDER);
}

static void toggle_pause(void) {
    if (g_state == STATE_PLAYING) {
        g_state = STATE_PAUSED;
        g_turn_cnt = 0;
    } else if (g_state == STATE_PAUSED) {
        g_state = STATE_PLAYING;
    }
}

int main(void) {
    g_rng = sys_uptime_ms() ^ (sys_getpid() * 0x9E3779B97F4A7C15ULL);
    if (g_rng == 0) {
        g_rng = 0xD1B54A32D192ED03ULL;
    }
    (void)rng_next();
    (void)rng_next();

    load_best_score();
    reset_game();

    if (win_create(WIN_INIT_X, WIN_INIT_Y, WIN_W, WIN_H, "Snake", &g_win) < 0) {
        return 1;
    }

    render();
    (void)win_present(g_win.id, NULL);

    uint64_t next_tick_ms = sys_uptime_ms() + g_speed_ms;

    for (;;) {
        struct win_event ev;
        int64_t r = win_wait_event(g_win.id, &ev, 25);
        if (r < 0) {
            break;
        }

        bool dirty = false;
        if (r == 1) {
            if (ev.type == WIN_EV_CLOSE) {
                break;
            } else if (ev.type == WIN_EV_FOCUS_IN) {
                g_had_focus = true;
            } else if (ev.type == WIN_EV_FOCUS_OUT) {
                g_turn_cnt = 0;
                if (g_had_focus && g_state == STATE_PLAYING) {
                    g_state = STATE_PAUSED;
                    dirty = true;
                }
            } else if (ev.type == WIN_EV_KEY_DOWN) {
                switch (ev.keycode) {
                    case KEY_UP:
                    case KEY_W:
                        queue_direction(DIR_UP);
                        break;
                    case KEY_DOWN:
                    case KEY_S:
                        queue_direction(DIR_DOWN);
                        break;
                    case KEY_LEFT:
                    case KEY_A:
                        queue_direction(DIR_LEFT);
                        break;
                    case KEY_RIGHT:
                    case KEY_D:
                        queue_direction(DIR_RIGHT);
                        break;
                    case KEY_B:
                        g_walls = !g_walls;
                        dirty = true;
                        break;
                    case KEY_SPACE:
                    case KEY_P:
                        toggle_pause();
                        next_tick_ms = sys_uptime_ms() + g_speed_ms;
                        dirty = true;
                        break;
                    case KEY_R:
                        reset_game();
                        next_tick_ms = sys_uptime_ms() + g_speed_ms;
                        dirty = true;
                        break;
                    case KEY_ENTER:
                        if (g_state == STATE_GAME_OVER || g_state == STATE_READY) {
                            reset_game();
                            next_tick_ms = sys_uptime_ms() + g_speed_ms;
                            dirty = true;
                        }
                        break;
                    default:
                        break;
                }
            } else if (ev.type == WIN_EV_MOUSE_DOWN && (ev.changed & MOUSE_BTN_LEFT)) {
                int32_t mx = ev.mouse_x;
                int32_t my = ev.mouse_y;
                if (pt_in(mx, my, BTN_WALLS_X, BTN_Y, BTN_WALLS_W, BTN_H)) {
                    g_walls = !g_walls;
                    dirty = true;
                } else if (pt_in(mx, my, BTN_SLOW_X, BTN_Y, BTN_SLOW_W, BTN_H)) {
                    g_speed_ms = SPEED_SLOW_MS;
                    next_tick_ms = sys_uptime_ms() + g_speed_ms;
                    dirty = true;
                } else if (pt_in(mx, my, BTN_NORM_X, BTN_Y, BTN_NORM_W, BTN_H)) {
                    g_speed_ms = SPEED_NORM_MS;
                    next_tick_ms = sys_uptime_ms() + g_speed_ms;
                    dirty = true;
                } else if (pt_in(mx, my, BTN_FAST_X, BTN_Y, BTN_FAST_W, BTN_H)) {
                    g_speed_ms = SPEED_FAST_MS;
                    next_tick_ms = sys_uptime_ms() + g_speed_ms;
                    dirty = true;
                } else if (pt_in(mx, my, BTN_PAUSE_X, BTN_Y, BTN_PAUSE_W, BTN_H)) {
                    toggle_pause();
                    next_tick_ms = sys_uptime_ms() + g_speed_ms;
                    dirty = true;
                } else if (pt_in(mx, my, BTN_RESTART_X, BTN_Y, BTN_RESTART_W, BTN_H)) {
                    reset_game();
                    next_tick_ms = sys_uptime_ms() + g_speed_ms;
                    dirty = true;
                }
            }
        }

        uint64_t now = sys_uptime_ms();
        if (g_state == STATE_PLAYING && now >= next_tick_ms) {
            step_game();
            next_tick_ms = now + g_speed_ms;
            dirty = true;
        }

        if (dirty) {
            render();
            (void)win_present(g_win.id, NULL);
        }
    }

    if (g_best_dirty) {
        save_best_score();
    }
    (void)win_destroy(g_win.id);
    return 0;
}

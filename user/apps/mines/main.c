#include <brunos/gui.h>
#include <brunos/syscall.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Window dimensions */
#define WIN_W 620
#define WIN_H 440
#define WIN_X 200
#define WIN_Y 100

/* BrunOS flat Windows 8.1 palette */
#define COL_BG         0x001E293Bu
#define COL_PANEL      0x000F172Au
#define COL_INSET      0x00090E18u
#define COL_BORDER     0x00334155u
#define COL_ACCENT     0x0038BDF8u
#define COL_ACTIVE     0x000078D7u
#define COL_WHITE      0x00FFFFFFu
#define COL_FG         0x00E5E7EBu
#define COL_MUTED      0x0094A3B8u

/* Game surface & status colors */
#define COL_CELL_HID   0x00334155u
#define COL_CELL_HOV   0x003F526Au
#define COL_CELL_HI    0x00475569u
#define COL_CELL_LO    0x001B2433u
#define COL_CELL_OPEN  0x00131C2Eu
#define COL_CELL_GRID  0x00223047u
#define COL_CELL_FLAG  0x002A374Cu
#define COL_CELL_BOOM  0x00DC2626u
#define COL_CELL_WRONG 0x003B1820u

#define COL_FLAG_RED   0x00EF4444u
#define COL_FLAG_POLE  0x00E2E8F0u
#define COL_MINE_BODY  0x000B0F19u
#define COL_MINE_SOFT  0x00CBD5E1u
#define COL_WIN_BG     0x00059669u
#define COL_WIN_BANNER 0x00065F46u
#define COL_LOSS_BG    0x00DC2626u
#define COL_LOSS_BAN   0x00991B1Bu
#define COL_COUNTER_M  0x00F87171u
#define COL_SMILEY     0x00FACC15u
#define COL_SMILEY_DK  0x000F172Au

/* Classic readable number colors (1..8) on dark revealed cell */
static const uint32_t g_num_colors[9] = {
    0x00000000u, /* 0 (unused) */
    0x0060A5FAu, /* 1: blue */
    0x004ADE80u, /* 2: green */
    0x00F87171u, /* 3: red */
    0x00818CF8u, /* 4: indigo */
    0x00C24141u, /* 5: maroon */
    0x002DD4BFu, /* 6: teal */
    0x00FFFFFFu, /* 7: white */
    0x0094A3B8u  /* 8: gray */
};

/* Difficulty definitions */
struct difficulty {
    const char *label;
    int width;
    int height;
    int mines;
    int cell_px;
};

static const struct difficulty g_diffs[3] = {
    { "1:Beginner",     9,  9, 10, 28 },
    { "2:Intermediate", 16, 16, 40, 21 },
    { "3:Expert",       30, 16, 99, 19 }
};

/* Layout constants */
#define TOOLBAR_Y      1
#define TOOLBAR_H      30
#define HUD_Y          32
#define HUD_H          36
#define BOARD_AREA_Y   69
#define BOARD_AREA_H   344
#define BANNER_Y       414
#define BANNER_H       25

#define NEW_BTN_X      248
#define NEW_BTN_Y      37
#define NEW_BTN_W      124
#define NEW_BTN_H      26

struct btn_rect {
    int32_t x;
    int32_t y;
    int32_t w;
    int32_t h;
};

static const struct btn_rect g_diff_btns[3] = {
    { 12,  5, 96,  22 },
    { 114, 5, 126, 22 },
    { 246, 5, 80,  22 }
};

/* Board limits */
#define MAX_W     30
#define MAX_H     16
#define MAX_CELLS (MAX_W * MAX_H)

enum cell_state {
    CELL_HIDDEN = 0,
    CELL_REVEALED = 1,
    CELL_FLAGGED = 2
};

struct cell {
    uint8_t is_mine;
    uint8_t state;
    uint8_t adj;
    uint8_t hit_mine;
};

enum game_state {
    GAME_READY = 0,
    GAME_PLAYING = 1,
    GAME_WON = 2,
    GAME_LOST = 3
};

static struct win_info g_win;
static struct cell g_board[MAX_CELLS];

static int g_diff_idx = 0;
static int g_w = 9;
static int g_h = 9;
static int g_total_mines = 10;
static int g_cell_px = 28;
static int32_t g_board_x = 0;
static int32_t g_board_y = 0;

static enum game_state g_state = GAME_READY;
static int g_flags = 0;
static int g_revealed = 0;
static uint64_t g_start_ms = 0;
static uint32_t g_elapsed_s = 0;

static int g_hover_cx = -1;
static int g_hover_cy = -1;

static uint64_t g_rng_state = 0;
static uint64_t g_rng_counter = 1;

static uint64_t xorshift64(void) {
    uint64_t x = g_rng_state;
    if (x == 0) {
        x = sys_uptime_ms() ^ 0x9E3779B97F4A7C15ULL;
    }
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    g_rng_state = x;
    return x;
}

static void reseed_rng(int salt_x, int salt_y) {
    uint64_t up = sys_uptime_ms();
    uint64_t salt = ((uint64_t)(uint32_t)salt_x << 16) ^ (uint64_t)(uint32_t)salt_y;
    g_rng_state ^= up ^ (g_rng_counter++ * 0xBF58476D1CE4E5B9ULL) ^ (salt * 0x94D049BB133111EBULL);
    if (g_rng_state == 0) {
        g_rng_state = 0xD1B54A32D192ED03ULL;
    }
    (void)xorshift64();
    (void)xorshift64();
}

static inline int cell_idx(int cx, int cy) {
    return cy * g_w + cx;
}

static inline int in_bounds(int cx, int cy) {
    return cx >= 0 && cx < g_w && cy >= 0 && cy < g_h;
}

static inline int pt_in_rect(int32_t px, int32_t py, int32_t x, int32_t y, int32_t w, int32_t h) {
    return px >= x && px < (x + w) && py >= y && py < (y + h);
}

static inline int iabs_val(int v) {
    return (v < 0) ? -v : v;
}

static void compute_board_origin(void) {
    int32_t bw = g_w * g_cell_px;
    int32_t bh = g_h * g_cell_px;
    g_board_x = (WIN_W - bw) / 2;
    g_board_y = BOARD_AREA_Y + (BOARD_AREA_H - bh) / 2;
}

static void reset_game(int diff_idx) {
    if (diff_idx < 0 || diff_idx > 2) {
        diff_idx = 0;
    }
    g_diff_idx = diff_idx;
    g_w = g_diffs[diff_idx].width;
    g_h = g_diffs[diff_idx].height;
    g_total_mines = g_diffs[diff_idx].mines;
    g_cell_px = g_diffs[diff_idx].cell_px;
    compute_board_origin();

    memset(g_board, 0, sizeof(g_board));
    g_state = GAME_READY;
    g_flags = 0;
    g_revealed = 0;
    g_start_ms = 0;
    g_elapsed_s = 0;
    g_hover_cx = -1;
    g_hover_cy = -1;

    reseed_rng(diff_idx + 1, g_w);
}

static void place_mines(int safe_cx, int safe_cy) {
    reseed_rng(safe_cx + 3, safe_cy + 7);

    int pool[MAX_CELLS];
    int count = 0;
    for (int cy = 0; cy < g_h; cy++) {
        for (int cx = 0; cx < g_w; cx++) {
            if (iabs_val(cx - safe_cx) <= 1 && iabs_val(cy - safe_cy) <= 1) {
                continue;
            }
            pool[count++] = cell_idx(cx, cy);
        }
    }

    int mines_to_place = g_total_mines;
    if (mines_to_place > count) {
        mines_to_place = count;
    }

    /* Fisher-Yates shuffle of the first mines_to_place entries */
    for (int i = 0; i < mines_to_place; i++) {
        int j = i + (int)(xorshift64() % (uint64_t)(count - i));
        int tmp = pool[i];
        pool[i] = pool[j];
        pool[j] = tmp;
        g_board[pool[i]].is_mine = 1;
    }

    /* Compute adjacent mine counts */
    for (int cy = 0; cy < g_h; cy++) {
        for (int cx = 0; cx < g_w; cx++) {
            struct cell *c = &g_board[cell_idx(cx, cy)];
            if (c->is_mine) {
                c->adj = 0;
                continue;
            }
            uint8_t adj = 0;
            for (int dy = -1; dy <= 1; dy++) {
                for (int dx = -1; dx <= 1; dx++) {
                    if (dx == 0 && dy == 0) continue;
                    int nx = cx + dx;
                    int ny = cy + dy;
                    if (in_bounds(nx, ny) && g_board[cell_idx(nx, ny)].is_mine) {
                        adj++;
                    }
                }
            }
            c->adj = adj;
        }
    }
}

static void update_timer(void) {
    if (g_state != GAME_PLAYING) {
        return;
    }
    uint64_t now = sys_uptime_ms();
    uint64_t sec = (now >= g_start_ms) ? ((now - g_start_ms) / 1000ULL) : 0ULL;
    if (sec > 999ULL) {
        sec = 999ULL;
    }
    g_elapsed_s = (uint32_t)sec;
}

static void trigger_win(void) {
    update_timer();
    g_state = GAME_WON;
    int total = g_w * g_h;
    for (int i = 0; i < total; i++) {
        if (g_board[i].is_mine && g_board[i].state == CELL_HIDDEN) {
            g_board[i].state = CELL_FLAGGED;
        }
    }
    g_flags = g_total_mines;
}

static void trigger_loss(int hit_cx, int hit_cy) {
    update_timer();
    g_state = GAME_LOST;
    int total = g_w * g_h;
    for (int i = 0; i < total; i++) {
        if (g_board[i].is_mine && g_board[i].state != CELL_FLAGGED) {
            g_board[i].state = CELL_REVEALED;
        }
    }
    struct cell *hit = &g_board[cell_idx(hit_cx, hit_cy)];
    hit->hit_mine = 1;
    hit->state = CELL_REVEALED;
}

static void reveal_cell(int start_cx, int start_cy) {
    if (!in_bounds(start_cx, start_cy)) {
        return;
    }
    if (g_state == GAME_WON || g_state == GAME_LOST) {
        return;
    }

    struct cell *first = &g_board[cell_idx(start_cx, start_cy)];
    if (first->state != CELL_HIDDEN) {
        return;
    }

    if (g_state == GAME_READY) {
        place_mines(start_cx, start_cy);
        g_start_ms = sys_uptime_ms();
        g_elapsed_s = 0;
        g_state = GAME_PLAYING;
    }

    if (first->is_mine) {
        trigger_loss(start_cx, start_cy);
        return;
    }

    /* Iterative BFS flood-fill (no recursion) */
    uint16_t queue[MAX_CELLS];
    int head = 0;
    int tail = 0;

    int sidx = cell_idx(start_cx, start_cy);
    g_board[sidx].state = CELL_REVEALED;
    g_revealed++;
    if (g_board[sidx].adj == 0) {
        queue[tail++] = (uint16_t)sidx;
    }

    while (head < tail) {
        int idx = (int)queue[head++];
        int cx = idx % g_w;
        int cy = idx / g_w;

        for (int dy = -1; dy <= 1; dy++) {
            for (int dx = -1; dx <= 1; dx++) {
                if (dx == 0 && dy == 0) continue;
                int nx = cx + dx;
                int ny = cy + dy;
                if (!in_bounds(nx, ny)) continue;
                int nidx = cell_idx(nx, ny);
                struct cell *nc = &g_board[nidx];
                if (nc->state != CELL_HIDDEN || nc->is_mine) continue;

                nc->state = CELL_REVEALED;
                g_revealed++;
                if (nc->adj == 0 && tail < MAX_CELLS) {
                    queue[tail++] = (uint16_t)nidx;
                }
            }
        }
    }

    if (g_revealed >= (g_w * g_h - g_total_mines)) {
        trigger_win();
    }
}

static void toggle_flag(int cx, int cy) {
    if (!in_bounds(cx, cy)) {
        return;
    }
    if (g_state != GAME_READY && g_state != GAME_PLAYING) {
        return;
    }
    struct cell *c = &g_board[cell_idx(cx, cy)];
    if (c->state == CELL_HIDDEN) {
        c->state = CELL_FLAGGED;
        g_flags++;
    } else if (c->state == CELL_FLAGGED) {
        c->state = CELL_HIDDEN;
        g_flags--;
    }
}

static void chord_cell(int cx, int cy) {
    if (!in_bounds(cx, cy) || g_state != GAME_PLAYING) {
        return;
    }
    struct cell *c = &g_board[cell_idx(cx, cy)];
    if (c->state != CELL_REVEALED || c->adj == 0) {
        return;
    }

    int flag_count = 0;
    for (int dy = -1; dy <= 1; dy++) {
        for (int dx = -1; dx <= 1; dx++) {
            if (dx == 0 && dy == 0) continue;
            int nx = cx + dx;
            int ny = cy + dy;
            if (in_bounds(nx, ny) && g_board[cell_idx(nx, ny)].state == CELL_FLAGGED) {
                flag_count++;
            }
        }
    }

    if (flag_count != (int)c->adj) {
        return;
    }

    for (int dy = -1; dy <= 1; dy++) {
        for (int dx = -1; dx <= 1; dx++) {
            if (dx == 0 && dy == 0) continue;
            int nx = cx + dx;
            int ny = cy + dy;
            if (!in_bounds(nx, ny)) continue;
            if (g_board[cell_idx(nx, ny)].state == CELL_HIDDEN) {
                reveal_cell(nx, ny);
                if (g_state != GAME_PLAYING) {
                    return;
                }
            }
        }
    }
}

/* =========================================================================
 * Drawing helpers (flat crisp Windows 8.1 aesthetic)
 * ========================================================================= */
static void put_pixel(int32_t x, int32_t y, uint32_t color) {
    if (x < 0 || x >= (int32_t)g_win.width || y < 0 || y >= (int32_t)g_win.height) {
        return;
    }
    uint32_t *fb = (uint32_t *)(uintptr_t)g_win.buffer;
    fb[(int64_t)y * g_win.width + x] = color;
}

static void draw_char_centered_transparent(int32_t rx, int32_t ry, int32_t rw, int32_t rh,
                                           char ch, uint32_t fg) {
    const uint8_t *glyph = font8x16_glyph(ch);
    int min_r = FONT_HEIGHT, max_r = -1;
    int min_c = FONT_WIDTH, max_c = -1;

    for (int r = 0; r < FONT_HEIGHT; r++) {
        uint8_t bits = glyph[r];
        if (bits == 0) continue;
        if (r < min_r) min_r = r;
        if (r > max_r) max_r = r;
        for (int c = 0; c < FONT_WIDTH; c++) {
            if (bits & (0x80u >> c)) {
                if (c < min_c) min_c = c;
                if (c > max_c) max_c = c;
            }
        }
    }
    if (max_r < min_r || max_c < min_c) {
        return;
    }

    int gw = max_c - min_c + 1;
    int gh = max_r - min_r + 1;
    int32_t ox = rx + (rw - gw) / 2;
    int32_t oy = ry + (rh - gh) / 2;

    for (int r = min_r; r <= max_r; r++) {
        uint8_t bits = glyph[r];
        for (int c = min_c; c <= max_c; c++) {
            if (bits & (0x80u >> c)) {
                put_pixel(ox + (c - min_c), oy + (r - min_r), fg);
            }
        }
    }
}

static void draw_text_transparent(int32_t x, int32_t y, const char *s, uint32_t fg) {
    int32_t cx = x;
    while (*s != '\0') {
        const uint8_t *glyph = font8x16_glyph(*s++);
        for (int r = 0; r < FONT_HEIGHT; r++) {
            uint8_t bits = glyph[r];
            for (int c = 0; c < FONT_WIDTH; c++) {
                if (bits & (0x80u >> c)) {
                    put_pixel(cx + c, y + r, fg);
                }
            }
        }
        cx += FONT_WIDTH;
    }
}

static void draw_flag_icon(int32_t x, int32_t y, int32_t s) {
    int32_t cx = x + s / 2;
    int32_t pole_x = cx;
    int32_t top_y = y + (s >= 24 ? 5 : 3);
    int32_t base_y = y + s - (s >= 24 ? 6 : 4);
    int32_t base_w = (s >= 24) ? 12 : (s >= 21 ? 9 : 8);
    int32_t flag_w = (s >= 24) ? 9 : 7;
    int32_t flag_h = (s >= 24) ? 9 : 7;

    /* Vertical pole */
    gfx_fill_rect(&g_win, pole_x, top_y, 2, base_y - top_y, COL_FLAG_POLE);
    /* Flat triangular-stepped red flag pointing left */
    for (int32_t row = 0; row < flag_h; row++) {
        int32_t dist = (row < flag_h / 2) ? row : (flag_h - 1 - row);
        int32_t len = 2 + (dist * (flag_w - 2)) / (flag_h / 2);
        gfx_fill_rect(&g_win, pole_x - len, top_y + row, len, 1, COL_FLAG_RED);
    }
    /* Base stand */
    gfx_fill_rect(&g_win, cx - base_w / 2 + 1, base_y, base_w, 2, COL_FLAG_POLE);
    gfx_fill_rect(&g_win, cx - base_w / 2 + 2, base_y - 1, base_w - 2, 1, COL_FLAG_POLE);
}

static void draw_mine_icon(int32_t x, int32_t y, int32_t s, uint32_t body_col) {
    int32_t cx = x + s / 2;
    int32_t cy = y + s / 2;
    int32_t r = (s >= 24) ? 5 : 4;
    int32_t sp = (s >= 24) ? 8 : 6;

    /* Cardinal spikes */
    gfx_fill_rect(&g_win, cx - 1, cy - sp, 2, sp * 2, body_col);
    gfx_fill_rect(&g_win, cx - sp, cy - 1, sp * 2, 2, body_col);

    /* Diagonal corner spikes */
    int32_t d = (s >= 24) ? 5 : 4;
    gfx_fill_rect(&g_win, cx - d - 1, cy - d - 1, 2, 2, body_col);
    gfx_fill_rect(&g_win, cx + d - 1, cy - d - 1, 2, 2, body_col);
    gfx_fill_rect(&g_win, cx - d - 1, cy + d - 1, 2, 2, body_col);
    gfx_fill_rect(&g_win, cx + d - 1, cy + d - 1, 2, 2, body_col);

    /* Main octagonal-ish body */
    gfx_fill_rect(&g_win, cx - r, cy - r + 1, r * 2, (r - 1) * 2, body_col);
    gfx_fill_rect(&g_win, cx - r + 1, cy - r, (r - 1) * 2, r * 2, body_col);

    /* Specular highlight */
    gfx_fill_rect(&g_win, cx - r + 2, cy - r + 2, 2, 2, COL_WHITE);
}

static void draw_wrong_x(int32_t x, int32_t y, int32_t s) {
    int32_t pad = 3;
    int32_t n = s - pad * 2;
    for (int32_t i = 0; i < n; i++) {
        gfx_fill_rect(&g_win, x + pad + i, y + pad + i, 2, 2, COL_FLAG_RED);
        gfx_fill_rect(&g_win, x + pad + (n - 1 - i) - 1, y + pad + i, 2, 2, COL_FLAG_RED);
    }
}

static void draw_status_icon(int32_t x, int32_t y) {
    /* 16x16 flat square badge face */
    gfx_fill_rect(&g_win, x, y, 16, 16, COL_SMILEY);
    gfx_draw_border(&g_win, x, y, 16, 16, COL_SMILEY_DK);

    if (g_state == GAME_WON) {
        /* Cool shades + wide smile */
        gfx_fill_rect(&g_win, x + 2, y + 5, 12, 2, COL_SMILEY_DK);
        gfx_fill_rect(&g_win, x + 3, y + 7, 4, 2, COL_SMILEY_DK);
        gfx_fill_rect(&g_win, x + 9, y + 7, 4, 2, COL_SMILEY_DK);
        gfx_fill_rect(&g_win, x + 4, y + 11, 8, 1, COL_SMILEY_DK);
        gfx_fill_rect(&g_win, x + 3, y + 10, 1, 1, COL_SMILEY_DK);
        gfx_fill_rect(&g_win, x + 12, y + 10, 1, 1, COL_SMILEY_DK);
    } else if (g_state == GAME_LOST) {
        /* X eyes + flat frown */
        put_pixel(x + 4, y + 5, COL_SMILEY_DK);
        put_pixel(x + 6, y + 5, COL_SMILEY_DK);
        put_pixel(x + 5, y + 6, COL_SMILEY_DK);
        put_pixel(x + 4, y + 7, COL_SMILEY_DK);
        put_pixel(x + 6, y + 7, COL_SMILEY_DK);

        put_pixel(x + 9, y + 5, COL_SMILEY_DK);
        put_pixel(x + 11, y + 5, COL_SMILEY_DK);
        put_pixel(x + 10, y + 6, COL_SMILEY_DK);
        put_pixel(x + 9, y + 7, COL_SMILEY_DK);
        put_pixel(x + 11, y + 7, COL_SMILEY_DK);

        gfx_fill_rect(&g_win, x + 5, y + 11, 6, 1, COL_SMILEY_DK);
        put_pixel(x + 4, y + 12, COL_SMILEY_DK);
        put_pixel(x + 11, y + 12, COL_SMILEY_DK);
    } else {
        /* Friendly eyes + smile */
        gfx_fill_rect(&g_win, x + 4, y + 5, 2, 2, COL_SMILEY_DK);
        gfx_fill_rect(&g_win, x + 10, y + 5, 2, 2, COL_SMILEY_DK);
        gfx_fill_rect(&g_win, x + 5, y + 11, 6, 1, COL_SMILEY_DK);
        put_pixel(x + 4, y + 10, COL_SMILEY_DK);
        put_pixel(x + 11, y + 10, COL_SMILEY_DK);
    }
}

static void draw_toolbar(void) {
    gfx_fill_rect(&g_win, 1, TOOLBAR_Y, WIN_W - 2, TOOLBAR_H, COL_PANEL);
    gfx_fill_rect(&g_win, 1, TOOLBAR_Y + TOOLBAR_H, WIN_W - 2, 1, COL_BORDER);

    for (int i = 0; i < 3; i++) {
        const struct btn_rect *b = &g_diff_btns[i];
        int active = (i == g_diff_idx);
        uint32_t bg = active ? COL_ACTIVE : COL_BG;
        uint32_t fg = active ? COL_WHITE : COL_FG;
        uint32_t br = active ? COL_ACCENT : COL_BORDER;

        gfx_fill_rect(&g_win, b->x, b->y, b->w, b->h, bg);
        gfx_draw_border(&g_win, b->x, b->y, b->w, b->h, br);

        int32_t tw = (int32_t)strlen(g_diffs[i].label) * FONT_WIDTH;
        int32_t tx = b->x + (b->w - tw) / 2;
        int32_t ty = b->y + (b->h - FONT_HEIGHT) / 2;
        draw_text_transparent(tx, ty, g_diffs[i].label, fg);
    }

    const char *hint = "R:New  Esc:Quit";
    draw_text_transparent(WIN_W - 14 - (int32_t)strlen(hint) * FONT_WIDTH, 8, hint, COL_MUTED);
}

static void draw_hud(void) {
    gfx_fill_rect(&g_win, 1, HUD_Y, WIN_W - 2, HUD_H, COL_PANEL);
    gfx_fill_rect(&g_win, 1, HUD_Y + HUD_H, WIN_W - 2, 1, COL_BORDER);

    /* Left: Mine counter box */
    int32_t mines_left = g_total_mines - g_flags;
    if (mines_left < -99) mines_left = -99;
    if (mines_left > 999) mines_left = 999;

    char mbuf[16];
    snprintf(mbuf, sizeof(mbuf), "%03d", (int)mines_left);

    gfx_fill_rect(&g_win, 14, 38, 108, 24, COL_INSET);
    gfx_draw_border(&g_win, 14, 38, 108, 24, COL_BORDER);
    draw_text_transparent(32, 42, "MINES", COL_MUTED);
    draw_text_transparent(80, 42, mbuf, COL_COUNTER_M);

    /* Center: New Game status button */
    uint32_t btn_bg = COL_ACTIVE;
    uint32_t btn_br = COL_ACCENT;
    const char *status_txt = "PLAY";
    if (g_state == GAME_WON) {
        btn_bg = COL_WIN_BG;
        btn_br = 0x0034D399u;
        status_txt = "WIN!";
    } else if (g_state == GAME_LOST) {
        btn_bg = COL_LOSS_BG;
        btn_br = 0x00FCA5A5u;
        status_txt = "BOOM";
    }

    gfx_fill_rect(&g_win, NEW_BTN_X, NEW_BTN_Y, NEW_BTN_W, NEW_BTN_H, btn_bg);
    gfx_draw_border(&g_win, NEW_BTN_X, NEW_BTN_Y, NEW_BTN_W, NEW_BTN_H, btn_br);
    draw_status_icon(NEW_BTN_X + 34, NEW_BTN_Y + 5);
    draw_text_transparent(NEW_BTN_X + 58, NEW_BTN_Y + 5, status_txt, COL_WHITE);

    /* Right: Timer box */
    char tbuf[16];
    snprintf(tbuf, sizeof(tbuf), "%03d", (int)g_elapsed_s);

    gfx_fill_rect(&g_win, WIN_W - 122, 38, 108, 24, COL_INSET);
    gfx_draw_border(&g_win, WIN_W - 122, 38, 108, 24, COL_BORDER);
    draw_text_transparent(WIN_W - 100, 42, "TIME", COL_MUTED);
    draw_text_transparent(WIN_W - 60, 42, tbuf, COL_ACCENT);
}

static void draw_cell(int cx, int cy) {
    const struct cell *c = &g_board[cell_idx(cx, cy)];
    int32_t x = g_board_x + cx * g_cell_px;
    int32_t y = g_board_y + cy * g_cell_px;
    int32_t s = g_cell_px;

    if (c->state == CELL_REVEALED) {
        if (c->hit_mine) {
            gfx_fill_rect(&g_win, x, y, s, s, COL_CELL_BOOM);
            gfx_draw_border(&g_win, x, y, s, s, 0x007F1D1Du);
            draw_mine_icon(x, y, s, COL_MINE_BODY);
        } else if (c->is_mine) {
            gfx_fill_rect(&g_win, x, y, s, s, COL_CELL_OPEN);
            gfx_draw_border(&g_win, x, y, s, s, COL_CELL_GRID);
            draw_mine_icon(x, y, s, COL_MINE_SOFT);
        } else {
            gfx_fill_rect(&g_win, x, y, s, s, COL_CELL_OPEN);
            gfx_draw_border(&g_win, x, y, s, s, COL_CELL_GRID);
            if (c->adj >= 1 && c->adj <= 8) {
                char digit = (char)('0' + c->adj);
                draw_char_centered_transparent(x, y, s, s, digit, g_num_colors[c->adj]);
            }
        }
    } else if (c->state == CELL_FLAGGED) {
        if (g_state == GAME_LOST && !c->is_mine) {
            gfx_fill_rect(&g_win, x, y, s, s, COL_CELL_WRONG);
            gfx_draw_border(&g_win, x, y, s, s, COL_CELL_GRID);
            draw_flag_icon(x, y, s);
            draw_wrong_x(x, y, s);
        } else {
            gfx_fill_rect(&g_win, x, y, s, s, COL_CELL_FLAG);
            gfx_fill_rect(&g_win, x, y, s - 1, 1, COL_CELL_HI);
            gfx_fill_rect(&g_win, x, y, 1, s - 1, COL_CELL_HI);
            gfx_fill_rect(&g_win, x, y + s - 1, s, 1, COL_CELL_LO);
            gfx_fill_rect(&g_win, x + s - 1, y, 1, s, COL_CELL_LO);
            draw_flag_icon(x, y, s);
        }
    } else {
        int hovered = (cx == g_hover_cx && cy == g_hover_cy) &&
                      (g_state == GAME_READY || g_state == GAME_PLAYING);
        gfx_fill_rect(&g_win, x, y, s, s, hovered ? COL_CELL_HOV : COL_CELL_HID);
        gfx_fill_rect(&g_win, x, y, s - 1, 1, COL_CELL_HI);
        gfx_fill_rect(&g_win, x, y, 1, s - 1, COL_CELL_HI);
        gfx_fill_rect(&g_win, x, y + s - 1, s, 1, COL_CELL_LO);
        gfx_fill_rect(&g_win, x + s - 1, y, 1, s, COL_CELL_LO);
    }
}

static void draw_board(void) {
    int32_t bw = g_w * g_cell_px;
    int32_t bh = g_h * g_cell_px;

    gfx_fill_rect(&g_win, 1, BOARD_AREA_Y, WIN_W - 2, BOARD_AREA_H, COL_BG);

    /* Subtle frame around the board */
    gfx_draw_border(&g_win, g_board_x - 2, g_board_y - 2, bw + 4, bh + 4, COL_BORDER);
    gfx_draw_border(&g_win, g_board_x - 1, g_board_y - 1, bw + 2, bh + 2, COL_PANEL);

    for (int cy = 0; cy < g_h; cy++) {
        for (int cx = 0; cx < g_w; cx++) {
            draw_cell(cx, cy);
        }
    }
}

static void draw_banner(void) {
    uint32_t bg = COL_PANEL;
    uint32_t fg = COL_MUTED;
    char msg[80];

    if (g_state == GAME_LOST) {
        bg = COL_LOSS_BAN;
        fg = COL_WHITE;
        snprintf(msg, sizeof(msg), "BOOM! Click New Game or press R");
    } else if (g_state == GAME_WON) {
        bg = COL_WIN_BANNER;
        fg = COL_WHITE;
        snprintf(msg, sizeof(msg), "YOU WIN! Time: %us", (unsigned)g_elapsed_s);
    } else if (g_state == GAME_PLAYING) {
        snprintf(msg, sizeof(msg), "LMB: reveal  |  RMB: flag  |  Click number: chord");
    } else {
        snprintf(msg, sizeof(msg), "First click is always safe  |  LMB: reveal  |  RMB: flag");
    }

    gfx_fill_rect(&g_win, 1, BANNER_Y, WIN_W - 2, BANNER_H, bg);
    gfx_fill_rect(&g_win, 1, BANNER_Y - 1, WIN_W - 2, 1, COL_BORDER);

    int32_t tw = (int32_t)strlen(msg) * FONT_WIDTH;
    int32_t tx = (WIN_W - tw) / 2;
    int32_t ty = BANNER_Y + (BANNER_H - FONT_HEIGHT) / 2;
    draw_text_transparent(tx, ty, msg, fg);
}

static void draw_full(void) {
    gfx_fill_rect(&g_win, 0, 0, WIN_W, WIN_H, COL_BG);
    draw_toolbar();
    draw_hud();
    draw_board();
    draw_banner();
    gfx_draw_border(&g_win, 0, 0, WIN_W, WIN_H, COL_BORDER);
}

static int board_cell_from_mouse(int32_t mx, int32_t my, int *out_cx, int *out_cy) {
    int32_t bw = g_w * g_cell_px;
    int32_t bh = g_h * g_cell_px;
    if (mx < g_board_x || mx >= g_board_x + bw ||
        my < g_board_y || my >= g_board_y + bh) {
        return 0;
    }
    *out_cx = (mx - g_board_x) / g_cell_px;
    *out_cy = (my - g_board_y) / g_cell_px;
    return 1;
}

int main(void) {
    if (win_create(WIN_X, WIN_Y, WIN_W, WIN_H, "Minesweeper", &g_win) < 0) {
        return 1;
    }

    reset_game(0);
    draw_full();
    (void)win_present(g_win.id, NULL);

    for (;;) {
        struct win_event ev;
        int64_t r = win_wait_event(g_win.id, &ev, 100);
        int dirty = 0;

        if (r < 0) {
            break;
        }

        if (r == 1) {
            if (ev.type == WIN_EV_CLOSE) {
                break;
            } else if (ev.type == WIN_EV_KEY_DOWN) {
                if (ev.keycode == KEY_ESC || ev.ch == 27) {
                    break;
                } else if (ev.keycode == KEY_R || ev.ch == 'r' || ev.ch == 'R') {
                    reset_game(g_diff_idx);
                    dirty = 1;
                } else if (ev.keycode == KEY_1 || ev.ch == '1') {
                    reset_game(0);
                    dirty = 1;
                } else if (ev.keycode == KEY_2 || ev.ch == '2') {
                    reset_game(1);
                    dirty = 1;
                } else if (ev.keycode == KEY_3 || ev.ch == '3') {
                    reset_game(2);
                    dirty = 1;
                }
            } else if (ev.type == WIN_EV_MOUSE_MOVE) {
                int ncx = -1, ncy = -1;
                if (!board_cell_from_mouse(ev.mouse_x, ev.mouse_y, &ncx, &ncy)) {
                    ncx = -1;
                    ncy = -1;
                }
                if (ncx != g_hover_cx || ncy != g_hover_cy) {
                    int old_cx = g_hover_cx;
                    int old_cy = g_hover_cy;
                    g_hover_cx = ncx;
                    g_hover_cy = ncy;
                    if (g_state == GAME_READY || g_state == GAME_PLAYING) {
                        if (in_bounds(old_cx, old_cy)) {
                            draw_cell(old_cx, old_cy);
                        }
                        if (in_bounds(g_hover_cx, g_hover_cy)) {
                            draw_cell(g_hover_cx, g_hover_cy);
                        }
                        struct win_rect dmg = {
                            g_board_x, g_board_y,
                            g_w * g_cell_px, g_h * g_cell_px
                        };
                        (void)win_present(g_win.id, &dmg);
                    }
                }
            } else if (ev.type == WIN_EV_MOUSE_DOWN) {
                int left_down  = (ev.changed & MOUSE_BTN_LEFT) && (ev.buttons & MOUSE_BTN_LEFT);
                int right_down = (ev.changed & MOUSE_BTN_RIGHT) && (ev.buttons & MOUSE_BTN_RIGHT);
                int mid_down   = (ev.changed & MOUSE_BTN_MIDDLE) && (ev.buttons & MOUSE_BTN_MIDDLE);

                if (left_down) {
                    int handled = 0;
                    for (int i = 0; i < 3; i++) {
                        const struct btn_rect *b = &g_diff_btns[i];
                        if (pt_in_rect(ev.mouse_x, ev.mouse_y, b->x, b->y, b->w, b->h)) {
                            reset_game(i);
                            dirty = 1;
                            handled = 1;
                            break;
                        }
                    }
                    if (!handled && pt_in_rect(ev.mouse_x, ev.mouse_y,
                                               NEW_BTN_X, NEW_BTN_Y, NEW_BTN_W, NEW_BTN_H)) {
                        reset_game(g_diff_idx);
                        dirty = 1;
                        handled = 1;
                    }
                    if (!handled) {
                        int cx, cy;
                        if (board_cell_from_mouse(ev.mouse_x, ev.mouse_y, &cx, &cy)) {
                            struct cell *c = &g_board[cell_idx(cx, cy)];
                            if (c->state == CELL_REVEALED && c->adj > 0) {
                                chord_cell(cx, cy);
                            } else {
                                reveal_cell(cx, cy);
                            }
                            dirty = 1;
                        }
                    }
                } else if (right_down) {
                    int cx, cy;
                    if (board_cell_from_mouse(ev.mouse_x, ev.mouse_y, &cx, &cy)) {
                        toggle_flag(cx, cy);
                        dirty = 1;
                    }
                } else if (mid_down) {
                    int cx, cy;
                    if (board_cell_from_mouse(ev.mouse_x, ev.mouse_y, &cx, &cy)) {
                        chord_cell(cx, cy);
                        dirty = 1;
                    }
                }
            }
        }

        if (g_state == GAME_PLAYING) {
            uint32_t prev_s = g_elapsed_s;
            update_timer();
            if (g_elapsed_s != prev_s) {
                draw_hud();
                struct win_rect dmg = { 1, HUD_Y, WIN_W - 2, HUD_H + 1 };
                (void)win_present(g_win.id, &dmg);
            }
        }

        if (dirty) {
            draw_full();
            (void)win_present(g_win.id, NULL);
        }
    }

    (void)win_destroy(g_win.id);
    return 0;
}

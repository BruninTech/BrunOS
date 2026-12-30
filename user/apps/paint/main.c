#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "brunos/fs.h"
#include "brunos/gui.h"
#include "brunos/input.h"
#include "brunos/syscall.h"
#include "stb_image.h"

/* Window & canvas geometry */
#define WIN_W       720
#define WIN_H       520
#define WIN_INIT_X  150
#define WIN_INIT_Y  70

#define CANVAS_X    12
#define CANVAS_Y    76
#define CANVAS_W    696
#define CANVAS_H    360
#define CANVAS_PX   ((size_t)CANVAS_W * (size_t)CANVAS_H)
#define CANVAS_BYTES (CANVAS_PX * sizeof(uint32_t))

/* Layout regions */
#define TB_H        70
#define TB_ROW1_Y   6
#define TB_ROW2_Y   38
#define BTN_H       26

#define PAL_Y       440
#define PAL_H       46

#define STATUS_Y    486
#define STATUS_H    34

#define PROMPT_X    104
#define PROMPT_Y    491
#define PROMPT_W    496
#define PROMPT_H    24
#define PROMPT_TX   110
#define PROMPT_VIS  60
#define PROMPT_OK_X 606
#define PROMPT_OK_W 48
#define PROMPT_CX_X 660
#define PROMPT_CX_W 48
#define BLINK_MS    500ULL

/* Flat Windows 8.1 BrunOS palette */
#define BG          0x001E293Bu
#define TOOLBAR     0x000F172Au
#define STATUS_BG   0x000B1220u
#define PROMPT_BG   0x00111827u
#define BORDER      0x00334155u
#define BTN_BG      0x00263549u
#define ACCENT      0x0038BDF8u
#define ACTIVE      0x000078D7u
#define WHITE       0x00FFFFFFu
#define FG          0x00E5E7EBu
#define MUTED       0x0094A3B8u
#define OK_COL      0x004ADE80u
#define WARN_COL    0x00FBBF24u
#define ERR_COL     0x00F87171u

/* Safety guards for image loading */
#define MAX_IMG_FILE_SIZE (64ULL * 1024ULL * 1024ULL)
#define MAX_IMG_DIM       8192
#define MAX_IMG_PIXELS    32000000ULL
#define IO_CHUNK_MAX      65536u
#define READ_BUF_SIZE     32768

#define UNDO_MAX          5
#define DEFAULT_DISK_PATH "/disk/Pictures/drawing.bmp"
#define DEFAULT_TMP_PATH  "/tmp/drawing.bmp"

enum tool_id {
    TOOL_PENCIL = 0,
    TOOL_ERASER,
    TOOL_LINE,
    TOOL_RECT,
    TOOL_FRECT,
    TOOL_CIRCLE,
    TOOL_FILL,
    TOOL_PICKER,
    TOOL_COUNT
};

enum ui_mode {
    MODE_DRAW = 0,
    MODE_OPEN_PROMPT,
    MODE_SAVE_PROMPT
};

struct btn_def {
    int32_t x, y, w, h;
    const char *label;
};

static const struct btn_def g_tool_btns[TOOL_COUNT] = {
    {  12, TB_ROW1_Y, 60, BTN_H, "Pencil" },
    {  78, TB_ROW1_Y, 60, BTN_H, "Eraser" },
    { 144, TB_ROW1_Y, 48, BTN_H, "Line"   },
    { 198, TB_ROW1_Y, 48, BTN_H, "Rect"   },
    { 252, TB_ROW1_Y, 54, BTN_H, "FRect"  },
    { 312, TB_ROW1_Y, 60, BTN_H, "Circle" },
    { 378, TB_ROW1_Y, 48, BTN_H, "Fill"   },
    { 432, TB_ROW1_Y, 60, BTN_H, "Picker" }
};

#define SIZE_COUNT 4
static const int g_sizes[SIZE_COUNT] = { 1, 3, 6, 10 };
static const struct btn_def g_size_btns[SIZE_COUNT] = {
    { 544, TB_ROW1_Y, 34, BTN_H, "1"  },
    { 584, TB_ROW1_Y, 34, BTN_H, "3"  },
    { 624, TB_ROW1_Y, 34, BTN_H, "6"  },
    { 664, TB_ROW1_Y, 40, BTN_H, "10" }
};

static const struct btn_def g_btn_open  = {  12, TB_ROW2_Y, 64, BTN_H, "Open"  };
static const struct btn_def g_btn_save  = {  84, TB_ROW2_Y, 64, BTN_H, "Save"  };
static const struct btn_def g_btn_undo  = { 168, TB_ROW2_Y, 64, BTN_H, "Undo"  };
static const struct btn_def g_btn_clear = { 240, TB_ROW2_Y, 64, BTN_H, "Clear" };

#define PAL_SW_COUNT 16
#define PAL_SW_COLS  8
#define PAL_SW_X0    58
#define PAL_SW_Y0    447
#define PAL_SW_W     24
#define PAL_SW_H     15
#define PAL_SW_GX    4
#define PAL_SW_GY    2

static const uint32_t g_palette[PAL_SW_COUNT] = {
    /* Row 0 */
    0x00000000u, /* black */
    0x00475569u, /* dark slate */
    0x0094A3B8u, /* gray */
    0x00FFFFFFu, /* white */
    0x00E81123u, /* red */
    0x00F97316u, /* orange */
    0x00FACC15u, /* yellow */
    0x0084CC16u, /* lime */
    /* Row 1 */
    0x0010B981u, /* emerald */
    0x000D9488u, /* teal */
    0x0038BDF8u, /* cyan/accent */
    0x000078D7u, /* blue */
    0x001E3A8Au, /* navy */
    0x007C3AEDu, /* purple */
    0x00EC4899u, /* magenta */
    0x0092400Eu  /* brown */
};

#define RGB_BASE_X   390
#define RGB_STRIDE   110
#define RGB_BTN_Y    451
#define RGB_BTN_W    24
#define RGB_BTN_H    24

struct vfs_reader {
    int fd;
    uint8_t buf[READ_BUF_SIZE];
    int pos;
    int len;
    int eof;
};

static struct win_info g_win;
static uint32_t *g_canvas = NULL;
static uint32_t *g_preview = NULL;
static uint32_t *g_undo[UNDO_MAX];
static int g_undo_count = 0;

static enum tool_id g_tool = TOOL_PENCIL;
static int g_brush_size = 3;
static uint32_t g_color = 0x00000000u;

static int g_drawing = 0;       /* active Pencil / Eraser stroke */
static int g_dragging = 0;      /* active shape preview drag */
static int g_last_x = 0;
static int g_last_y = 0;
static int g_drag_sx = 0;
static int g_drag_sy = 0;
static int g_drag_undo_pushed = 0;
static int g_prev_x0 = 0;
static int g_prev_y0 = 0;
static int g_prev_x1 = 0;
static int g_prev_y1 = 0;

static int g_mouse_valid = 0;
static int g_mouse_cx = 0;
static int g_mouse_cy = 0;

static int g_has_disk = 0;
static int g_focused = 1;
static int g_modified = 0;
static char g_cur_path[VFS_PATH_MAX];

static enum ui_mode g_mode = MODE_DRAW;
static char g_pbuf[VFS_PATH_MAX];
static int g_plen = 0;
static int g_pcursor = 0;
static int g_pscroll = 0;
static uint64_t g_blink_base_ms = 0;
static int g_cursor_vis = 1;

static char g_status[96];
static uint32_t g_status_col = MUTED;

/* ---------------- Utility helpers ---------------- */

static int pt_in(int32_t px, int32_t py, int32_t x, int32_t y, int32_t w, int32_t h) {
    return px >= x && px < x + w && py >= y && py < y + h;
}

static int clamp_i(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static int min_i(int a, int b) { return a < b ? a : b; }
static int max_i(int a, int b) { return a > b ? a : b; }

static uint32_t isqrt_u64(uint64_t n) {
    uint64_t res = 0;
    uint64_t bit = 1ULL << 62;
    while (bit > n) bit >>= 2;
    while (bit != 0) {
        if (n >= res + bit) {
            n -= res + bit;
            res = (res >> 1) + bit;
        } else {
            res >>= 1;
        }
        bit >>= 2;
    }
    return (uint32_t)res;
}

static const char *default_save_path(void) {
    return g_has_disk ? DEFAULT_DISK_PATH : DEFAULT_TMP_PATH;
}

static void set_status(const char *msg, uint32_t col) {
    strncpy(g_status, msg, sizeof(g_status) - 1);
    g_status[sizeof(g_status) - 1] = '\0';
    g_status_col = col;
}

static void blink_reset(void) {
    g_blink_base_ms = sys_uptime_ms();
    g_cursor_vis = 1;
}

static int compute_blink_vis(void) {
    if (!g_focused) return 0;
    return (((sys_uptime_ms() - g_blink_base_ms) / BLINK_MS) % 2ULL) == 0ULL;
}

static void ensure_prompt_visible(void) {
    if (g_pcursor < g_pscroll) g_pscroll = g_pcursor;
    if (g_pcursor > g_pscroll + PROMPT_VIS) g_pscroll = g_pcursor - PROMPT_VIS;
    if (g_pscroll < 0) g_pscroll = 0;
}

static void draw_clipped_text(int32_t x, int32_t y, const char *s, int max_chars,
                              uint32_t fg, uint32_t bg) {
    char buf[100];
    if (max_chars <= 0) return;
    if (max_chars >= (int)sizeof(buf)) max_chars = (int)sizeof(buf) - 1;
    int len = (int)strlen(s);
    if (len > max_chars) {
        if (max_chars > 3) {
            memcpy(buf, s, (size_t)(max_chars - 3));
            buf[max_chars - 3] = '.';
            buf[max_chars - 2] = '.';
            buf[max_chars - 1] = '.';
            buf[max_chars] = '\0';
        } else {
            memcpy(buf, s, (size_t)max_chars);
            buf[max_chars] = '\0';
        }
    } else {
        memcpy(buf, s, (size_t)len + 1);
    }
    gfx_draw_text(&g_win, x, y, buf, fg, bg);
}

static void draw_button(const struct btn_def *b, uint32_t bg, uint32_t fg, uint32_t border) {
    gfx_fill_rect(&g_win, b->x, b->y, b->w, b->h, bg);
    gfx_draw_border(&g_win, b->x, b->y, b->w, b->h, border);
    int len = (int)strlen(b->label);
    int32_t tx = b->x + (b->w - len * FONT_WIDTH) / 2;
    int32_t ty = b->y + (b->h - FONT_HEIGHT) / 2;
    gfx_draw_text(&g_win, tx, ty, b->label, fg, bg);
}

/* ---------------- Undo stack (lazy heap allocation) ---------------- */

static int push_undo(void) {
    if (g_canvas == NULL) return -1;

    uint32_t *slot = NULL;
    if (g_undo_count < UNDO_MAX) {
        if (g_undo[g_undo_count] == NULL) {
            g_undo[g_undo_count] = (uint32_t *)malloc(CANVAS_BYTES);
            if (g_undo[g_undo_count] == NULL) {
                set_status("Undo buffer out of memory", WARN_COL);
                return -1;
            }
        }
        slot = g_undo[g_undo_count];
        g_undo_count++;
    } else {
        /* Rotate oldest slot to top to avoid shifting pixel buffers */
        slot = g_undo[0];
        for (int i = 0; i < UNDO_MAX - 1; i++) {
            g_undo[i] = g_undo[i + 1];
        }
        g_undo[UNDO_MAX - 1] = slot;
    }

    memcpy(slot, g_canvas, CANVAS_BYTES);
    return 0;
}

static void discard_top_undo(void) {
    if (g_undo_count > 0) {
        g_undo_count--;
    }
}

static int ensure_preview_buf(void) {
    if (g_preview != NULL) return 0;
    g_preview = (uint32_t *)malloc(CANVAS_BYTES);
    if (g_preview == NULL) {
        set_status("Out of memory for shape preview", ERR_COL);
        return -1;
    }
    return 0;
}

/* ---------------- Rendering ---------------- */

static void blit_canvas_rect(int32_t x0, int32_t y0, int32_t x1, int32_t y1, int present) {
    if (g_canvas == NULL || g_win.buffer == 0) return;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= CANVAS_W) x1 = CANVAS_W - 1;
    if (y1 >= CANVAS_H) y1 = CANVAS_H - 1;
    if (x0 > x1 || y0 > y1) return;

    int32_t w = x1 - x0 + 1;
    int32_t h = y1 - y0 + 1;
    uint32_t *fb = (uint32_t *)(uintptr_t)g_win.buffer;
    uint32_t stride = g_win.pitch / 4u;

    for (int32_t r = 0; r < h; r++) {
        int32_t cy = y0 + r;
        const uint32_t *src = g_canvas + (size_t)cy * CANVAS_W + (size_t)x0;
        uint32_t *dst = fb + (size_t)(CANVAS_Y + cy) * stride + (size_t)(CANVAS_X + x0);
        memcpy(dst, src, (size_t)w * sizeof(uint32_t));
    }

    if (present) {
        struct win_rect dmg = { CANVAS_X + x0, CANVAS_Y + y0, w, h };
        (void)win_present(g_win.id, &dmg);
    }
}

static void draw_row2_info(void) {
    gfx_fill_rect(&g_win, 326, TB_ROW2_Y, WIN_W - 338, BTN_H, TOOLBAR);
    char info[48];
    snprintf(info, sizeof(info), "%-6s | %2dpx | Undo:%d/%d%s",
             g_tool_btns[g_tool].label, g_brush_size, g_undo_count, UNDO_MAX,
             g_modified ? " *" : "");
    gfx_draw_text(&g_win, 328, TB_ROW2_Y + 5, info, MUTED, TOOLBAR);

    char coord[16];
    if (g_mouse_valid) {
        snprintf(coord, sizeof(coord), "%3d,%3d", g_mouse_cx, g_mouse_cy);
    } else {
        snprintf(coord, sizeof(coord), "%dx%d", CANVAS_W, CANVAS_H);
    }
    int32_t cx = WIN_W - 14 - (int32_t)strlen(coord) * FONT_WIDTH;
    gfx_draw_text(&g_win, cx, TB_ROW2_Y + 5, coord, FG, TOOLBAR);
}

static void draw_toolbar(int present) {
    gfx_fill_rect(&g_win, 0, 0, WIN_W, TB_H, TOOLBAR);
    gfx_fill_rect(&g_win, 0, TB_H, WIN_W, 1, BORDER);

    /* Row 1: Tools */
    for (int i = 0; i < TOOL_COUNT; i++) {
        int active = ((int)g_tool == i);
        draw_button(&g_tool_btns[i],
                    active ? ACTIVE : BTN_BG,
                    WHITE,
                    active ? ACCENT : BORDER);
    }

    gfx_fill_rect(&g_win, 502, TB_ROW1_Y + 2, 1, BTN_H - 4, BORDER);
    gfx_draw_text(&g_win, 512, TB_ROW1_Y + 5, "Sz:", MUTED, TOOLBAR);

    for (int i = 0; i < SIZE_COUNT; i++) {
        int active = (g_brush_size == g_sizes[i]);
        draw_button(&g_size_btns[i],
                    active ? ACTIVE : BTN_BG,
                    WHITE,
                    active ? ACCENT : BORDER);
    }

    /* Row 2: Actions */
    draw_button(&g_btn_open, BTN_BG, FG, BORDER);
    draw_button(&g_btn_save, ACTIVE, WHITE, ACCENT);
    gfx_fill_rect(&g_win, 158, TB_ROW2_Y + 2, 1, BTN_H - 4, BORDER);
    draw_button(&g_btn_undo, BTN_BG, (g_undo_count > 0) ? FG : MUTED, BORDER);
    draw_button(&g_btn_clear, BTN_BG, FG, BORDER);
    gfx_fill_rect(&g_win, 316, TB_ROW2_Y + 2, 1, BTN_H - 4, BORDER);

    draw_row2_info();

    if (present) {
        struct win_rect dmg = { 0, 0, WIN_W, TB_H + 1 };
        (void)win_present(g_win.id, &dmg);
    }
}

static void draw_palette_bar(int present) {
    gfx_fill_rect(&g_win, 0, PAL_Y, WIN_W, PAL_H, TOOLBAR);
    gfx_fill_rect(&g_win, 0, PAL_Y, WIN_W, 1, BORDER);

    /* Active color preview swatch */
    gfx_fill_rect(&g_win, 12, 447, 36, 32, g_color & 0x00FFFFFFu);
    gfx_draw_border(&g_win, 11, 446, 38, 34, WHITE);
    gfx_draw_border(&g_win, 12, 447, 36, 32, BORDER);

    /* 16-color flat palette (2x8) */
    for (int i = 0; i < PAL_SW_COUNT; i++) {
        int col = i % PAL_SW_COLS;
        int row = i / PAL_SW_COLS;
        int32_t sx = PAL_SW_X0 + col * (PAL_SW_W + PAL_SW_GX);
        int32_t sy = PAL_SW_Y0 + row * (PAL_SW_H + PAL_SW_GY);
        gfx_fill_rect(&g_win, sx, sy, PAL_SW_W, PAL_SW_H, g_palette[i]);
        if ((g_color & 0x00FFFFFFu) == g_palette[i]) {
            gfx_draw_border(&g_win, sx - 1, sy - 1, PAL_SW_W + 2, PAL_SW_H + 2, ACCENT);
        } else {
            gfx_draw_border(&g_win, sx, sy, PAL_SW_W, PAL_SW_H, BORDER);
        }
    }

    gfx_fill_rect(&g_win, 290, PAL_Y + 8, 1, PAL_H - 16, BORDER);

    /* Hex readout */
    char hex[16];
    snprintf(hex, sizeof(hex), "#%06X", (unsigned)(g_color & 0x00FFFFFFu));
    gfx_draw_text(&g_win, 302, 455, hex, FG, TOOLBAR);

    /* Custom R / G / B -/+ mixer controls */
    const char *labels[3] = { "R", "G", "B" };
    const uint32_t lcols[3] = { 0x00F87171u, 0x004ADE80u, 0x0060A5FAu };
    int vals[3] = {
        (int)((g_color >> 16) & 0xFFu),
        (int)((g_color >> 8) & 0xFFu),
        (int)(g_color & 0xFFu)
    };

    for (int c = 0; c < 3; c++) {
        int32_t bx = RGB_BASE_X + c * RGB_STRIDE;
        gfx_draw_text(&g_win, bx, 455, labels[c], lcols[c], TOOLBAR);

        struct btn_def bminus = { bx + 12, RGB_BTN_Y, RGB_BTN_W, RGB_BTN_H, "-" };
        struct btn_def bplus  = { bx + 72, RGB_BTN_Y, RGB_BTN_W, RGB_BTN_H, "+" };
        draw_button(&bminus, BTN_BG, FG, BORDER);
        draw_button(&bplus, BTN_BG, FG, BORDER);

        char vbuf[8];
        snprintf(vbuf, sizeof(vbuf), "%3d", vals[c]);
        gfx_draw_text(&g_win, bx + 40, 455, vbuf, FG, TOOLBAR);

        /* Subtle intensity indicator bar under value */
        gfx_fill_rect(&g_win, bx + 40, 472, 24, 3, PROMPT_BG);
        int fill_w = (vals[c] * 24) / 255;
        if (fill_w > 0) {
            uint32_t bar_col = (c == 0) ? ((uint32_t)vals[c] << 16)
                             : (c == 1) ? ((uint32_t)vals[c] << 8)
                                        : (uint32_t)vals[c];
            gfx_fill_rect(&g_win, bx + 40, 472, fill_w, 3, bar_col);
        }
    }

    if (present) {
        struct win_rect dmg = { 0, PAL_Y, WIN_W, PAL_H };
        (void)win_present(g_win.id, &dmg);
    }
}

static void draw_status_bar(int present) {
    gfx_fill_rect(&g_win, 0, STATUS_Y, WIN_W, STATUS_H, STATUS_BG);
    gfx_fill_rect(&g_win, 0, STATUS_Y, WIN_W, 1, BORDER);

    if (g_mode == MODE_DRAW) {
        draw_clipped_text(12, STATUS_Y + 9, g_status, 86, g_status_col, STATUS_BG);
    } else {
        const char *prompt_lbl = (g_mode == MODE_OPEN_PROMPT) ? "Open path:" : "Save BMP:";
        gfx_draw_text(&g_win, 12, STATUS_Y + 9, prompt_lbl, ACCENT, STATUS_BG);

        gfx_fill_rect(&g_win, PROMPT_X, PROMPT_Y, PROMPT_W, PROMPT_H, PROMPT_BG);
        gfx_draw_border(&g_win, PROMPT_X, PROMPT_Y, PROMPT_W, PROMPT_H,
                        g_focused ? ACCENT : BORDER);

        char vis[PROMPT_VIS + 2];
        int avail = g_plen - g_pscroll;
        if (avail < 0) avail = 0;
        if (avail > PROMPT_VIS) avail = PROMPT_VIS;
        if (avail > 0) {
            memcpy(vis, g_pbuf + g_pscroll, (size_t)avail);
        }
        vis[avail] = '\0';
        gfx_draw_text(&g_win, PROMPT_TX, PROMPT_Y + 4, vis, WHITE, PROMPT_BG);

        if (g_cursor_vis && g_focused) {
            int cx_idx = g_pcursor - g_pscroll;
            if (cx_idx >= 0 && cx_idx <= PROMPT_VIS) {
                int32_t cx = PROMPT_TX + cx_idx * FONT_WIDTH;
                if (cx < PROMPT_X + PROMPT_W - 2) {
                    gfx_fill_rect(&g_win, cx, PROMPT_Y + 4, 2, FONT_HEIGHT, ACCENT);
                }
            }
        }

        struct btn_def b_ok = { PROMPT_OK_X, PROMPT_Y, PROMPT_OK_W, PROMPT_H, "OK" };
        struct btn_def b_cx = { PROMPT_CX_X, PROMPT_Y, PROMPT_CX_W, PROMPT_H, "Esc" };
        draw_button(&b_ok, ACTIVE, WHITE, ACCENT);
        draw_button(&b_cx, BTN_BG, FG, BORDER);
    }

    if (present) {
        struct win_rect dmg = { 0, STATUS_Y, WIN_W, STATUS_H };
        (void)win_present(g_win.id, &dmg);
    }
}

static void render_full(void) {
    gfx_fill_rect(&g_win, 0, 0, WIN_W, WIN_H, BG);
    draw_toolbar(0);
    gfx_draw_border(&g_win, CANVAS_X - 1, CANVAS_Y - 1, CANVAS_W + 2, CANVAS_H + 2, BORDER);
    blit_canvas_rect(0, 0, CANVAS_W - 1, CANVAS_H - 1, 0);
    draw_palette_bar(0);
    draw_status_bar(0);
    (void)win_present(g_win.id, NULL);
}

/* ---------------- Raster drawing primitives ---------------- */

static void set_px_buf(int x, int y, uint32_t color) {
    if (x < 0 || x >= CANVAS_W || y < 0 || y >= CANVAS_H) return;
    g_canvas[(size_t)y * CANVAS_W + (size_t)x] = color & 0x00FFFFFFu;
}

static void expand_bbox(int x, int y, int r, int *minx, int *miny, int *maxx, int *maxy) {
    if (x - r < *minx) *minx = x - r;
    if (y - r < *miny) *miny = y - r;
    if (x + r > *maxx) *maxx = x + r;
    if (y + r > *maxy) *maxy = y + r;
}

static void draw_brush_dab(int cx, int cy, int size, uint32_t color,
                           int *minx, int *miny, int *maxx, int *maxy) {
    if (size <= 1) {
        set_px_buf(cx, cy, color);
        expand_bbox(cx, cy, 0, minx, miny, maxx, maxy);
        return;
    }
    int r = size / 2;
    int r2 = (size == 3) ? 2 : (r * r);
    for (int dy = -r; dy <= r; dy++) {
        int y = cy + dy;
        if (y < 0 || y >= CANVAS_H) continue;
        for (int dx = -r; dx <= r; dx++) {
            if (dx * dx + dy * dy <= r2) {
                int x = cx + dx;
                if (x >= 0 && x < CANVAS_W) {
                    g_canvas[(size_t)y * CANVAS_W + (size_t)x] = color & 0x00FFFFFFu;
                }
            }
        }
    }
    expand_bbox(cx, cy, r, minx, miny, maxx, maxy);
}

static void draw_line_buf(int x0, int y0, int x1, int y1, int size, uint32_t color,
                          int *minx, int *miny, int *maxx, int *maxy) {
    int dx = abs(x1 - x0);
    int dy = -abs(y1 - y0);
    int sx = (x0 < x1) ? 1 : -1;
    int sy = (y0 < y1) ? 1 : -1;
    int err = dx + dy;

    for (;;) {
        draw_brush_dab(x0, y0, size, color, minx, miny, maxx, maxy);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y0 += sy;
        }
    }
}

static void draw_rect_outline_buf(int x0, int y0, int x1, int y1, int size, uint32_t color,
                                  int *minx, int *miny, int *maxx, int *maxy) {
    int lx = min_i(x0, x1);
    int rx = max_i(x0, x1);
    int ty = min_i(y0, y1);
    int by = max_i(y0, y1);
    draw_line_buf(lx, ty, rx, ty, size, color, minx, miny, maxx, maxy);
    draw_line_buf(lx, by, rx, by, size, color, minx, miny, maxx, maxy);
    draw_line_buf(lx, ty, lx, by, size, color, minx, miny, maxx, maxy);
    draw_line_buf(rx, ty, rx, by, size, color, minx, miny, maxx, maxy);
}

static void draw_rect_filled_buf(int x0, int y0, int x1, int y1, uint32_t color,
                                 int *minx, int *miny, int *maxx, int *maxy) {
    int lx = clamp_i(min_i(x0, x1), 0, CANVAS_W - 1);
    int rx = clamp_i(max_i(x0, x1), 0, CANVAS_W - 1);
    int ty = clamp_i(min_i(y0, y1), 0, CANVAS_H - 1);
    int by = clamp_i(max_i(y0, y1), 0, CANVAS_H - 1);
    uint32_t col = color & 0x00FFFFFFu;

    for (int y = ty; y <= by; y++) {
        uint32_t *row = g_canvas + (size_t)y * CANVAS_W;
        for (int x = lx; x <= rx; x++) {
            row[x] = col;
        }
    }
    expand_bbox(lx, ty, 0, minx, miny, maxx, maxy);
    expand_bbox(rx, by, 0, minx, miny, maxx, maxy);
}

static void draw_circle_outline_buf(int cx, int cy, int ex, int ey, int size, uint32_t color,
                                    int *minx, int *miny, int *maxx, int *maxy) {
    int64_t dx = (int64_t)ex - (int64_t)cx;
    int64_t dy = (int64_t)ey - (int64_t)cy;
    int r = (int)isqrt_u64((uint64_t)(dx * dx + dy * dy));
    if (r == 0) {
        draw_brush_dab(cx, cy, size, color, minx, miny, maxx, maxy);
        return;
    }

    int x = r;
    int y = 0;
    int err = 1 - r;
    while (x >= y) {
        draw_brush_dab(cx + x, cy + y, size, color, minx, miny, maxx, maxy);
        draw_brush_dab(cx + y, cy + x, size, color, minx, miny, maxx, maxy);
        draw_brush_dab(cx - y, cy + x, size, color, minx, miny, maxx, maxy);
        draw_brush_dab(cx - x, cy + y, size, color, minx, miny, maxx, maxy);
        draw_brush_dab(cx - x, cy - y, size, color, minx, miny, maxx, maxy);
        draw_brush_dab(cx - y, cy - x, size, color, minx, miny, maxx, maxy);
        draw_brush_dab(cx + y, cy - x, size, color, minx, miny, maxx, maxy);
        draw_brush_dab(cx + x, cy - y, size, color, minx, miny, maxx, maxy);
        y++;
        if (err < 0) {
            err += 2 * y + 1;
        } else {
            x--;
            err += 2 * (y - x) + 1;
        }
    }
}

static void draw_active_shape(int x0, int y0, int x1, int y1,
                              int *minx, int *miny, int *maxx, int *maxy) {
    switch (g_tool) {
    case TOOL_LINE:
        draw_line_buf(x0, y0, x1, y1, g_brush_size, g_color, minx, miny, maxx, maxy);
        break;
    case TOOL_RECT:
        draw_rect_outline_buf(x0, y0, x1, y1, g_brush_size, g_color, minx, miny, maxx, maxy);
        break;
    case TOOL_FRECT:
        draw_rect_filled_buf(x0, y0, x1, y1, g_color, minx, miny, maxx, maxy);
        break;
    case TOOL_CIRCLE:
        draw_circle_outline_buf(x0, y0, x1, y1, g_brush_size, g_color, minx, miny, maxx, maxy);
        break;
    default:
        break;
    }
}

static void restore_preview_rect(int x0, int y0, int x1, int y1) {
    if (g_preview == NULL || g_canvas == NULL) return;
    x0 = clamp_i(x0, 0, CANVAS_W - 1);
    y0 = clamp_i(y0, 0, CANVAS_H - 1);
    x1 = clamp_i(x1, 0, CANVAS_W - 1);
    y1 = clamp_i(y1, 0, CANVAS_H - 1);
    if (x0 > x1 || y0 > y1) return;

    size_t row_bytes = (size_t)(x1 - x0 + 1) * sizeof(uint32_t);
    for (int y = y0; y <= y1; y++) {
        size_t off = (size_t)y * CANVAS_W + (size_t)x0;
        memcpy(g_canvas + off, g_preview + off, row_bytes);
    }
}

/* Iterative heap BFS flood fill — NO recursion */
static void flood_fill(int sx, int sy, uint32_t new_color) {
    if (sx < 0 || sx >= CANVAS_W || sy < 0 || sy >= CANVAS_H) return;
    uint32_t target = g_canvas[(size_t)sy * CANVAS_W + (size_t)sx] & 0x00FFFFFFu;
    uint32_t fill_col = new_color & 0x00FFFFFFu;
    if (target == fill_col) return;

    uint32_t *queue = (uint32_t *)malloc(CANVAS_PX * sizeof(uint32_t));
    if (queue == NULL) {
        set_status("Out of memory for flood fill", ERR_COL);
        draw_status_bar(1);
        return;
    }

    (void)push_undo();

    size_t head = 0;
    size_t tail = 0;
    g_canvas[(size_t)sy * CANVAS_W + (size_t)sx] = fill_col;
    queue[tail++] = (uint32_t)(sy * CANVAS_W + sx);

    int minx = sx, maxx = sx, miny = sy, maxy = sy;

    while (head < tail) {
        uint32_t idx = queue[head++];
        int x = (int)(idx % (uint32_t)CANVAS_W);
        int y = (int)(idx / (uint32_t)CANVAS_W);

        if (x < minx) minx = x;
        if (x > maxx) maxx = x;
        if (y < miny) miny = y;
        if (y > maxy) maxy = y;

        if (x > 0) {
            uint32_t nidx = idx - 1u;
            if ((g_canvas[nidx] & 0x00FFFFFFu) == target) {
                g_canvas[nidx] = fill_col;
                queue[tail++] = nidx;
            }
        }
        if (x + 1 < CANVAS_W) {
            uint32_t nidx = idx + 1u;
            if ((g_canvas[nidx] & 0x00FFFFFFu) == target) {
                g_canvas[nidx] = fill_col;
                queue[tail++] = nidx;
            }
        }
        if (y > 0) {
            uint32_t nidx = idx - (uint32_t)CANVAS_W;
            if ((g_canvas[nidx] & 0x00FFFFFFu) == target) {
                g_canvas[nidx] = fill_col;
                queue[tail++] = nidx;
            }
        }
        if (y + 1 < CANVAS_H) {
            uint32_t nidx = idx + (uint32_t)CANVAS_W;
            if ((g_canvas[nidx] & 0x00FFFFFFu) == target) {
                g_canvas[nidx] = fill_col;
                queue[tail++] = nidx;
            }
        }
    }

    free(queue);
    g_modified = 1;
    blit_canvas_rect(minx, miny, maxx, maxy, 1);
    draw_toolbar(1);
}

static void clear_canvas(uint32_t color) {
    uint32_t col = color & 0x00FFFFFFu;
    for (size_t i = 0; i < CANVAS_PX; i++) {
        g_canvas[i] = col;
    }
}

/* ---------------- File I/O (stb_image streaming + 24-bit BMP save) ---------------- */

static int64_t write_all(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0;
    while (sent < len) {
        size_t chunk = len - sent;
        if (chunk > IO_CHUNK_MAX) chunk = IO_CHUNK_MAX;
        int64_t w = write(fd, p + sent, chunk);
        if (w <= 0) return -1;
        sent += (size_t)w;
    }
    return (int64_t)sent;
}

static int reader_refill(struct vfs_reader *r) {
    if (r->eof) return 0;
    int64_t n = read(r->fd, r->buf, sizeof(r->buf));
    if (n <= 0) {
        r->pos = 0;
        r->len = 0;
        r->eof = 1;
        return 0;
    }
    r->pos = 0;
    r->len = (int)n;
    return r->len;
}

static int cb_read(void *user, char *data, int size) {
    struct vfs_reader *r = (struct vfs_reader *)user;
    if (size <= 0) return 0;
    int total = 0;

    while (total < size) {
        int avail = r->len - r->pos;
        if (avail > 0) {
            int take = size - total;
            if (take > avail) take = avail;
            memcpy(data + total, r->buf + r->pos, (size_t)take);
            r->pos += take;
            total += take;
            continue;
        }
        int rem = size - total;
        if (rem >= 16384) {
            int chunk = rem;
            if ((uint32_t)chunk > IO_CHUNK_MAX) chunk = (int)IO_CHUNK_MAX;
            int64_t n = read(r->fd, data + total, (size_t)chunk);
            if (n <= 0) {
                r->eof = 1;
                break;
            }
            total += (int)n;
        } else {
            if (reader_refill(r) <= 0) break;
        }
    }
    return total;
}

static void cb_skip(void *user, int n) {
    struct vfs_reader *r = (struct vfs_reader *)user;
    int new_pos = r->pos + n;
    if (new_pos >= 0 && new_pos <= r->len) {
        r->pos = new_pos;
        return;
    }
    int64_t delta = (int64_t)n - (int64_t)(r->len - r->pos);
    (void)lseek(r->fd, delta, VFS_SEEK_CUR);
    r->pos = 0;
    r->len = 0;
    r->eof = 0;
}

static int cb_eof(void *user) {
    struct vfs_reader *r = (struct vfs_reader *)user;
    if (r->pos < r->len) return 0;
    if (r->eof) return 1;
    if (reader_refill(r) > 0) return 0;
    return 1;
}

static const stbi_io_callbacks g_io_cbs = {
    .read = cb_read,
    .skip = cb_skip,
    .eof  = cb_eof
};

static void fit_center_rgb_to_canvas(const uint8_t *rgb, uint32_t iw, uint32_t ih) {
    clear_canvas(WHITE);

    uint32_t dw = iw;
    uint32_t dh = ih;
    if (iw > CANVAS_W || ih > CANVAS_H) {
        if ((uint64_t)iw * CANVAS_H > (uint64_t)ih * CANVAS_W) {
            dw = CANVAS_W;
            dh = (uint32_t)(((uint64_t)ih * CANVAS_W + iw / 2u) / iw);
            if (dh < 1u) dh = 1u;
        } else {
            dh = CANVAS_H;
            dw = (uint32_t)(((uint64_t)iw * CANVAS_H + ih / 2u) / ih);
            if (dw < 1u) dw = 1u;
        }
    }

    uint32_t ox = (CANVAS_W - dw) / 2u;
    uint32_t oy = (CANVAS_H - dh) / 2u;

    if (dw == iw && dh == ih) {
        for (uint32_t y = 0; y < dh; y++) {
            const uint8_t *src = rgb + (size_t)y * iw * 3u;
            uint32_t *dst = g_canvas + (size_t)(oy + y) * CANVAS_W + ox;
            for (uint32_t x = 0; x < dw; x++) {
                uint32_t r = src[0];
                uint32_t g = src[1];
                uint32_t b = src[2];
                dst[x] = (r << 16) | (g << 8) | b;
                src += 3;
            }
        }
        return;
    }

    /* 2D box-filter downscale for crisp images */
    uint32_t *sx_edges = (uint32_t *)malloc((size_t)(dw + 1u) * sizeof(uint32_t));
    uint32_t *sy_edges = (uint32_t *)malloc((size_t)(dh + 1u) * sizeof(uint32_t));
    if (sx_edges != NULL && sy_edges != NULL) {
        for (uint32_t x = 0; x <= dw; x++) {
            sx_edges[x] = (uint32_t)(((uint64_t)x * iw) / dw);
        }
        for (uint32_t y = 0; y <= dh; y++) {
            sy_edges[y] = (uint32_t)(((uint64_t)y * ih) / dh);
        }
        for (uint32_t dy = 0; dy < dh; dy++) {
            uint32_t sy0 = sy_edges[dy];
            uint32_t sy1 = sy_edges[dy + 1u];
            if (sy1 <= sy0) sy1 = sy0 + 1u;
            if (sy1 > ih) sy1 = ih;
            uint32_t *dst = g_canvas + (size_t)(oy + dy) * CANVAS_W + ox;

            for (uint32_t dx = 0; dx < dw; dx++) {
                uint32_t sx0 = sx_edges[dx];
                uint32_t sx1 = sx_edges[dx + 1u];
                if (sx1 <= sx0) sx1 = sx0 + 1u;
                if (sx1 > iw) sx1 = iw;

                uint32_t sr = 0, sg = 0, sb = 0, cnt = 0;
                for (uint32_t sy = sy0; sy < sy1; sy++) {
                    const uint8_t *p = rgb + ((size_t)sy * iw + sx0) * 3u;
                    for (uint32_t sx = sx0; sx < sx1; sx++) {
                        sr += p[0];
                        sg += p[1];
                        sb += p[2];
                        p += 3;
                    }
                    cnt += (sx1 - sx0);
                }
                dst[dx] = ((sr / cnt) << 16) | ((sg / cnt) << 8) | (sb / cnt);
            }
        }
        free(sx_edges);
        free(sy_edges);
        return;
    }
    if (sx_edges != NULL) free(sx_edges);
    if (sy_edges != NULL) free(sy_edges);

    /* Nearest-neighbor fallback if edge table allocation failed */
    for (uint32_t dy = 0; dy < dh; dy++) {
        uint32_t sy = (uint32_t)(((uint64_t)dy * ih) / dh);
        uint32_t *dst = g_canvas + (size_t)(oy + dy) * CANVAS_W + ox;
        for (uint32_t dx = 0; dx < dw; dx++) {
            uint32_t sx = (uint32_t)(((uint64_t)dx * iw) / dw);
            const uint8_t *p = rgb + ((size_t)sy * iw + sx) * 3u;
            dst[dx] = ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[2];
        }
    }
}

static int load_image_file(const char *path, int push_history) {
    struct vfs_stat st;
    if (stat(path, &st) != 0 || st.type != VFS_TYPE_FILE) {
        set_status("Error: file not found", ERR_COL);
        return -1;
    }
    if (st.size == 0) {
        set_status("Error: empty file", ERR_COL);
        return -1;
    }
    if (st.size > MAX_IMG_FILE_SIZE) {
        set_status("Error: file too large (>64 MiB)", ERR_COL);
        return -1;
    }

    int fd = (int)open(path, VFS_O_RDONLY);
    if (fd < 0) {
        set_status("Error: cannot open file", ERR_COL);
        return -1;
    }

    struct vfs_reader *rd = (struct vfs_reader *)malloc(sizeof(struct vfs_reader));
    if (rd == NULL) {
        (void)close(fd);
        set_status("Error: out of memory", ERR_COL);
        return -1;
    }
    rd->fd = fd;
    rd->pos = 0;
    rd->len = 0;
    rd->eof = 0;

    int iw = 0, ih = 0, icomp = 0;
    if (!stbi_info_from_callbacks(&g_io_cbs, rd, &iw, &ih, &icomp)) {
        free(rd);
        (void)close(fd);
        set_status("Error: unsupported or corrupt image", ERR_COL);
        return -1;
    }

    if (iw <= 0 || ih <= 0 || iw > MAX_IMG_DIM || ih > MAX_IMG_DIM ||
        (uint64_t)iw * (uint64_t)ih > MAX_IMG_PIXELS) {
        free(rd);
        (void)close(fd);
        set_status("Error: image too large (max 8192px / 32MP)", ERR_COL);
        return -1;
    }

    if (lseek(fd, 0, VFS_SEEK_SET) < 0) {
        free(rd);
        (void)close(fd);
        set_status("Error: seek failed", ERR_COL);
        return -1;
    }
    rd->pos = 0;
    rd->len = 0;
    rd->eof = 0;

    unsigned char *rgb = stbi_load_from_callbacks(&g_io_cbs, rd, &iw, &ih, &icomp, 3);
    free(rd);
    (void)close(fd);
    if (rgb == NULL) {
        set_status("Error: failed to decode image", ERR_COL);
        return -1;
    }

    if (push_history) {
        (void)push_undo();
    }
    fit_center_rgb_to_canvas(rgb, (uint32_t)iw, (uint32_t)ih);
    stbi_image_free(rgb);

    strncpy(g_cur_path, path, sizeof(g_cur_path) - 1);
    g_cur_path[sizeof(g_cur_path) - 1] = '\0';
    g_modified = 0;

    char msg[96];
    snprintf(msg, sizeof(msg), "Opened %s (%dx%d)", path, iw, ih);
    set_status(msg, OK_COL);
    return 0;
}

static void put_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static int save_bmp_file(const char *path) {
    if (path[0] == '\0') {
        set_status("Error: empty path", ERR_COL);
        return -1;
    }
    if (g_has_disk && strncmp(path, "/disk/Pictures/", 15) == 0) {
        (void)mkdir("/disk/Pictures");
    }

    int fd = (int)open(path, VFS_O_WRONLY | VFS_O_CREAT | VFS_O_TRUNC);
    if (fd < 0) {
        set_status("Error: cannot open file for writing", ERR_COL);
        return -1;
    }

    uint32_t row_stride = ((CANVAS_W * 3u + 3u) & ~3u);
    uint32_t img_size = row_stride * (uint32_t)CANVAS_H;
    uint32_t file_size = 54u + img_size;

    uint8_t hdr[54];
    memset(hdr, 0, sizeof(hdr));
    /* BITMAPFILEHEADER (14 bytes) */
    hdr[0] = 'B';
    hdr[1] = 'M';
    put_le32(hdr + 2, file_size);
    put_le32(hdr + 10, 54u);
    /* BITMAPINFOHEADER (40 bytes) */
    put_le32(hdr + 14, 40u);
    put_le32(hdr + 18, (uint32_t)CANVAS_W);
    put_le32(hdr + 22, (uint32_t)CANVAS_H);
    put_le16(hdr + 26, 1u);
    put_le16(hdr + 28, 24u);
    put_le32(hdr + 30, 0u); /* BI_RGB uncompressed */
    put_le32(hdr + 34, img_size);
    put_le32(hdr + 38, 2835u);
    put_le32(hdr + 42, 2835u);

    size_t chunk_cap = 65536u;
    uint8_t *chunk = (uint8_t *)malloc(chunk_cap);
    if (chunk == NULL) {
        chunk_cap = 4096u;
        chunk = (uint8_t *)malloc(chunk_cap);
    }
    if (chunk == NULL) {
        (void)close(fd);
        set_status("Error: out of memory saving BMP", ERR_COL);
        return -1;
    }

    size_t chunk_used = 0u;
    memcpy(chunk, hdr, sizeof(hdr));
    chunk_used = sizeof(hdr);

    int rc = 0;
    uint32_t pad_bytes = row_stride - CANVAS_W * 3u;
    /* Bottom-up BGR rows packed into 64 KiB sector-aligned chunks */
    for (int y = CANVAS_H - 1; y >= 0; y--) {
        if (chunk_used + row_stride > chunk_cap) {
            if (write_all(fd, chunk, chunk_used) != (int64_t)chunk_used) {
                rc = -1;
                break;
            }
            chunk_used = 0u;
        }
        const uint32_t *src = g_canvas + (size_t)y * CANVAS_W;
        uint8_t *dst = chunk + chunk_used;
        for (int x = 0; x < CANVAS_W; x++) {
            uint32_t px = src[x];
            dst[0] = (uint8_t)(px & 0xFFu);         /* B */
            dst[1] = (uint8_t)((px >> 8) & 0xFFu);  /* G */
            dst[2] = (uint8_t)((px >> 16) & 0xFFu); /* R */
            dst += 3;
        }
        for (uint32_t p = 0; p < pad_bytes; p++) {
            dst[p] = 0u;
        }
        chunk_used += row_stride;
    }
    if (rc == 0 && chunk_used > 0u) {
        if (write_all(fd, chunk, chunk_used) != (int64_t)chunk_used) {
            rc = -1;
        }
    }

    free(chunk);
    (void)close(fd);

    if (rc != 0) {
        set_status("Error: write failed", ERR_COL);
        return -1;
    }

    strncpy(g_cur_path, path, sizeof(g_cur_path) - 1);
    g_cur_path[sizeof(g_cur_path) - 1] = '\0';
    g_modified = 0;

    char msg[96];
    snprintf(msg, sizeof(msg), "Saved %s", path);
    set_status(msg, OK_COL);
    return 0;
}

/* ---------------- Actions & prompt ---------------- */

static void start_prompt(enum ui_mode mode, const char *initial) {
    g_mode = mode;
    if (initial != NULL && initial[0] != '\0') {
        strncpy(g_pbuf, initial, sizeof(g_pbuf) - 1);
        g_pbuf[sizeof(g_pbuf) - 1] = '\0';
    } else {
        g_pbuf[0] = '\0';
    }
    g_plen = (int)strlen(g_pbuf);
    g_pcursor = g_plen;
    g_pscroll = 0;
    ensure_prompt_visible();
    blink_reset();
    draw_status_bar(1);
}

static void submit_prompt(void) {
    enum ui_mode m = g_mode;
    g_mode = MODE_DRAW;
    if (g_plen == 0) {
        set_status("Cancelled (empty path)", MUTED);
        draw_status_bar(1);
        return;
    }
    if (m == MODE_OPEN_PROMPT) {
        set_status("Loading image...", FG);
        draw_status_bar(1);
        if (load_image_file(g_pbuf, 1) == 0) {
            blit_canvas_rect(0, 0, CANVAS_W - 1, CANVAS_H - 1, 1);
            draw_toolbar(1);
        }
        draw_status_bar(1);
    } else if (m == MODE_SAVE_PROMPT) {
        set_status("Saving BMP...", FG);
        draw_status_bar(1);
        if (save_bmp_file(g_pbuf) == 0) {
            draw_toolbar(1);
        }
        draw_status_bar(1);
    }
}

static void do_undo(void) {
    if (g_dragging) {
        restore_preview_rect(g_prev_x0, g_prev_y0, g_prev_x1, g_prev_y1);
        g_dragging = 0;
    }
    g_drawing = 0;

    if (g_undo_count <= 0) {
        set_status("Nothing to undo", MUTED);
        draw_status_bar(1);
        return;
    }
    g_undo_count--;
    memcpy(g_canvas, g_undo[g_undo_count], CANVAS_BYTES);
    blit_canvas_rect(0, 0, CANVAS_W - 1, CANVAS_H - 1, 1);
    draw_toolbar(1);
    set_status("Undone", FG);
    draw_status_bar(1);
}

static void do_clear(void) {
    (void)push_undo();
    clear_canvas(WHITE);
    g_modified = 1;
    blit_canvas_rect(0, 0, CANVAS_W - 1, CANVAS_H - 1, 1);
    draw_toolbar(1);
    set_status("Canvas cleared", FG);
    draw_status_bar(1);
}

static void cancel_active_stroke(void) {
    if (g_dragging) {
        restore_preview_rect(g_prev_x0, g_prev_y0, g_prev_x1, g_prev_y1);
        blit_canvas_rect(g_prev_x0, g_prev_y0, g_prev_x1, g_prev_y1, 1);
        if (g_drag_undo_pushed) {
            discard_top_undo();
            g_drag_undo_pushed = 0;
        }
        g_dragging = 0;
        draw_toolbar(1);
    }
    g_drawing = 0;
}

static void adjust_rgb(int channel, int delta) {
    int shift = (channel == 0) ? 16 : (channel == 1) ? 8 : 0;
    int v = (int)((g_color >> shift) & 0xFFu);
    v = clamp_i(v + delta, 0, 255);
    g_color = (g_color & ~(0xFFu << shift)) | ((uint32_t)v << shift);
    draw_palette_bar(1);
}

/* ---------------- Event handlers ---------------- */

static void handle_canvas_mouse_down(int cx, int cy) {
    if (g_tool == TOOL_PICKER) {
        g_color = g_canvas[(size_t)cy * CANVAS_W + (size_t)cx] & 0x00FFFFFFu;
        char msg[48];
        snprintf(msg, sizeof(msg), "Picked #%06X", (unsigned)g_color);
        set_status(msg, FG);
        draw_palette_bar(1);
        draw_status_bar(1);
        return;
    }

    if (g_tool == TOOL_FILL) {
        flood_fill(cx, cy, g_color);
        return;
    }

    if (g_tool == TOOL_PENCIL || g_tool == TOOL_ERASER) {
        (void)push_undo();
        g_drawing = 1;
        g_last_x = cx;
        g_last_y = cy;
        g_modified = 1;

        uint32_t col = (g_tool == TOOL_ERASER) ? WHITE : g_color;
        int minx = cx, miny = cy, maxx = cx, maxy = cy;
        draw_brush_dab(cx, cy, g_brush_size, col, &minx, &miny, &maxx, &maxy);
        blit_canvas_rect(minx, miny, maxx, maxy, 1);
        draw_toolbar(1);
        return;
    }

    /* Shape tools with live preview */
    if (ensure_preview_buf() != 0) {
        draw_status_bar(1);
        return;
    }
    g_drag_undo_pushed = (push_undo() == 0);
    memcpy(g_preview, g_canvas, CANVAS_BYTES);
    g_dragging = 1;
    g_drag_sx = cx;
    g_drag_sy = cy;

    int minx = cx, miny = cy, maxx = cx, maxy = cy;
    draw_active_shape(cx, cy, cx, cy, &minx, &miny, &maxx, &maxy);
    g_prev_x0 = clamp_i(minx, 0, CANVAS_W - 1);
    g_prev_y0 = clamp_i(miny, 0, CANVAS_H - 1);
    g_prev_x1 = clamp_i(maxx, 0, CANVAS_W - 1);
    g_prev_y1 = clamp_i(maxy, 0, CANVAS_H - 1);
    blit_canvas_rect(g_prev_x0, g_prev_y0, g_prev_x1, g_prev_y1, 1);
}

static void handle_mouse_move(int32_t mx, int32_t my) {
    int in_canvas = pt_in(mx, my, CANVAS_X, CANVAS_Y, CANVAS_W, CANVAS_H);
    int cx = clamp_i(mx - CANVAS_X, 0, CANVAS_W - 1);
    int cy = clamp_i(my - CANVAS_Y, 0, CANVAS_H - 1);

    int prev_valid = g_mouse_valid;
    int prev_cx = g_mouse_cx;
    int prev_cy = g_mouse_cy;
    g_mouse_valid = in_canvas;
    g_mouse_cx = cx;
    g_mouse_cy = cy;

    if (g_drawing) {
        uint32_t col = (g_tool == TOOL_ERASER) ? WHITE : g_color;
        int minx = min_i(g_last_x, cx);
        int miny = min_i(g_last_y, cy);
        int maxx = max_i(g_last_x, cx);
        int maxy = max_i(g_last_y, cy);
        draw_line_buf(g_last_x, g_last_y, cx, cy, g_brush_size, col,
                      &minx, &miny, &maxx, &maxy);
        g_last_x = cx;
        g_last_y = cy;
        blit_canvas_rect(minx, miny, maxx, maxy, 1);
    } else if (g_dragging) {
        int ox0 = g_prev_x0, oy0 = g_prev_y0, ox1 = g_prev_x1, oy1 = g_prev_y1;
        restore_preview_rect(ox0, oy0, ox1, oy1);

        int nminx = min_i(g_drag_sx, cx);
        int nminy = min_i(g_drag_sy, cy);
        int nmaxx = max_i(g_drag_sx, cx);
        int nmaxy = max_i(g_drag_sy, cy);
        draw_active_shape(g_drag_sx, g_drag_sy, cx, cy,
                          &nminx, &nminy, &nmaxx, &nmaxy);

        int cminx = clamp_i(nminx, 0, CANVAS_W - 1);
        int cminy = clamp_i(nminy, 0, CANVAS_H - 1);
        int cmaxx = clamp_i(nmaxx, 0, CANVAS_W - 1);
        int cmaxy = clamp_i(nmaxy, 0, CANVAS_H - 1);

        blit_canvas_rect(min_i(ox0, cminx), min_i(oy0, cminy),
                         max_i(ox1, cmaxx), max_i(oy1, cmaxy), 1);
        g_prev_x0 = cminx;
        g_prev_y0 = cminy;
        g_prev_x1 = cmaxx;
        g_prev_y1 = cmaxy;
    }

    if (prev_valid != g_mouse_valid ||
        (g_mouse_valid && (prev_cx != g_mouse_cx || prev_cy != g_mouse_cy))) {
        draw_row2_info();
        struct win_rect dmg = { 326, TB_ROW2_Y, WIN_W - 338, BTN_H };
        (void)win_present(g_win.id, &dmg);
    }
}

static void handle_mouse_down(int32_t mx, int32_t my) {
    /* Prompt bar interactions */
    if (g_mode != MODE_DRAW) {
        if (pt_in(mx, my, PROMPT_X, PROMPT_Y, PROMPT_W, PROMPT_H)) {
            int col = (mx - PROMPT_TX + FONT_WIDTH / 2) / FONT_WIDTH;
            if (col < 0) col = 0;
            int np = g_pscroll + col;
            if (np > g_plen) np = g_plen;
            g_pcursor = np;
            blink_reset();
            draw_status_bar(1);
            return;
        }
        if (pt_in(mx, my, PROMPT_OK_X, PROMPT_Y, PROMPT_OK_W, PROMPT_H)) {
            submit_prompt();
            return;
        }
        if (pt_in(mx, my, PROMPT_CX_X, PROMPT_Y, PROMPT_CX_W, PROMPT_H)) {
            g_mode = MODE_DRAW;
            set_status("Cancelled", MUTED);
            draw_status_bar(1);
            return;
        }
        return;
    }

    /* Toolbar Row 1: Tools */
    for (int i = 0; i < TOOL_COUNT; i++) {
        const struct btn_def *b = &g_tool_btns[i];
        if (pt_in(mx, my, b->x, b->y, b->w, b->h)) {
            g_tool = (enum tool_id)i;
            draw_toolbar(1);
            return;
        }
    }

    /* Toolbar Row 1: Brush sizes */
    for (int i = 0; i < SIZE_COUNT; i++) {
        const struct btn_def *b = &g_size_btns[i];
        if (pt_in(mx, my, b->x, b->y, b->w, b->h)) {
            g_brush_size = g_sizes[i];
            draw_toolbar(1);
            return;
        }
    }

    /* Toolbar Row 2: Actions */
    if (pt_in(mx, my, g_btn_open.x, g_btn_open.y, g_btn_open.w, g_btn_open.h)) {
        start_prompt(MODE_OPEN_PROMPT, g_cur_path[0] ? g_cur_path : default_save_path());
        return;
    }
    if (pt_in(mx, my, g_btn_save.x, g_btn_save.y, g_btn_save.w, g_btn_save.h)) {
        start_prompt(MODE_SAVE_PROMPT, g_cur_path[0] ? g_cur_path : default_save_path());
        return;
    }
    if (pt_in(mx, my, g_btn_undo.x, g_btn_undo.y, g_btn_undo.w, g_btn_undo.h)) {
        do_undo();
        return;
    }
    if (pt_in(mx, my, g_btn_clear.x, g_btn_clear.y, g_btn_clear.w, g_btn_clear.h)) {
        do_clear();
        return;
    }

    /* Palette swatches */
    for (int i = 0; i < PAL_SW_COUNT; i++) {
        int col = i % PAL_SW_COLS;
        int row = i / PAL_SW_COLS;
        int32_t sx = PAL_SW_X0 + col * (PAL_SW_W + PAL_SW_GX);
        int32_t sy = PAL_SW_Y0 + row * (PAL_SW_H + PAL_SW_GY);
        if (pt_in(mx, my, sx, sy, PAL_SW_W, PAL_SW_H)) {
            g_color = g_palette[i];
            draw_palette_bar(1);
            return;
        }
    }

    /* Custom RGB -/+ buttons */
    for (int c = 0; c < 3; c++) {
        int32_t bx = RGB_BASE_X + c * RGB_STRIDE;
        if (pt_in(mx, my, bx + 12, RGB_BTN_Y, RGB_BTN_W, RGB_BTN_H)) {
            adjust_rgb(c, -16);
            return;
        }
        if (pt_in(mx, my, bx + 72, RGB_BTN_Y, RGB_BTN_W, RGB_BTN_H)) {
            adjust_rgb(c, +16);
            return;
        }
    }

    /* Canvas */
    if (pt_in(mx, my, CANVAS_X, CANVAS_Y, CANVAS_W, CANVAS_H)) {
        handle_canvas_mouse_down(mx - CANVAS_X, my - CANVAS_Y);
    }
}

static void handle_mouse_up(void) {
    if (g_drawing) {
        g_drawing = 0;
    }
    if (g_dragging) {
        g_dragging = 0;
        g_drag_undo_pushed = 0;
        g_modified = 1;
        draw_toolbar(1);
    }
}

static void handle_key_down(const struct win_event *ev) {
    if (g_mode != MODE_DRAW) {
        int changed = 1;
        if (ev->keycode == KEY_ESC) {
            g_mode = MODE_DRAW;
            set_status("Cancelled", MUTED);
        } else if (ev->keycode == KEY_ENTER || ev->keycode == KEY_KP_ENTER) {
            submit_prompt();
            return;
        } else if (ev->keycode == KEY_LEFT) {
            if (g_pcursor > 0) { g_pcursor--; ensure_prompt_visible(); }
        } else if (ev->keycode == KEY_RIGHT) {
            if (g_pcursor < g_plen) { g_pcursor++; ensure_prompt_visible(); }
        } else if (ev->keycode == KEY_HOME) {
            g_pcursor = 0; ensure_prompt_visible();
        } else if (ev->keycode == KEY_END) {
            g_pcursor = g_plen; ensure_prompt_visible();
        } else if (ev->keycode == KEY_DELETE) {
            if (g_pcursor < g_plen) {
                memmove(g_pbuf + g_pcursor, g_pbuf + g_pcursor + 1,
                        (size_t)(g_plen - g_pcursor - 1));
                g_plen--;
                g_pbuf[g_plen] = '\0';
                ensure_prompt_visible();
            }
        } else if (ev->keycode == KEY_BACKSPACE || ev->ch == '\b') {
            if (g_pcursor > 0) {
                memmove(g_pbuf + g_pcursor - 1, g_pbuf + g_pcursor,
                        (size_t)(g_plen - g_pcursor));
                g_pcursor--;
                g_plen--;
                g_pbuf[g_plen] = '\0';
                ensure_prompt_visible();
            }
        } else if (!(ev->modifiers & KEY_MOD_CTRL) &&
                   ((ev->ch >= 0x20 && ev->ch <= 0x7E) || ev->ch >= 0xA0)) {
            if (g_plen < (int)sizeof(g_pbuf) - 1) {
                memmove(g_pbuf + g_pcursor + 1, g_pbuf + g_pcursor,
                        (size_t)(g_plen - g_pcursor));
                g_pbuf[g_pcursor++] = (char)ev->ch;
                g_plen++;
                g_pbuf[g_plen] = '\0';
                ensure_prompt_visible();
            }
        } else {
            changed = 0;
        }
        if (changed) {
            blink_reset();
            draw_status_bar(1);
        }
        return;
    }

    if (ev->modifiers & KEY_MOD_CTRL) {
        if (ev->keycode == KEY_Z) {
            do_undo();
        } else if (ev->keycode == KEY_O) {
            start_prompt(MODE_OPEN_PROMPT, g_cur_path[0] ? g_cur_path : default_save_path());
        } else if (ev->keycode == KEY_S) {
            start_prompt(MODE_SAVE_PROMPT, g_cur_path[0] ? g_cur_path : default_save_path());
        }
    }
}

static void free_all_buffers(void) {
    if (g_canvas != NULL) {
        free(g_canvas);
        g_canvas = NULL;
    }
    if (g_preview != NULL) {
        free(g_preview);
        g_preview = NULL;
    }
    for (int i = 0; i < UNDO_MAX; i++) {
        if (g_undo[i] != NULL) {
            free(g_undo[i]);
            g_undo[i] = NULL;
        }
    }
    g_undo_count = 0;
}

int main(int argc, char **argv) {
    g_canvas = (uint32_t *)malloc(CANVAS_BYTES);
    if (g_canvas == NULL) {
        return 1;
    }
    clear_canvas(WHITE);

    struct vfs_stat st;
    g_has_disk = (stat("/disk", &st) == 0 && st.type == VFS_TYPE_DIR) ? 1 : 0;
    if (g_has_disk) {
        set_status("Ready | Ctrl+O Open | Ctrl+S Save | Ctrl+Z Undo", MUTED);
    } else {
        set_status("No /disk (RAM-only) - Save defaults to /tmp/drawing.bmp", WARN_COL);
    }

    if (argc >= 2 && argv[1] != NULL && argv[1][0] != '\0') {
        (void)load_image_file(argv[1], 0);
    }

    if (win_create(WIN_INIT_X, WIN_INIT_Y, WIN_W, WIN_H, "Paint", &g_win) != 0) {
        free_all_buffers();
        return 1;
    }

    blink_reset();
    render_full();

    int running = 1;
    struct win_event ev;
    while (running) {
        int64_t r = win_wait_event(g_win.id, &ev, 80);
        if (r < 0) break;

        if (r == 0) {
            if (g_mode != MODE_DRAW) {
                int vis = compute_blink_vis();
                if (vis != g_cursor_vis) {
                    g_cursor_vis = vis;
                    draw_status_bar(1);
                }
            }
            continue;
        }

        switch (ev.type) {
        case WIN_EV_CLOSE:
            running = 0;
            break;
        case WIN_EV_FOCUS_IN:
            g_focused = 1;
            if (g_mode != MODE_DRAW) {
                blink_reset();
                draw_status_bar(1);
            }
            break;
        case WIN_EV_FOCUS_OUT:
            g_focused = 0;
            cancel_active_stroke();
            if (g_mode != MODE_DRAW) {
                g_cursor_vis = 0;
                draw_status_bar(1);
            }
            break;
        case WIN_EV_KEY_DOWN:
            handle_key_down(&ev);
            break;
        case WIN_EV_MOUSE_DOWN:
            if (ev.changed & MOUSE_BTN_LEFT) {
                handle_mouse_down(ev.mouse_x, ev.mouse_y);
            }
            break;
        case WIN_EV_MOUSE_UP:
            if (ev.changed & MOUSE_BTN_LEFT) {
                handle_mouse_up();
            }
            break;
        case WIN_EV_MOUSE_MOVE:
            handle_mouse_move(ev.mouse_x, ev.mouse_y);
            break;
        default:
            break;
        }

        if (g_mode != MODE_DRAW) {
            int vis = compute_blink_vis();
            if (vis != g_cursor_vis) {
                g_cursor_vis = vis;
                draw_status_bar(1);
            }
        }
    }

    (void)win_destroy(g_win.id);
    free_all_buffers();
    return 0;
}

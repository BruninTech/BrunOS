#include <brunos/fs.h>
#include <brunos/gui.h>
#include <brunos/syscall.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

#define TERM_COLS      78
#define TERM_ROWS      24
#define SCROLLBACK     200
#define SCROLLBAR_W    16
#define PAD_X          4
#define PAD_Y          8
#define WIN_W          (PAD_X + TERM_COLS * FONT_WIDTH + SCROLLBAR_W) /* 644 */
#define WIN_H          (PAD_Y * 2 + TERM_ROWS * FONT_HEIGHT)          /* 400 */

#define DEF_BG         0x00111827u
#define DEF_FG         0x00E5E7EBu
#define CURSOR_COL     0x0038BDF8u
#define SB_BG          0x000F172Au
#define SB_BTN         0x001E293Bu
#define SB_THUMB       0x00475569u

#define CSI_MAX_PARAMS 8

struct cell {
    uint8_t ch;
    uint32_t fg;
    uint32_t bg;
};

enum ansi_state { ANSI_NORMAL = 0, ANSI_ESC = 1, ANSI_CSI = 2 };

static struct win_info g_win;
static struct cell g_buf[SCROLLBACK][TERM_COLS];
static int g_top_base = 0;   /* index of line 0 of live screen inside g_buf */
static int g_cur_row = 0;    /* 0..TERM_ROWS-1 relative to live screen */
static int g_cur_col = 0;    /* 0..TERM_COLS-1 */
static int g_scroll_off = 0; /* 0 = live bottom; >0 = lines scrolled up */
static int g_total_lines = TERM_ROWS;
static uint32_t g_fg = DEF_FG;
static uint32_t g_bg = DEF_BG;
static int g_bold = 0;
static bool g_focused = true;
static uint64_t g_blink_base_ms = 0;
static bool g_cursor_vis = true;

#define BLINK_MS 500ULL

static void blink_reset(void) {
    g_blink_base_ms = sys_uptime_ms();
    g_cursor_vis = true;
}

static bool compute_blink_vis(void) {
    if (!g_focused) return false;
    return (((sys_uptime_ms() - g_blink_base_ms) / BLINK_MS) % 2ULL) == 0ULL;
}

static enum ansi_state g_state = ANSI_NORMAL;
static uint32_t g_params[CSI_MAX_PARAMS];
static int g_nparams = 0;
static uint32_t g_cur_param = 0;
static int g_has_digit = 0;

static uint32_t ansi_color(uint32_t idx, int bright) {
    static const uint32_t norm[8] = {
        0x00111827u, 0x00DC2626u, 0x0022C55Eu, 0x00CA8A04u,
        0x003B82F6u, 0x00A855F7u, 0x0006B6D4u, 0x00E5E7EBu
    };
    static const uint32_t hi[8] = {
        0x006B7280u, 0x00F87171u, 0x004ADE80u, 0x00FBBF24u,
        0x0060A5FAu, 0x00C084FCu, 0x0038BDF8u, 0x00FFFFFFu
    };
    return bright ? hi[idx & 7u] : norm[idx & 7u];
}

static struct cell *line_at(int live_row) {
    int idx = (g_top_base + live_row) % SCROLLBACK;
    if (idx < 0) idx += SCROLLBACK;
    return g_buf[idx];
}

static void clear_line(struct cell *row) {
    for (int c = 0; c < TERM_COLS; c++) {
        row[c].ch = ' ';
        row[c].fg = DEF_FG;
        row[c].bg = DEF_BG;
    }
}

static void term_scroll_up(void) {
    g_top_base = (g_top_base + 1) % SCROLLBACK;
    clear_line(line_at(TERM_ROWS - 1));
    if (g_total_lines < SCROLLBACK) {
        g_total_lines++;
    }
}

static void term_clear_screen(void) {
    for (int r = 0; r < TERM_ROWS; r++) {
        clear_line(line_at(r));
    }
    g_cur_row = 0;
    g_cur_col = 0;
    g_scroll_off = 0;
}

static void term_newline(void) {
    g_cur_col = 0;
    g_cur_row++;
    if (g_cur_row >= TERM_ROWS) {
        term_scroll_up();
        g_cur_row = TERM_ROWS - 1;
    }
}

static void apply_sgr(void) {
    if (g_nparams == 0) {
        g_fg = DEF_FG; g_bg = DEF_BG; g_bold = 0;
        return;
    }
    for (int i = 0; i < g_nparams; i++) {
        uint32_t p = g_params[i];
        if (p == 0) { g_fg = DEF_FG; g_bg = DEF_BG; g_bold = 0; }
        else if (p == 1) g_bold = 1;
        else if (p == 22) g_bold = 0;
        else if (p >= 30 && p <= 37) g_fg = ansi_color(p - 30, g_bold);
        else if (p == 39) g_fg = DEF_FG;
        else if (p >= 40 && p <= 47) g_bg = ansi_color(p - 40, 0);
        else if (p == 49) g_bg = DEF_BG;
        else if (p >= 90 && p <= 97) g_fg = ansi_color(p - 90, 1);
        else if (p >= 100 && p <= 107) g_bg = ansi_color(p - 100, 1);
    }
}

static void dispatch_csi(uint8_t final_ch) {
    uint32_t p0 = (g_nparams > 0) ? g_params[0] : 0;
    uint32_t p1 = (g_nparams > 1) ? g_params[1] : 0;
    switch (final_ch) {
    case 'J':
        if (p0 == 2) term_clear_screen();
        break;
    case 'K':
        if (p0 == 0) {
            struct cell *row = line_at(g_cur_row);
            for (int c = g_cur_col; c < TERM_COLS; c++) {
                row[c].ch = ' '; row[c].fg = DEF_FG; row[c].bg = DEF_BG;
            }
        } else if (p0 == 2) {
            clear_line(line_at(g_cur_row));
        }
        break;
    case 'H':
    case 'f':
        g_cur_row = (p0 == 0) ? 0 : (int)(p0 - 1);
        g_cur_col = (p1 == 0) ? 0 : (int)(p1 - 1);
        if (g_cur_row >= TERM_ROWS) g_cur_row = TERM_ROWS - 1;
        if (g_cur_col >= TERM_COLS) g_cur_col = TERM_COLS - 1;
        break;
    case 'D': {
        int n = (p0 == 0) ? 1 : (int)p0;
        g_cur_col = (n > g_cur_col) ? 0 : (g_cur_col - n);
        break;
    }
    case 'C': {
        int n = (p0 == 0) ? 1 : (int)p0;
        g_cur_col += n;
        if (g_cur_col >= TERM_COLS) g_cur_col = TERM_COLS - 1;
        break;
    }
    case 'm':
        apply_sgr();
        break;
    default:
        break;
    }
}

static void term_putc(uint8_t b) {
    if (g_state == ANSI_ESC) {
        if (b == '[') {
            g_state = ANSI_CSI;
            g_nparams = 0; g_cur_param = 0; g_has_digit = 0;
        } else {
            g_state = ANSI_NORMAL;
        }
        return;
    }
    if (g_state == ANSI_CSI) {
        if (b >= '0' && b <= '9') {
            g_cur_param = g_cur_param * 10u + (uint32_t)(b - '0');
            g_has_digit = 1;
            return;
        }
        if (b == ';') {
            if (g_nparams < CSI_MAX_PARAMS) g_params[g_nparams++] = g_cur_param;
            g_cur_param = 0; g_has_digit = 0;
            return;
        }
        if (b >= 0x40 && b <= 0x7E) {
            if (g_has_digit || g_nparams > 0) {
                if (g_nparams < CSI_MAX_PARAMS) g_params[g_nparams++] = g_cur_param;
            }
            g_state = ANSI_NORMAL;
            dispatch_csi(b);
            return;
        }
        g_state = ANSI_NORMAL;
        return;
    }

    if (b == 0x1B) { g_state = ANSI_ESC; return; }
    if (b == '\r') { g_cur_col = 0; return; }
    if (b == '\n') { term_newline(); return; }
    if (b == '\b') { if (g_cur_col > 0) g_cur_col--; return; }
    if (b == '\t') {
        int spaces = 4 - (g_cur_col % 4);
        for (int i = 0; i < spaces; i++) term_putc(' ');
        return;
    }
    if (b < 0x20) return;

    struct cell *row = line_at(g_cur_row);
    row[g_cur_col].ch = b;
    row[g_cur_col].fg = g_fg;
    row[g_cur_col].bg = g_bg;
    g_cur_col++;
    if (g_cur_col >= TERM_COLS) {
        term_newline();
    }
}

static int max_scroll(void) {
    return (g_total_lines > TERM_ROWS) ? (g_total_lines - TERM_ROWS) : 0;
}

static void render(void) {
    gfx_fill_rect(&g_win, 0, 0, WIN_W - SCROLLBAR_W, WIN_H, DEF_BG);

    for (int r = 0; r < TERM_ROWS; r++) {
        struct cell *row = line_at(r - g_scroll_off);
        int32_t py = PAD_Y + r * FONT_HEIGHT;
        for (int c = 0; c < TERM_COLS; c++) {
            gfx_draw_char(&g_win, PAD_X + c * FONT_WIDTH, py,
                          (char)row[c].ch, row[c].fg, row[c].bg);
        }
    }

    if (g_scroll_off == 0 && g_focused && g_cursor_vis) {
        int32_t cx = PAD_X + g_cur_col * FONT_WIDTH;
        int32_t cy = PAD_Y + g_cur_row * FONT_HEIGHT + (FONT_HEIGHT - 2);
        gfx_fill_rect(&g_win, cx, cy, FONT_WIDTH, 2, CURSOR_COL);
    }

    /* Right scrollbar */
    int32_t sbx = WIN_W - SCROLLBAR_W;
    gfx_fill_rect(&g_win, sbx, 0, SCROLLBAR_W, WIN_H, SB_BG);
    gfx_fill_rect(&g_win, sbx, 0, SCROLLBAR_W, 18, SB_BTN);
    gfx_fill_rect(&g_win, sbx, WIN_H - 18, SCROLLBAR_W, 18, SB_BTN);
    gfx_draw_char(&g_win, sbx + 4, 1, '^', DEF_FG, SB_BTN);
    gfx_draw_char(&g_win, sbx + 4, WIN_H - 17, 'v', DEF_FG, SB_BTN);

    int32_t track_h = WIN_H - 36;
    int ms = max_scroll();
    int32_t thumb_h = (ms == 0) ? track_h : (track_h * TERM_ROWS) / g_total_lines;
    if (thumb_h < 20) thumb_h = 20;
    int32_t thumb_y = 18;
    if (ms > 0) {
        thumb_y = 18 + ((track_h - thumb_h) * (ms - g_scroll_off)) / ms;
    }
    gfx_fill_rect(&g_win, sbx + 2, thumb_y, SCROLLBAR_W - 4, thumb_h, SB_THUMB);
    (void)win_present(g_win.id, NULL);
}

static void send_str(int fd, const char *s) {
    size_t len = strlen(s);
    if (len > 0) (void)write(fd, s, len);
}

int main(void) {
    for (int r = 0; r < SCROLLBACK; r++) clear_line(g_buf[r]);

    if (win_create(120, 48, WIN_W, WIN_H, "Terminal (brunsh)", &g_win) < 0) {
        return 1;
    }

    int to_child[2] = { -1, -1 };
    int from_child[2] = { -1, -1 };
    if (pipe(to_child, 0) < 0 || pipe(from_child, O_NONBLOCK) < 0) {
        if (to_child[0] >= 0) close(to_child[0]);
        if (to_child[1] >= 0) close(to_child[1]);
        (void)win_destroy(g_win.id);
        return 2;
    }

    int stdio_fds[3] = { to_child[0], from_child[1], from_child[1] };
    const char *argv[2] = { "brunsh", NULL };
    int64_t child_pid = spawn_stdio("/initrd/bin/brunsh.elf", argv, stdio_fds);

    /* Close child ends in parent immediately so EOF & cleanup work properly. */
    close(to_child[0]);
    close(from_child[1]);

    if (child_pid < 0) {
        close(to_child[1]);
        close(from_child[0]);
        (void)win_destroy(g_win.id);
        return 3;
    }

    blink_reset();
    render();

    uint8_t rbuf[512];
    bool running = true;
    while (running) {
        bool dirty = false;

        /* 1. Drain output from brunsh (non-blocking pipe). */
        for (;;) {
            int64_t n = read(from_child[0], rbuf, sizeof(rbuf));
            if (n > 0) {
                for (int64_t i = 0; i < n; i++) term_putc(rbuf[i]);
                g_scroll_off = 0;
                blink_reset();
                dirty = true;
            } else if (n == 0) {
                running = false; /* EOF: shell exited */
                break;
            } else {
                break; /* EAGAIN */
            }
        }

        /* 2. Handle window events (short wait so output stays snappy). */
        struct win_event ev;
        while (win_poll_event(g_win.id, &ev) == 1) {
            if (ev.type == WIN_EV_CLOSE) {
                running = false;
                break;
            } else if (ev.type == WIN_EV_FOCUS_IN) {
                g_focused = true;
                blink_reset();
                dirty = true;
            } else if (ev.type == WIN_EV_FOCUS_OUT) {
                g_focused = false;
                g_cursor_vis = false;
                dirty = true;
            } else if (ev.type == WIN_EV_KEY_DOWN) {
                blink_reset();
                if (ev.keycode == KEY_PGUP) {
                    g_scroll_off += 6;
                    if (g_scroll_off > max_scroll()) g_scroll_off = max_scroll();
                    dirty = true;
                } else if (ev.keycode == KEY_PGDN) {
                    g_scroll_off -= 6;
                    if (g_scroll_off < 0) g_scroll_off = 0;
                    dirty = true;
                } else if (ev.keycode == KEY_C && (ev.modifiers & KEY_MOD_CTRL)) {
                    uint8_t c = 0x03;
                    (void)write(to_child[1], &c, 1);
                    g_scroll_off = 0;
                } else if (ev.keycode == KEY_L && (ev.modifiers & KEY_MOD_CTRL)) {
                    uint8_t c = 0x0C;
                    (void)write(to_child[1], &c, 1);
                } else {
                    switch (ev.keycode) {
                    case KEY_UP:     send_str(to_child[1], "\x1b[A"); break;
                    case KEY_DOWN:   send_str(to_child[1], "\x1b[B"); break;
                    case KEY_RIGHT:  send_str(to_child[1], "\x1b[C"); break;
                    case KEY_LEFT:   send_str(to_child[1], "\x1b[D"); break;
                    case KEY_HOME:   send_str(to_child[1], "\x1b[H"); break;
                    case KEY_END:    send_str(to_child[1], "\x1b[F"); break;
                    case KEY_DELETE: send_str(to_child[1], "\x1b[3~"); break;
                    default:
                        if (!(ev.modifiers & KEY_MOD_CTRL) && ev.ch != 0) {
                            (void)write(to_child[1], &ev.ch, 1);
                        }
                        break;
                    }
                    g_scroll_off = 0;
                }
            } else if (ev.type == WIN_EV_MOUSE_DOWN && (ev.changed & MOUSE_BTN_LEFT)) {
                if (ev.mouse_x >= WIN_W - SCROLLBAR_W) {
                    if (ev.mouse_y < 18) {
                        g_scroll_off += 3;
                        if (g_scroll_off > max_scroll()) g_scroll_off = max_scroll();
                        dirty = true;
                    } else if (ev.mouse_y >= WIN_H - 18) {
                        g_scroll_off -= 3;
                        if (g_scroll_off < 0) g_scroll_off = 0;
                        dirty = true;
                    }
                }
            }
        }

        bool vis = compute_blink_vis();
        if (vis != g_cursor_vis) {
            g_cursor_vis = vis;
            if (g_scroll_off == 0) dirty = true;
        }

        if (dirty) {
            render();
        } else {
            sleep_ms(10);
        }
    }

    close(to_child[1]);
    close(from_child[0]);
    (void)kill((uint64_t)child_pid, -137);
    int st = 0;
    (void)waitpid((uint64_t)child_pid, &st);
    (void)win_destroy(g_win.id);
    return 0;
}

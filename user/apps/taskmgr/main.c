#include <brunos/gui.h>
#include <brunos/input.h>
#include <brunos/proc.h>
#include <brunos/syscall.h>
#include <brunos/theme.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define WIN_W           660
#define WIN_H           460
#define WIN_X           180
#define WIN_Y           90

#define REFRESH_MS      500u
#define WAIT_TIMEOUT_MS 80u
#define SPARK_LEN       40

static struct brunos_theme g_theme;

/* Theme-adaptive Task Manager palette */
#define BG              (g_theme.win_bg)
#define HEADER          (g_theme.title_active)
#define ACCENT          (g_theme.accent)
#define CARD            (g_theme.panel_bg)
#define ROW_ALT         (theme_blend(g_theme.panel_bg, g_theme.text_primary, 7u))
#define ROW_SEL         (g_theme.accent)
#define ROW_SEL_BORDER  (g_theme.border_active)
#define BORDER          (g_theme.border_inactive)
#define WHITE           (g_theme.title_text)
#define FG              (g_theme.text_primary)
#define MUTED           (g_theme.text_muted)
#define OK_COL          (theme_luma(g_theme.panel_bg) >= 145u ? 0x0015803Du : 0x004ADE80u)
#define WARN_COL        (theme_luma(g_theme.panel_bg) >= 145u ? 0x00B45309u : 0x00FBBF24u)
#define ERR_COL         (theme_luma(g_theme.panel_bg) >= 145u ? 0x00B91C1Cu : 0x00F87171u)
#define BTN_BG          (g_theme.btn_bg)
#define BTN_DIM_BG      (theme_blend(g_theme.win_bg, g_theme.panel_bg, 50u))
#define BTN_DIM_FG      (g_theme.text_muted)
#define BTN_RED         0x00B91C1Cu
#define BTN_RED_BORDER  0x00EF4444u
#define BAR_BG          (theme_blend(g_theme.panel_bg, g_theme.text_primary, 12u))
#define GRID_COL        (theme_blend(g_theme.panel_bg, g_theme.text_primary, 16u))
#define SPARK_FILL      (theme_blend(g_theme.panel_bg, g_theme.accent, 28u))
#define SPARK_LINE      (g_theme.accent)
#define SCROLL_TRACK    (theme_blend(g_theme.panel_bg, g_theme.win_bg, 50u))
#define SCROLL_THUMB    (g_theme.border_inactive)
#define TYPE_USER_COL   (g_theme.accent)
#define TYPE_KERN_COL   (theme_luma(g_theme.panel_bg) >= 145u ? 0x00B45309u : 0x00FBBF24u)
#define TYPE_IDLE_COL   (g_theme.text_muted)

/* Layout geometry */
#define HDR_H           38

#define CARD_X          12
#define CARD_Y          46
#define CARD_W          636
#define CARD_H          86

#define TABLE_X         12
#define TABLE_Y         140
#define TABLE_W         636
#define TABLE_HDR_H     22
#define ROW_H           20
#define VISIBLE_ROWS    12
#define TABLE_DATA_Y    (TABLE_Y + TABLE_HDR_H)
#define TABLE_DATA_H    (VISIBLE_ROWS * ROW_H)
#define TABLE_H         (TABLE_HDR_H + TABLE_DATA_H + 2)

#define SB_W            18
#define SB_X            (TABLE_X + TABLE_W - SB_W)
#define SB_UP_Y         TABLE_DATA_Y
#define SB_BTN_H        18
#define SB_TRACK_Y      (SB_UP_Y + SB_BTN_H)
#define SB_TRACK_H      (TABLE_DATA_H - 2 * SB_BTN_H)
#define SB_DN_Y         (SB_TRACK_Y + SB_TRACK_H)

/* Column X coordinates inside table */
#define COL_PID_X       20
#define COL_NAME_X      64
#define COL_TYPE_X      260
#define COL_STATE_X     308
#define COL_CPU_X       364
#define COL_MEM_X       428
#define COL_FDS_X       524
#define COL_WIN_X       572

/* Bottom bar */
#define BOT_Y           416
#define BOT_H           28
#define STATUS_X        12
#define STATUS_W        426
#define BTN_REF_X       448
#define BTN_REF_W       92
#define BTN_END_X       550
#define BTN_END_W       98

struct proc_row {
    struct brunos_proc_entry entry;
    uint32_t cpu_x10;
};

static struct brunos_proc_snapshot g_snap;
static struct brunos_proc_snapshot g_prev_snap;
static int g_has_prev = 0;

static struct proc_row g_rows[BRUNOS_PROC_MAX];
static int g_row_count = 0;

static uint16_t g_spark[SPARK_LEN];
static uint32_t g_cpu_x10 = 0;
static uint64_t g_self_pid = 0;
static uint64_t g_last_refresh_ms = 0;

static uint64_t g_selected_pid = 0;
static int g_has_selection = 0;
static int g_selected_idx = -1;
static int g_scroll_off = 0;

static char g_status[64] = "Ready";
static uint32_t g_status_col = 0x00E5E7EBu;

static int proc_rank(uint32_t flags) {
    if (flags & PROC_FLAG_IDLE) return 2;
    if (flags & PROC_FLAG_USER) return 0;
    return 1;
}

static const char *proc_type_str(uint32_t flags, uint32_t *col_out) {
    if (flags & PROC_FLAG_IDLE) {
        if (col_out) *col_out = TYPE_IDLE_COL;
        return "Idle";
    }
    if (flags & PROC_FLAG_USER) {
        if (col_out) *col_out = TYPE_USER_COL;
        return "User";
    }
    if (col_out) *col_out = TYPE_KERN_COL;
    return "Kern";
}

static const char *proc_state_str(uint32_t state, uint32_t *col_out) {
    switch (state) {
    case PROC_STATE_RUNNING:
        if (col_out) *col_out = OK_COL;
        return "Run";
    case PROC_STATE_READY:
        if (col_out) *col_out = ACCENT;
        return "Ready";
    case PROC_STATE_SLEEPING:
        if (col_out) *col_out = MUTED;
        return "Sleep";
    case PROC_STATE_DEAD:
        if (col_out) *col_out = ERR_COL;
        return "Dead";
    default:
        if (col_out) *col_out = MUTED;
        return "?";
    }
}

static uint32_t pct_color(uint32_t x10) {
    if (x10 >= 800u) return ERR_COL;
    if (x10 >= 500u) return WARN_COL;
    return OK_COL;
}

static void set_status(const char *msg, uint32_t col) {
    snprintf(g_status, sizeof(g_status), "%s", msg ? msg : "");
    g_status_col = col;
}

static int find_prev_ticks(uint64_t pid, uint64_t *ticks_out) {
    if (!g_has_prev) return 0;
    uint32_t count = g_prev_snap.count;
    if (count > BRUNOS_PROC_MAX) count = BRUNOS_PROC_MAX;
    for (uint32_t i = 0; i < count; i++) {
        if (g_prev_snap.procs[i].pid == pid) {
            *ticks_out = g_prev_snap.procs[i].cpu_ticks;
            return 1;
        }
    }
    return 0;
}

static void sort_rows(void) {
    for (int i = 1; i < g_row_count; i++) {
        struct proc_row key = g_rows[i];
        int key_rank = proc_rank(key.entry.flags);
        int j = i - 1;
        while (j >= 0) {
            int cur_rank = proc_rank(g_rows[j].entry.flags);
            if (cur_rank < key_rank) break;
            if (cur_rank == key_rank && g_rows[j].entry.pid <= key.entry.pid) break;
            g_rows[j + 1] = g_rows[j];
            j--;
        }
        g_rows[j + 1] = key;
    }
}

static void clamp_scroll(void) {
    int max_scroll = g_row_count - VISIBLE_ROWS;
    if (max_scroll < 0) max_scroll = 0;
    if (g_scroll_off < 0) g_scroll_off = 0;
    if (g_scroll_off > max_scroll) g_scroll_off = max_scroll;
}

static void ensure_selected_visible(void) {
    if (g_selected_idx < 0) {
        g_scroll_off = 0;
        return;
    }
    if (g_selected_idx < g_scroll_off) {
        g_scroll_off = g_selected_idx;
    } else if (g_selected_idx >= g_scroll_off + VISIBLE_ROWS) {
        g_scroll_off = g_selected_idx - VISIBLE_ROWS + 1;
    }
    clamp_scroll();
}

static void refresh_snapshot(int record_sample) {
    if (proc_list(&g_snap) < 0) {
        set_status("Error: proc_list() failed", ERR_COL);
        return;
    }

    uint32_t count = g_snap.count;
    if (count > BRUNOS_PROC_MAX) count = BRUNOS_PROC_MAX;

    uint64_t dt_total = 0;
    uint64_t dt_idle = 0;
    if (g_has_prev && g_snap.total_ticks >= g_prev_snap.total_ticks) {
        dt_total = g_snap.total_ticks - g_prev_snap.total_ticks;
        if (g_snap.idle_ticks >= g_prev_snap.idle_ticks) {
            dt_idle = g_snap.idle_ticks - g_prev_snap.idle_ticks;
        }
        if (dt_idle > dt_total) dt_idle = dt_total;
    }

    if (g_has_prev && dt_total > 0) {
        uint64_t dt_busy = dt_total - dt_idle;
        uint32_t pct = (uint32_t)((dt_busy * 1000ULL + dt_total / 2ULL) / dt_total);
        if (pct > 1000u) pct = 1000u;
        g_cpu_x10 = pct;

        if (record_sample) {
            for (int i = 0; i < SPARK_LEN - 1; i++) {
                g_spark[i] = g_spark[i + 1];
            }
            g_spark[SPARK_LEN - 1] = (uint16_t)pct;
        }
    }

    g_row_count = (int)count;
    for (int i = 0; i < g_row_count; i++) {
        g_rows[i].entry = g_snap.procs[i];
        g_rows[i].entry.name[sizeof(g_rows[i].entry.name) - 1] = '\0';
        g_rows[i].cpu_x10 = 0;

        uint64_t prev_ticks = 0;
        if (dt_total > 0 && find_prev_ticks(g_rows[i].entry.pid, &prev_ticks)) {
            if (g_rows[i].entry.cpu_ticks >= prev_ticks) {
                uint64_t dp = g_rows[i].entry.cpu_ticks - prev_ticks;
                if (dp > dt_total) dp = dt_total;
                uint32_t px = (uint32_t)((dp * 1000ULL + dt_total / 2ULL) / dt_total);
                if (px > 1000u) px = 1000u;
                g_rows[i].cpu_x10 = px;
            }
        }
    }

    sort_rows();

    /* Track selection by PID across refreshes */
    if (g_row_count == 0) {
        g_has_selection = 0;
        g_selected_idx = -1;
        g_selected_pid = 0;
    } else if (!g_has_selection) {
        int pick = 0;
        for (int i = 0; i < g_row_count; i++) {
            if ((g_rows[i].entry.flags & PROC_FLAG_USER) &&
                g_rows[i].entry.pid != g_self_pid) {
                pick = i;
                break;
            }
        }
        g_selected_idx = pick;
        g_selected_pid = g_rows[pick].entry.pid;
        g_has_selection = 1;
    } else {
        int found = -1;
        for (int i = 0; i < g_row_count; i++) {
            if (g_rows[i].entry.pid == g_selected_pid) {
                found = i;
                break;
            }
        }
        if (found >= 0) {
            g_selected_idx = found;
        } else {
            if (g_selected_idx < 0) g_selected_idx = 0;
            if (g_selected_idx >= g_row_count) g_selected_idx = g_row_count - 1;
            g_selected_pid = g_rows[g_selected_idx].entry.pid;
        }
    }

    clamp_scroll();
    g_prev_snap = g_snap;
    g_has_prev = 1;
    g_last_refresh_ms = g_snap.uptime_ms;
}

static void format_mem(uint64_t bytes, char *buf, size_t size) {
    if (bytes >= 1024ULL * 1024ULL) {
        uint64_t tenths = (bytes * 10ULL + 524288ULL) / (1024ULL * 1024ULL);
        snprintf(buf, size, "%lu.%lu MiB", tenths / 10ULL, tenths % 10ULL);
    } else {
        uint64_t kib = (bytes + 512ULL) / 1024ULL;
        snprintf(buf, size, "%lu KiB", kib);
    }
}

static int can_end_selected(void) {
    if (g_selected_idx < 0 || g_selected_idx >= g_row_count) return 0;
    const struct brunos_proc_entry *e = &g_rows[g_selected_idx].entry;
    if (!(e->flags & PROC_FLAG_USER)) return 0;
    if (e->flags & PROC_FLAG_IDLE) return 0;
    if (e->pid == g_self_pid) return 0;
    return 1;
}

static void attempt_end_task(void) {
    if (g_selected_idx < 0 || g_selected_idx >= g_row_count) {
        set_status("No process selected", WARN_COL);
        return;
    }

    struct brunos_proc_entry target = g_rows[g_selected_idx].entry;
    target.name[sizeof(target.name) - 1] = '\0';

    if (target.pid == g_self_pid) {
        set_status("Refused: cannot end Task Manager (self)", WARN_COL);
        return;
    }
    if (target.flags & PROC_FLAG_IDLE) {
        set_status("Refused: cannot end idle thread", WARN_COL);
        return;
    }
    if (!(target.flags & PROC_FLAG_USER)) {
        set_status("Refused: cannot end kernel thread", WARN_COL);
        return;
    }

    int64_t kr = sys_kill(target.pid, -137);
    refresh_snapshot(1);

    char msg[64];
    if (kr == 0) {
        snprintf(msg, sizeof(msg), "Ended PID %lu (%s)", target.pid, target.name);
        set_status(msg, OK_COL);
    } else if (kr == -BRUNOS_EACCES) {
        snprintf(msg, sizeof(msg), "Refused: access denied for PID %lu", target.pid);
        set_status(msg, WARN_COL);
    } else if (kr == -BRUNOS_ECHILD) {
        snprintf(msg, sizeof(msg), "PID %lu already exited", target.pid);
        set_status(msg, WARN_COL);
    } else {
        snprintf(msg, sizeof(msg), "Failed to end PID %lu (err %ld)", target.pid, kr);
        set_status(msg, ERR_COL);
    }
}

static void draw_bar(const struct win_info *win, int32_t x, int32_t y,
                     int32_t w, int32_t h, uint32_t pct_x10, uint32_t fill_col) {
    gfx_fill_rect(win, x, y, w, h, BAR_BG);
    int32_t inner_w = w - 2;
    if (inner_w > 0) {
        int32_t fw = (int32_t)(((uint64_t)inner_w * pct_x10 + 500ULL) / 1000ULL);
        if (fw > inner_w) fw = inner_w;
        if (fw > 0) {
            gfx_fill_rect(win, x + 1, y + 1, fw, h - 2, fill_col);
        }
    }
    gfx_draw_border(win, x, y, w, h, BORDER);
}

static void draw_sparkline(const struct win_info *win, int32_t x, int32_t y,
                           int32_t w, int32_t h) {
    gfx_fill_rect(win, x, y, w, h, BAR_BG);

    /* Subtle horizontal grid lines at 25%, 50%, 75% */
    int32_t inner_h = h - 2;
    gfx_fill_rect(win, x + 1, y + 1 + inner_h / 4, w - 2, 1, GRID_COL);
    gfx_fill_rect(win, x + 1, y + 1 + inner_h / 2, w - 2, 1, GRID_COL);
    gfx_fill_rect(win, x + 1, y + 1 + (inner_h * 3) / 4, w - 2, 1, GRID_COL);

    /* 40 samples, each 6 px wide inside w=242 (inner 240 px) */
    const int32_t col_w = 6;
    for (int i = 0; i < SPARK_LEN; i++) {
        uint32_t val = g_spark[i];
        int32_t sx = x + 1 + i * col_w;
        if (val == 0) continue;
        int32_t bh = (int32_t)(((uint64_t)inner_h * val + 500ULL) / 1000ULL);
        if (bh < 1) bh = 1;
        if (bh > inner_h) bh = inner_h;
        int32_t sy = y + 1 + (inner_h - bh);
        uint32_t top_col = (val >= 800u) ? ERR_COL : (val >= 500u) ? WARN_COL : SPARK_LINE;
        uint32_t body_col = (val >= 800u) ? 0x007F1D1Du : (val >= 500u) ? 0x0078350Fu : SPARK_FILL;
        gfx_fill_rect(win, sx, sy, col_w - 1, bh, body_col);
        gfx_fill_rect(win, sx, sy, col_w - 1, 1, top_col);
    }

    gfx_draw_border(win, x, y, w, h, BORDER);
}

static void draw_arrow_up(const struct win_info *win, int32_t cx, int32_t cy, uint32_t col) {
    gfx_fill_rect(win, cx, cy - 2, 1, 1, col);
    gfx_fill_rect(win, cx - 1, cy - 1, 3, 1, col);
    gfx_fill_rect(win, cx - 2, cy, 5, 1, col);
    gfx_fill_rect(win, cx - 3, cy + 1, 7, 1, col);
}

static void draw_arrow_down(const struct win_info *win, int32_t cx, int32_t cy, uint32_t col) {
    gfx_fill_rect(win, cx - 3, cy - 2, 7, 1, col);
    gfx_fill_rect(win, cx - 2, cy - 1, 5, 1, col);
    gfx_fill_rect(win, cx - 1, cy, 3, 1, col);
    gfx_fill_rect(win, cx, cy + 1, 1, 1, col);
}

static void get_thumb_metrics(int32_t *thumb_y_out, int32_t *thumb_h_out) {
    if (g_row_count <= VISIBLE_ROWS) {
        *thumb_y_out = SB_TRACK_Y;
        *thumb_h_out = SB_TRACK_H;
        return;
    }
    int32_t th = (SB_TRACK_H * VISIBLE_ROWS) / g_row_count;
    if (th < 20) th = 20;
    if (th > SB_TRACK_H) th = SB_TRACK_H;
    int32_t max_scroll = g_row_count - VISIBLE_ROWS;
    int32_t travel = SB_TRACK_H - th;
    int32_t ty = SB_TRACK_Y + ((max_scroll > 0) ? (travel * g_scroll_off) / max_scroll : 0);
    *thumb_y_out = ty;
    *thumb_h_out = th;
}

static void draw_ui(const struct win_info *win) {
    char buf[96];

    /* Background */
    gfx_fill_rect(win, 0, 0, WIN_W, WIN_H, BG);

    /* Header banner */
    gfx_fill_rect(win, 0, 0, WIN_W, HDR_H, HEADER);
    gfx_fill_rect(win, 0, HDR_H - 2, WIN_W, 2, ACCENT);
    gfx_draw_text(win, 14, 10, "BrunOS Task Manager", WHITE, HEADER);
    gfx_draw_text(win, WIN_W - 190, 10, "F5 Refresh | Del End", 0x00E1F5FEu, HEADER);

    /* Top summary card */
    gfx_fill_rect(win, CARD_X, CARD_Y, CARD_W, CARD_H, CARD);
    gfx_draw_border(win, CARD_X, CARD_Y, CARD_W, CARD_H, BORDER);

    /* Section 1: CPU % + horizontal bar + 40-sample sparkline */
    uint32_t ccol = pct_color(g_cpu_x10);
    gfx_draw_text(win, 20, 54, "CPU", MUTED, CARD);
    snprintf(buf, sizeof(buf), "%3u.%u%%", g_cpu_x10 / 10u, g_cpu_x10 % 10u);
    gfx_draw_text(win, 214, 54, buf, ccol, CARD);
    draw_bar(win, 20, 73, 242, 10, g_cpu_x10, ccol);
    draw_sparkline(win, 20, 89, 242, 36);

    /* Vertical divider 1 */
    gfx_fill_rect(win, 274, CARD_Y + 8, 1, CARD_H - 16, BORDER);

    /* Section 2: RAM used / total MiB + bar */
    uint64_t total_b = g_snap.total_mem_bytes;
    uint64_t free_b = g_snap.free_mem_bytes;
    if (free_b > total_b) free_b = total_b;
    uint64_t used_b = total_b - free_b;
    uint32_t ram_x10 = (total_b > 0)
        ? (uint32_t)((used_b * 1000ULL + total_b / 2ULL) / total_b)
        : 0;
    if (ram_x10 > 1000u) ram_x10 = 1000u;
    uint64_t used_mib = used_b / (1024ULL * 1024ULL);
    uint64_t total_mib = total_b / (1024ULL * 1024ULL);
    uint64_t free_mib = free_b / (1024ULL * 1024ULL);

    uint32_t rcol = pct_color(ram_x10);
    gfx_draw_text(win, 286, 54, "MEMORY", MUTED, CARD);
    snprintf(buf, sizeof(buf), "%3u.%u%%", ram_x10 / 10u, ram_x10 % 10u);
    gfx_draw_text(win, 426, 54, buf, rcol, CARD);
    draw_bar(win, 286, 73, 188, 10, ram_x10, ACCENT);
    snprintf(buf, sizeof(buf), "%lu / %lu MiB", used_mib, total_mib);
    gfx_draw_text(win, 286, 92, buf, FG, CARD);
    snprintf(buf, sizeof(buf), "Free: %lu MiB", free_mib);
    gfx_draw_text(win, 286, 110, buf, MUTED, CARD);

    /* Vertical divider 2 */
    gfx_fill_rect(win, 486, CARD_Y + 8, 1, CARD_H - 16, BORDER);

    /* Section 3: Uptime, processes, windows */
    uint64_t secs = g_snap.uptime_ms / 1000ULL;
    uint64_t mins = secs / 60ULL;
    uint64_t hrs = mins / 60ULL;
    gfx_draw_text(win, 498, 54, "UPTIME", MUTED, CARD);
    snprintf(buf, sizeof(buf), "%02lu:%02lu:%02lu", hrs, mins % 60ULL, secs % 60ULL);
    gfx_draw_text(win, 498, 71, buf, ACCENT, CARD);
    snprintf(buf, sizeof(buf), "Tasks:   %u", g_snap.count);
    gfx_draw_text(win, 498, 92, buf, FG, CARD);
    snprintf(buf, sizeof(buf), "Windows: %u", g_snap.total_windows);
    gfx_draw_text(win, 498, 110, buf, FG, CARD);

    /* Process table frame */
    gfx_fill_rect(win, TABLE_X, TABLE_DATA_Y, TABLE_W - SB_W, TABLE_DATA_H, CARD);

    /* Table header row */
    gfx_fill_rect(win, TABLE_X, TABLE_Y, TABLE_W, TABLE_HDR_H, HEADER);
    gfx_draw_text(win, COL_PID_X,   TABLE_Y + 3, " PID", WHITE, HEADER);
    gfx_draw_text(win, COL_NAME_X,  TABLE_Y + 3, "Name", WHITE, HEADER);
    gfx_draw_text(win, COL_TYPE_X,  TABLE_Y + 3, "Type", WHITE, HEADER);
    gfx_draw_text(win, COL_STATE_X, TABLE_Y + 3, "State", WHITE, HEADER);
    gfx_draw_text(win, COL_CPU_X,   TABLE_Y + 3, "  CPU%", WHITE, HEADER);
    gfx_draw_text(win, COL_MEM_X,   TABLE_Y + 3, "    Memory", WHITE, HEADER);
    gfx_draw_text(win, COL_FDS_X,   TABLE_Y + 3, " FDs", WHITE, HEADER);
    gfx_draw_text(win, COL_WIN_X,   TABLE_Y + 3, " Win", WHITE, HEADER);

    /* Visible rows */
    for (int r = 0; r < VISIBLE_ROWS; r++) {
        int idx = g_scroll_off + r;
        int32_t ry = TABLE_DATA_Y + r * ROW_H;
        if (idx >= g_row_count) {
            uint32_t rbg = (r & 1) ? ROW_ALT : CARD;
            gfx_fill_rect(win, TABLE_X, ry, TABLE_W - SB_W, ROW_H, rbg);
            continue;
        }

        const struct proc_row *row = &g_rows[idx];
        const struct brunos_proc_entry *e = &row->entry;
        int selected = (idx == g_selected_idx);
        uint32_t rbg = selected ? ROW_SEL : ((r & 1) ? ROW_ALT : CARD);
        gfx_fill_rect(win, TABLE_X, ry, TABLE_W - SB_W, ROW_H, rbg);

        uint32_t tcol = FG;
        uint32_t scol = FG;
        const char *tstr = proc_type_str(e->flags, &tcol);
        const char *sstr = proc_state_str(e->state, &scol);
        if (selected) {
            tcol = WHITE;
            scol = WHITE;
        }

        int32_t ty = ry + 2;
        uint32_t fg = selected ? WHITE : FG;

        snprintf(buf, sizeof(buf), "%4lu", e->pid);
        gfx_draw_text(win, COL_PID_X, ty, buf, fg, rbg);

        char namebuf[24];
        snprintf(namebuf, sizeof(namebuf), "%-23.23s", e->name);
        gfx_draw_text(win, COL_NAME_X, ty, namebuf, fg, rbg);

        gfx_draw_text(win, COL_TYPE_X, ty, tstr, tcol, rbg);
        gfx_draw_text(win, COL_STATE_X, ty, sstr, scol, rbg);

        snprintf(buf, sizeof(buf), "%3u.%u%%", row->cpu_x10 / 10u, row->cpu_x10 % 10u);
        uint32_t pcol = selected ? WHITE : (row->cpu_x10 >= 500u ? WARN_COL : fg);
        if (!selected && row->cpu_x10 >= 800u) pcol = ERR_COL;
        gfx_draw_text(win, COL_CPU_X, ty, buf, pcol, rbg);

        char membuf[16];
        format_mem(e->mem_bytes, membuf, sizeof(membuf));
        snprintf(buf, sizeof(buf), "%10s", membuf);
        gfx_draw_text(win, COL_MEM_X, ty, buf, fg, rbg);

        snprintf(buf, sizeof(buf), "%4u", e->open_files);
        gfx_draw_text(win, COL_FDS_X, ty, buf, selected ? WHITE : MUTED, rbg);

        snprintf(buf, sizeof(buf), "%4u", e->window_count);
        gfx_draw_text(win, COL_WIN_X, ty, buf,
                      selected ? WHITE : (e->window_count > 0 ? ACCENT : MUTED), rbg);

        if (selected) {
            gfx_draw_border(win, TABLE_X + 1, ry, TABLE_W - SB_W - 1, ROW_H, ROW_SEL_BORDER);
        }
    }

    /* Scrollbar */
    gfx_fill_rect(win, SB_X, TABLE_DATA_Y, SB_W, TABLE_DATA_H, SCROLL_TRACK);
    gfx_fill_rect(win, SB_X, SB_UP_Y, SB_W, SB_BTN_H, BTN_BG);
    gfx_draw_border(win, SB_X, SB_UP_Y, SB_W, SB_BTN_H, BORDER);
    draw_arrow_up(win, SB_X + SB_W / 2, SB_UP_Y + SB_BTN_H / 2,
                  (g_scroll_off > 0) ? WHITE : BTN_DIM_FG);

    gfx_fill_rect(win, SB_X, SB_DN_Y, SB_W, SB_BTN_H, BTN_BG);
    gfx_draw_border(win, SB_X, SB_DN_Y, SB_W, SB_BTN_H, BORDER);
    draw_arrow_down(win, SB_X + SB_W / 2, SB_DN_Y + SB_BTN_H / 2,
                    (g_scroll_off + VISIBLE_ROWS < g_row_count) ? WHITE : BTN_DIM_FG);

    int32_t thumb_y = 0;
    int32_t thumb_h = 0;
    get_thumb_metrics(&thumb_y, &thumb_h);
    uint32_t thumb_col = (g_row_count > VISIBLE_ROWS) ? SCROLL_THUMB : 0x00243042u;
    gfx_fill_rect(win, SB_X + 3, thumb_y + 1, SB_W - 6, thumb_h - 2, thumb_col);

    /* Table outer border */
    gfx_draw_border(win, TABLE_X, TABLE_Y, TABLE_W, TABLE_H, BORDER);

    /* Bottom status bar */
    gfx_fill_rect(win, STATUS_X, BOT_Y, STATUS_W, BOT_H, CARD);
    gfx_draw_border(win, STATUS_X, BOT_Y, STATUS_W, BOT_H, BORDER);
    char sbuf[52];
    snprintf(sbuf, sizeof(sbuf), "%.51s", g_status);
    gfx_draw_text(win, STATUS_X + 8, BOT_Y + 6, sbuf, g_status_col, CARD);

    /* Refresh button */
    gfx_fill_rect(win, BTN_REF_X, BOT_Y, BTN_REF_W, BOT_H, BTN_BG);
    gfx_draw_border(win, BTN_REF_X, BOT_Y, BTN_REF_W, BOT_H, BORDER);
    gfx_draw_text(win, BTN_REF_X + 18, BOT_Y + 6, "Refresh", WHITE, BTN_BG);

    /* End Task button */
    int killable = can_end_selected();
    uint32_t ebg = killable ? BTN_RED : BTN_DIM_BG;
    uint32_t ebd = killable ? BTN_RED_BORDER : BORDER;
    uint32_t efg = killable ? WHITE : BTN_DIM_FG;
    gfx_fill_rect(win, BTN_END_X, BOT_Y, BTN_END_W, BOT_H, ebg);
    gfx_draw_border(win, BTN_END_X, BOT_Y, BTN_END_W, BOT_H, ebd);
    gfx_draw_text(win, BTN_END_X + 17, BOT_Y + 6, "End Task", efg, ebg);

    /* Window outer border */
    gfx_draw_border(win, 0, 0, WIN_W, WIN_H, BORDER);
}

static int handle_mouse_down(int32_t mx, int32_t my) {
    /* Refresh button */
    if (mx >= BTN_REF_X && mx < BTN_REF_X + BTN_REF_W &&
        my >= BOT_Y && my < BOT_Y + BOT_H) {
        refresh_snapshot(1);
        char msg[64];
        snprintf(msg, sizeof(msg), "Refreshed (%u tasks)", g_snap.count);
        set_status(msg, ACCENT);
        return 1;
    }

    /* End Task button */
    if (mx >= BTN_END_X && mx < BTN_END_X + BTN_END_W &&
        my >= BOT_Y && my < BOT_Y + BOT_H) {
        attempt_end_task();
        return 1;
    }

    /* Scrollbar controls */
    if (mx >= SB_X && mx < SB_X + SB_W &&
        my >= TABLE_DATA_Y && my < TABLE_DATA_Y + TABLE_DATA_H) {
        if (my < SB_UP_Y + SB_BTN_H) {
            g_scroll_off--;
            clamp_scroll();
        } else if (my >= SB_DN_Y) {
            g_scroll_off++;
            clamp_scroll();
        } else {
            int32_t thumb_y = 0;
            int32_t thumb_h = 0;
            get_thumb_metrics(&thumb_y, &thumb_h);
            if (my < thumb_y) {
                g_scroll_off -= VISIBLE_ROWS;
            } else if (my >= thumb_y + thumb_h) {
                g_scroll_off += VISIBLE_ROWS;
            }
            clamp_scroll();
        }
        return 1;
    }

    /* Process row click */
    if (mx >= TABLE_X && mx < SB_X &&
        my >= TABLE_DATA_Y && my < TABLE_DATA_Y + TABLE_DATA_H) {
        int row = (my - TABLE_DATA_Y) / ROW_H;
        int idx = g_scroll_off + row;
        if (idx >= 0 && idx < g_row_count) {
            g_selected_idx = idx;
            g_selected_pid = g_rows[idx].entry.pid;
            g_has_selection = 1;
            return 1;
        }
    }

    return 0;
}

static int handle_key_down(uint32_t keycode) {
    switch (keycode) {
    case KEY_F5: {
        refresh_snapshot(1);
        char msg[64];
        snprintf(msg, sizeof(msg), "Refreshed (%u tasks)", g_snap.count);
        set_status(msg, ACCENT);
        return 1;
    }
    case KEY_DELETE:
        attempt_end_task();
        return 1;
    case KEY_UP:
        if (g_row_count > 0) {
            if (g_selected_idx > 0) g_selected_idx--;
            else g_selected_idx = 0;
            g_selected_pid = g_rows[g_selected_idx].entry.pid;
            g_has_selection = 1;
            ensure_selected_visible();
            return 1;
        }
        return 0;
    case KEY_DOWN:
        if (g_row_count > 0) {
            if (g_selected_idx < g_row_count - 1) g_selected_idx++;
            else g_selected_idx = g_row_count - 1;
            g_selected_pid = g_rows[g_selected_idx].entry.pid;
            g_has_selection = 1;
            ensure_selected_visible();
            return 1;
        }
        return 0;
    case KEY_PGUP:
        if (g_row_count > 0) {
            g_selected_idx -= VISIBLE_ROWS;
            if (g_selected_idx < 0) g_selected_idx = 0;
            g_selected_pid = g_rows[g_selected_idx].entry.pid;
            g_has_selection = 1;
            ensure_selected_visible();
            return 1;
        }
        return 0;
    case KEY_PGDN:
        if (g_row_count > 0) {
            g_selected_idx += VISIBLE_ROWS;
            if (g_selected_idx >= g_row_count) g_selected_idx = g_row_count - 1;
            g_selected_pid = g_rows[g_selected_idx].entry.pid;
            g_has_selection = 1;
            ensure_selected_visible();
            return 1;
        }
        return 0;
    case KEY_HOME:
        if (g_row_count > 0) {
            g_selected_idx = 0;
            g_selected_pid = g_rows[0].entry.pid;
            g_has_selection = 1;
            ensure_selected_visible();
            return 1;
        }
        return 0;
    case KEY_END:
        if (g_row_count > 0) {
            g_selected_idx = g_row_count - 1;
            g_selected_pid = g_rows[g_selected_idx].entry.pid;
            g_has_selection = 1;
            ensure_selected_visible();
            return 1;
        }
        return 0;
    default:
        return 0;
    }
}

int main(void) {
    (void)theme_get(&g_theme);
    struct win_info win;
    if (win_create(WIN_X, WIN_Y, WIN_W, WIN_H, "Task Manager", &win) < 0) {
        return 1;
    }

    g_self_pid = sys_getpid();
    memset(g_spark, 0, sizeof(g_spark));
    refresh_snapshot(0);
    set_status("Ready", FG);

    draw_ui(&win);
    (void)win_present(win.id, NULL);

    for (;;) {
        struct win_event ev;
        int64_t r = win_wait_event(win.id, &ev, WAIT_TIMEOUT_MS);
        if (r < 0) {
            break;
        }

        int need_redraw = 0;
        if (r == 1) {
            if (ev.type == WIN_EV_CLOSE) {
                break;
            } else if (ev.type == WIN_EV_KEY_DOWN) {
                need_redraw |= handle_key_down(ev.keycode);
            } else if (ev.type == WIN_EV_MOUSE_DOWN && (ev.changed & MOUSE_BTN_LEFT)) {
                need_redraw |= handle_mouse_down(ev.mouse_x, ev.mouse_y);
            }
        }

        struct brunos_theme nt;
        if (theme_get(&nt) == 0 && nt.generation != g_theme.generation) {
            g_theme = nt;
            need_redraw = 1;
        }
        uint64_t now = sys_uptime_ms();
        if (now < g_last_refresh_ms || (now - g_last_refresh_ms) >= REFRESH_MS) {
            refresh_snapshot(1);
            need_redraw = 1;
        }

        if (need_redraw) {
            draw_ui(&win);
            (void)win_present(win.id, NULL);
        }
    }

    (void)win_destroy(win.id);
    return 0;
}

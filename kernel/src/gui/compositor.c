#include "gui/compositor.h"

#include <stddef.h>
#include "arch/io.h"
#include "arch/panic.h"
#include "arch/spinlock.h"
#include "drivers/fb.h"
#include "drivers/keyboard.h"
#include "drivers/mouse.h"
#include "drivers/ps2.h"
#include "drivers/pit.h"
#include "drivers/rtc.h"
#include "drivers/serial.h"
#include "fs/vfs.h"
#include "lib/font8x16.h"
#include "lib/kprintf.h"
#include "lib/logo.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "mm/pmm.h"
#include "mm/vmm.h"
#include "proc/elf.h"
#include "proc/sched.h"
#include "uapi/input.h"
#include "uapi/syscall.h"
#include "uapi/theme.h"

#define GUI_MAX_WINDOWS   16u
#define WIN_SLOT_STRIDE   (8ULL * 1024ULL * 1024ULL) /* 8 MiB per window buffer */
#define USER_WINBUF_BASE  0x0000600000000000ULL
#define BACKBUF_BASE_VA   KGUI_REGION_BASE
#define WINBUF_KBASE_VA   (KGUI_REGION_BASE + 64ULL * 1024ULL * 1024ULL)
#define WALLBUF_KBASE_VA  (KGUI_REGION_BASE + 256ULL * 1024ULL * 1024ULL)
#define CTX_MENU_W        190
#define CTX_MENU_ITEM_H   30
#define CTX_MENU_ITEMS    2
#define CTX_MENU_H        (CTX_MENU_ITEMS * CTX_MENU_ITEM_H + 4)

#define TASKBAR_H         38
#define TITLEBAR_H        28
#define WIN_BORDER        1
#define TITLE_BTN_W       26
#define START_BTN_W       84
#define START_MENU_COL_W  210
#define START_MENU_W      (START_MENU_COL_W * 2 + 4)
#define START_MENU_ROWS   8
#define START_MENU_ITEM_H 36
#define START_MENU_ITEMS  16
#define START_MENU_H      (START_MENU_ROWS * START_MENU_ITEM_H + 12)
#define DESKTOP_ICON_CNT  12
#define DESKTOP_ICON_X    20
#define DESKTOP_ICON_Y0   24
#define DESKTOP_ICON_W    72
#define DESKTOP_ICON_H    72
#define DESKTOP_ICON_STEP 86
#define CLOCK_W           96
#define LAYOUT_BADGE_W    58

#define EV_QUEUE_SIZE     64u
#define EV_QUEUE_MASK     (EV_QUEUE_SIZE - 1u)
#define DIRTY_MAX         32u

#define UNRESP_TIMEOUT_MS 1500ULL

/* Exact 12x19 arrow cursor (X=black, .=white, space=transparent, hotspot 0,0). */
#define CURSOR_W 12
#define CURSOR_H 19

static const char *const g_cursor_shape[CURSOR_H] = {
    "X           ",
    "XX          ",
    "X.X         ",
    "X..X        ",
    "X...X       ",
    "X....X      ",
    "X.....X     ",
    "X......X    ",
    "X.......X   ",
    "X........X  ",
    "X.........X ",
    "X......XXXXX",
    "X...X..X    ",
    "X..XX..X    ",
    "X.X  X..X   ",
    "XX   X..X   ",
    "X     X..X  ",
    "      X..X  ",
    "       XX   "
};

/* Windows 8.1-inspired flat XRGB8888 palette */
#define COL_DESKTOP      0x000F2942u
#define COL_DESKTOP_ACC  0x00173B5Eu
#define COL_TITLE_ACTIVE 0x000078D7u
#define COL_TITLE_INACT  0x00334155u
#define COL_BORDER_ACT   0x0000A4EFu
#define COL_BORDER_INACT 0x00475569u
#define COL_CLOSE_BG     0x00E81123u
#define COL_TASKBAR      0x000B1220u
#define COL_TASKBAR_LINE 0x001E293Bu
#define COL_START_BG     0x000078D7u
#define COL_START_OPEN   0x00005A9Eu
#define COL_TAB_ACT      0x001E3A5Fu
#define COL_TAB_INACT    0x00151F30u
#define COL_TAB_MIN      0x000F172Au
#define COL_MENU_BG      0x00101A2Du
#define COL_MENU_HOVER   0x000078D7u
#define COL_WHITE        0x00FFFFFFu
#define COL_TEXT_LIGHT   0x00E5E7EBu
#define COL_TEXT_MUTED   0x0094A3B8u
#define COL_LOGO_0       0x00FFFFFFu
#define COL_LOGO_1       0x00E1F5FEu
#define COL_LOGO_2       0x00B3E5FCu
#define COL_LOGO_3       0x0081D4FAu
#define COL_LOGO_4       0x0038BDF8u

struct g_rect {
    int32_t x, y, w, h;
};

struct gui_window {
    bool used;
    uint32_t id;
    uint32_t slot;
    uint64_t owner_tid;
    struct vmm_space *owner_space;
    int32_t x, y;          /* outer frame top-left */
    uint32_t w, h;         /* client area width/height */
    bool minimized;
    bool single_instance;
    bool close_requested;
    uint64_t close_req_ms;
    uint64_t last_poll_ms;
    bool kill_sent;
    char title[GUI_TITLE_MAX];

    uint32_t *kbuf;
    uint64_t ubuf;
    uint64_t *phys_pages;
    size_t page_count;

    struct win_event events[EV_QUEUE_SIZE];
    uint32_t ev_head;
    uint32_t ev_tail;
};

static spinlock_t g_gui_lock = SPINLOCK_INIT;
static bool g_gui_active = false;
static bool g_gui_initialized = false;
static bool g_wants_shell = false;
static bool g_wants_desktop = false;
static bool g_safe_mode = false;
static bool g_disk_mounted = false;

static int32_t g_sw = 1024;
static int32_t g_sh = 768;
static uint32_t *g_backbuf = NULL;
static size_t g_backbuf_pages = 0;

static uint32_t g_wall_mode = WALL_MODE_SOLID;
static uint32_t g_desktop_color = COL_DESKTOP;
static uint32_t *g_wallbuf = NULL;
static size_t g_wallbuf_pages = 0;
static bool g_pending_wall_apply = false;

static bool g_ctx_open = false;
static int32_t g_ctx_x = 0;
static int32_t g_ctx_y = 0;
static int32_t g_ctx_hover = -1;

#define CAL_W 284
#define CAL_H 300
static bool g_cal_open = false;
static int32_t g_cal_year = 2026;
static int32_t g_cal_month = 1;
static int32_t g_cal_hover = 0; /* 1=prev, 2=next, 3=settings */

static struct gui_window g_wins[GUI_MAX_WINDOWS];
static uint32_t g_zorder[GUI_MAX_WINDOWS]; /* indices into g_wins, 0=bottom */
static uint32_t g_zcount = 0;
static uint32_t g_focused_id = 0;
static uint32_t g_next_win_id = 1;
static int32_t  g_cascade = 0;

static struct g_rect g_dirty[DIRTY_MAX];
static uint32_t g_dirty_count = 0;

static int32_t g_cur_x = 512;
static int32_t g_cur_y = 384;
static int32_t g_drawn_cur_x = 512;
static int32_t g_drawn_cur_y = 384;

static bool g_dragging = false;
static uint32_t g_drag_win_id = 0;
static int32_t g_drag_off_x = 0;
static int32_t g_drag_off_y = 0;
static uint32_t g_mouse_win_id = 0; /* window receiving mouse capture */

static bool g_start_open = false;
static int32_t g_menu_hover = -1;
static int32_t g_selected_icon = -1;
static int32_t g_last_icon_click = -1;
static uint64_t g_last_icon_ms = 0;
static uint64_t g_last_clock_key = UINT64_MAX;

/* Global shortcut state */
static bool g_alt_tab_active = false;
static uint32_t g_alt_tab_ids[GUI_MAX_WINDOWS];
static uint32_t g_alt_tab_count = 0;
static uint32_t g_alt_tab_sel = 0;
static bool g_super_down = false;
static bool g_super_tainted = false;

static bool g_had_windows = false;
static bool g_mem_checked = false;
static uint64_t g_base_pmm = 0;
static size_t g_base_heap_used = 0;
static size_t g_base_heap_free = 0;

static struct brunos_theme g_theme;

static uint32_t theme_luma_k(uint32_t c) {
    uint32_t r = (c >> 16) & 0xFFu;
    uint32_t g = (c >> 8) & 0xFFu;
    uint32_t b = c & 0xFFu;
    return (r * 299u + g * 587u + b * 114u) / 1000u;
}

static uint32_t theme_contrast_k(uint32_t bg) {
    return (theme_luma_k(bg) >= 145u) ? 0x000F172Au : 0x00FFFFFFu;
}

static uint32_t theme_blend_k(uint32_t a, uint32_t b, uint32_t pct_b) {
    if (pct_b > 100u) pct_b = 100u;
    uint32_t pct_a = 100u - pct_b;
    uint32_t ar = (a >> 16) & 0xFFu, ag = (a >> 8) & 0xFFu, ab = a & 0xFFu;
    uint32_t br = (b >> 16) & 0xFFu, bg = (b >> 8) & 0xFFu, bb = b & 0xFFu;
    uint32_t r = (ar * pct_a + br * pct_b) / 100u;
    uint32_t g = (ag * pct_a + bg * pct_b) / 100u;
    uint32_t bl = (ab * pct_a + bb * pct_b) / 100u;
    return (r << 16) | (g << 8) | bl;
}

static const char *theme_name_k(uint32_t id) {
    switch (id) {
    case THEME_ID_DARK:   return "Dark";
    case THEME_ID_LIGHT:  return "Light";
    case THEME_ID_LUNA:   return "Luna (XP)";
    case THEME_ID_CUSTOM: return "Custom";
    default:              return "Dark";
    }
}

static void theme_fill_preset_k(uint32_t id, struct brunos_theme *out) {
    memset(out, 0, sizeof(*out));
    out->id = id;
    out->flags = 0u;

    if (id == THEME_ID_LIGHT) {
        out->title_active    = 0x00E2E8F0u;
        out->title_inactive  = 0x00F1F5F9u;
        out->title_text      = 0x000F172Au;
        out->title_inact_fg  = 0x0064748Bu;
        out->border_active   = 0x000078D7u;
        out->border_inactive = 0x00CBD5E1u;
        out->close_bg        = 0x00E81123u;
        out->taskbar_bg      = 0x00E2E8F0u;
        out->taskbar_line    = 0x0094A3B8u;
        out->start_bg        = 0x000078D7u;
        out->start_open      = 0x00005A9Eu;
        out->start_text      = 0x00FFFFFFu;
        out->tab_active      = 0x00FFFFFFu;
        out->tab_inactive    = 0x00CBD5E1u;
        out->tab_minimized   = 0x00DCE3ECu;
        out->menu_bg         = 0x00F8FAFCu;
        out->menu_hover      = 0x000078D7u;
        out->menu_text       = 0x000F172Au;
        out->menu_muted      = 0x00475569u;
        out->win_bg          = 0x00F1F5F9u;
        out->panel_bg        = 0x00FFFFFFu;
        out->btn_bg          = 0x00E2E8F0u;
        out->btn_text        = 0x000F172Au;
        out->text_primary    = 0x000F172Au;
        out->text_muted      = 0x00475569u;
        out->accent          = 0x000078D7u;
        out->watermark_text  = 0x00FFFFFFu;
        out->desktop_default = 0x003B82C4u;
        return;
    }

    if (id == THEME_ID_LUNA) {
        out->flags           = THEME_FLAG_LUNA_BEVEL;
        out->title_active    = 0x000055E5u;
        out->title_inactive  = 0x007A96DFu;
        out->title_text      = 0x00FFFFFFu;
        out->title_inact_fg  = 0x00E8EEF9u;
        out->border_active   = 0x00003C74u;
        out->border_inactive = 0x007A96DFu;
        out->close_bg        = 0x00D84C29u;
        out->taskbar_bg      = 0x00245EDBu;
        out->taskbar_line    = 0x004F90FFu;
        out->start_bg        = 0x003D9A3Eu;
        out->start_open      = 0x002E7D32u;
        out->start_text      = 0x00FFFFFFu;
        out->tab_active      = 0x001D4AA8u;
        out->tab_inactive    = 0x003C7CF0u;
        out->tab_minimized   = 0x002E63C8u;
        out->menu_bg         = 0x00FFFFFFu;
        out->menu_hover      = 0x00316AC5u;
        out->menu_text       = 0x00111827u;
        out->menu_muted      = 0x0052525Bu;
        out->win_bg          = 0x00ECE9D8u;
        out->panel_bg        = 0x00FFFFFFu;
        out->btn_bg          = 0x00E3DEC6u;
        out->btn_text        = 0x00111827u;
        out->text_primary    = 0x00111827u;
        out->text_muted      = 0x0057534Eu;
        out->accent          = 0x00316AC5u;
        out->watermark_text  = 0x00F8FAFCu;
        out->desktop_default = 0x003A6EA5u;
        return;
    }

    if (id == THEME_ID_CUSTOM) {
        out->id              = THEME_ID_CUSTOM;
        out->title_active    = 0x005B21B6u;
        out->title_inactive  = 0x003B2F4Au;
        out->title_text      = 0x00FFFFFFu;
        out->title_inact_fg  = 0x00D8D0E4u;
        out->border_active   = 0x00A78BFAu;
        out->border_inactive = 0x00574968u;
        out->close_bg        = 0x00E11D48u;
        out->taskbar_bg      = 0x001A1326u;
        out->taskbar_line    = 0x003B2F4Au;
        out->start_bg        = 0x007C3AEDu;
        out->start_open      = 0x005B21B6u;
        out->start_text      = 0x00FFFFFFu;
        out->tab_active      = 0x003D2B5Eu;
        out->tab_inactive    = 0x00261D36u;
        out->tab_minimized   = 0x001E162Bu;
        out->menu_bg         = 0x001F172Du;
        out->menu_hover      = 0x007C3AEDu;
        out->menu_text       = 0x00F3E8FFu;
        out->menu_muted      = 0x00A78BFAu;
        out->win_bg          = 0x00241B35u;
        out->panel_bg        = 0x00181224u;
        out->btn_bg          = 0x0035284Eu;
        out->btn_text        = 0x00F3E8FFu;
        out->text_primary    = 0x00F5F3FFu;
        out->text_muted      = 0x00B8A8CFu;
        out->accent          = 0x00C084FCu;
        out->watermark_text  = 0x00E9D5FFu;
        out->desktop_default = 0x002E1065u;
        return;
    }

    out->id              = THEME_ID_DARK;
    out->title_active    = 0x000078D7u;
    out->title_inactive  = 0x00334155u;
    out->title_text      = 0x00FFFFFFu;
    out->title_inact_fg  = 0x00E2E8F0u;
    out->border_active   = 0x0000A4EFu;
    out->border_inactive = 0x00475569u;
    out->close_bg        = 0x00E81123u;
    out->taskbar_bg      = 0x000B1220u;
    out->taskbar_line    = 0x001E293Bu;
    out->start_bg        = 0x000078D7u;
    out->start_open      = 0x00005A9Eu;
    out->start_text      = 0x00FFFFFFu;
    out->tab_active      = 0x001E3A5Fu;
    out->tab_inactive    = 0x00151F30u;
    out->tab_minimized   = 0x000F172Au;
    out->menu_bg         = 0x00101A2Du;
    out->menu_hover      = 0x000078D7u;
    out->menu_text       = 0x00FFFFFFu;
    out->menu_muted      = 0x0094A3B8u;
    out->win_bg          = 0x001E293Bu;
    out->panel_bg        = 0x000F172Au;
    out->btn_bg          = 0x00263549u;
    out->btn_text        = 0x00FFFFFFu;
    out->text_primary    = 0x00E5E7EBu;
    out->text_muted      = 0x0094A3B8u;
    out->accent          = 0x0038BDF8u;
    out->watermark_text  = 0x00E2E8F0u;
    out->desktop_default = 0x000F2942u;
}

static void theme_normalize_custom_k(struct brunos_theme *t) {
    t->id              = THEME_ID_CUSTOM;
    t->flags           &= THEME_FLAG_LUNA_BEVEL;
    t->title_active    &= 0x00FFFFFFu;
    t->title_inactive  &= 0x00FFFFFFu;
    t->taskbar_bg      &= 0x00FFFFFFu;
    t->start_bg        &= 0x00FFFFFFu;
    t->menu_bg         &= 0x00FFFFFFu;
    t->win_bg          &= 0x00FFFFFFu;
    t->text_primary    &= 0x00FFFFFFu;
    t->border_active   &= 0x00FFFFFFu;
    t->accent          &= 0x00FFFFFFu;
    t->watermark_text  &= 0x00FFFFFFu;

    bool light_win  = (theme_luma_k(t->win_bg) >= 145u);
    bool light_tb   = (theme_luma_k(t->taskbar_bg) >= 145u);
    bool light_menu = (theme_luma_k(t->menu_bg) >= 145u);

    t->title_text      = theme_contrast_k(t->title_active);
    t->title_inact_fg  = theme_blend_k(t->title_inactive, theme_contrast_k(t->title_inactive), 75u);
    t->border_inactive = theme_blend_k(t->title_inactive, t->border_active, 25u);
    t->close_bg        = 0x00E11D48u;

    t->taskbar_line    = theme_blend_k(t->taskbar_bg, light_tb ? 0x00475569u : 0x00FFFFFFu, 22u);
    t->start_open      = theme_blend_k(t->start_bg, 0x00000000u, 22u);
    t->start_text      = theme_contrast_k(t->start_bg);
    t->tab_active      = theme_blend_k(t->taskbar_bg, t->accent, 30u);
    t->tab_inactive    = theme_blend_k(t->taskbar_bg, light_tb ? 0x00000000u : 0x00FFFFFFu, 10u);
    t->tab_minimized   = theme_blend_k(t->taskbar_bg, light_tb ? 0x00000000u : 0x00FFFFFFu, 4u);

    t->menu_hover      = t->accent;
    t->menu_text       = theme_contrast_k(t->menu_bg);
    t->menu_muted      = theme_blend_k(t->menu_bg, t->menu_text, 55u);

    t->panel_bg        = theme_blend_k(t->win_bg, light_win ? 0x00FFFFFFu : 0x00000000u, light_win ? 65u : 28u);
    t->btn_bg          = theme_blend_k(t->win_bg, light_win ? 0x00CBD5E1u : 0x00FFFFFFu, light_win ? 45u : 14u);
    t->btn_text        = theme_contrast_k(t->btn_bg);
    t->text_muted      = theme_blend_k(t->win_bg, t->text_primary, 60u);
    t->desktop_default = light_menu ? 0x003B82C4u : 0x000F2942u;
}

static const char *const g_menu_labels[START_MENU_ITEMS] = {
    "Terminal",
    "File Manager",
    "Text Editor",
    "About BrunOS",
    "DOOM",
    "Music Player",
    "Switch to brunsh",
    "Reboot",
    "Calculator",
    "Paint",
    "Task Manager",
    "Image Viewer",
    "Minesweeper",
    "Snake",
    "Theme Settings",
    "Control Panel"
};

static const uint32_t g_menu_swatches[START_MENU_ITEMS] = {
    0x004ADE80u, /* 0  Terminal */
    0x00F59E0Bu, /* 1  File Manager */
    0x0060A5FAu, /* 2  Text Editor */
    0x000078D7u, /* 3  About BrunOS */
    0x00DC2626u, /* 4  DOOM */
    0x0014B8A6u, /* 5  Music Player */
    0x006366F1u, /* 6  Switch to brunsh */
    0x00E81123u, /* 7  Reboot */
    0x0064748Bu, /* 8  Calculator */
    0x00A855F7u, /* 9  Paint */
    0x0022C55Eu, /* 10 Task Manager */
    0x000284C7u, /* 11 Image Viewer */
    0x00F97316u, /* 12 Minesweeper */
    0x0016A34Au, /* 13 Snake */
    0x00EC4899u, /* 14 Theme Settings */
    0x0038BDF8u  /* 15 Control Panel */
};

static const char *const g_icon_labels[DESKTOP_ICON_CNT] = {
    "Terminal",
    "Files",
    "Editor",
    "About",
    "DOOM",
    "Music",
    "Calc",
    "Paint",
    "TaskMgr",
    "Images",
    "Mines",
    "Snake"
};

static const char *const g_app_paths[DESKTOP_ICON_CNT] = {
    "/initrd/bin/terminal.elf",
    "/initrd/bin/filemgr.elf",
    "/initrd/bin/editor.elf",
    "/initrd/bin/about.elf",
    "/initrd/bin/doom_launcher.elf",
    "/initrd/bin/music.elf",
    "/initrd/bin/calc.elf",
    "/initrd/bin/paint.elf",
    "/initrd/bin/taskmgr.elf",
    "/initrd/bin/imgview.elf",
    "/initrd/bin/mines.elf",
    "/initrd/bin/snake.elf"
};

static inline uint64_t align_up_page(uint64_t v) {
    return (v + PAGE_SIZE - 1ULL) & ~(PAGE_SIZE - 1ULL);
}

static inline int32_t min_i32(int32_t a, int32_t b) { return (a < b) ? a : b; }
static inline int32_t max_i32(int32_t a, int32_t b) { return (a > b) ? a : b; }

static bool rect_intersect(struct g_rect a, struct g_rect b, struct g_rect *out) {
    int32_t x0 = max_i32(a.x, b.x);
    int32_t y0 = max_i32(a.y, b.y);
    int32_t x1 = min_i32(a.x + a.w, b.x + b.w);
    int32_t y1 = min_i32(a.y + a.h, b.y + b.h);
    if (x1 <= x0 || y1 <= y0) {
        return false;
    }
    out->x = x0;
    out->y = y0;
    out->w = x1 - x0;
    out->h = y1 - y0;
    return true;
}

static struct g_rect rect_union(struct g_rect a, struct g_rect b) {
    int32_t x0 = min_i32(a.x, b.x);
    int32_t y0 = min_i32(a.y, b.y);
    int32_t x1 = max_i32(a.x + a.w, b.x + b.w);
    int32_t y1 = max_i32(a.y + a.h, b.y + b.h);
    return (struct g_rect){ x0, y0, x1 - x0, y1 - y0 };
}

static bool point_in_rect(int32_t px, int32_t py, struct g_rect r) {
    return px >= r.x && px < r.x + r.w && py >= r.y && py < r.y + r.h;
}

static struct g_rect win_frame_rect(const struct gui_window *w) {
    return (struct g_rect){
        w->x, w->y,
        (int32_t)w->w + WIN_BORDER * 2,
        (int32_t)w->h + TITLEBAR_H + WIN_BORDER * 2
    };
}

static struct g_rect win_client_rect(const struct gui_window *w) {
    return (struct g_rect){
        w->x + WIN_BORDER, w->y + WIN_BORDER + TITLEBAR_H,
        (int32_t)w->w, (int32_t)w->h
    };
}

static struct g_rect win_title_rect(const struct gui_window *w) {
    return (struct g_rect){
        w->x + WIN_BORDER, w->y + WIN_BORDER,
        (int32_t)w->w, TITLEBAR_H
    };
}

static struct g_rect win_close_btn_rect(const struct gui_window *w) {
    struct g_rect tr = win_title_rect(w);
    return (struct g_rect){ tr.x + tr.w - TITLE_BTN_W, tr.y, TITLE_BTN_W, TITLEBAR_H };
}

static struct g_rect win_min_btn_rect(const struct gui_window *w) {
    struct g_rect tr = win_title_rect(w);
    return (struct g_rect){ tr.x + tr.w - TITLE_BTN_W * 2, tr.y, TITLE_BTN_W, TITLEBAR_H };
}

static struct g_rect start_btn_rect(void) {
    return (struct g_rect){ 0, g_sh - TASKBAR_H, START_BTN_W, TASKBAR_H };
}

static struct g_rect start_menu_rect(void) {
    return (struct g_rect){ 0, g_sh - TASKBAR_H - START_MENU_H, START_MENU_W, START_MENU_H };
}

static struct g_rect clock_rect(void) {
    return (struct g_rect){ g_sw - CLOCK_W, g_sh - TASKBAR_H, CLOCK_W, TASKBAR_H };
}

static struct g_rect layout_badge_rect(void) {
    return (struct g_rect){ g_sw - CLOCK_W - LAYOUT_BADGE_W, g_sh - TASKBAR_H, LAYOUT_BADGE_W, TASKBAR_H };
}

static void damage_locked(int32_t x, int32_t y, int32_t w, int32_t h) {
    struct g_rect screen = { 0, 0, g_sw, g_sh };
    struct g_rect r;
    if (!rect_intersect((struct g_rect){ x, y, w, h }, screen, &r)) {
        return;
    }

    for (uint32_t i = 0; i < g_dirty_count; i++) {
        struct g_rect ov;
        if (rect_intersect(g_dirty[i], r, &ov)) {
            struct g_rect u = rect_union(g_dirty[i], r);
            int64_t area_u = (int64_t)u.w * u.h;
            int64_t area_s = (int64_t)g_dirty[i].w * g_dirty[i].h + (int64_t)r.w * r.h;
            if (area_u <= area_s + 2048) {
                g_dirty[i] = u;
                return;
            }
        }
    }

    if (g_dirty_count < DIRTY_MAX) {
        g_dirty[g_dirty_count++] = r;
    } else {
        g_dirty[0] = rect_union(g_dirty[0], r);
    }
}

static void damage_rect_locked(struct g_rect r) {
    damage_locked(r.x, r.y, r.w, r.h);
}

static struct gui_window *find_win_by_id_locked(uint32_t id) {
    if (id == 0) return NULL;
    for (uint32_t i = 0; i < GUI_MAX_WINDOWS; i++) {
        if (g_wins[i].used && g_wins[i].id == id) {
            return &g_wins[i];
        }
    }
    return NULL;
}

static void win_push_event_locked(struct gui_window *w, const struct win_event *ev) {
    if (w == NULL) return;
    uint32_t next = (w->ev_head + 1u) & EV_QUEUE_MASK;
    if (next == w->ev_tail) {
        return;
    }
    w->events[w->ev_head] = *ev;
    w->ev_head = next;
}

static void set_focus_locked(uint32_t new_id) {
    if (g_focused_id == new_id) {
        return;
    }
    struct gui_window *old_w = find_win_by_id_locked(g_focused_id);
    if (old_w != NULL) {
        struct win_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = WIN_EV_FOCUS_OUT;
        win_push_event_locked(old_w, &ev);
        damage_rect_locked(win_frame_rect(old_w));
    }
    g_focused_id = new_id;
    struct gui_window *new_w = find_win_by_id_locked(new_id);
    if (new_w != NULL) {
        struct win_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = WIN_EV_FOCUS_IN;
        win_push_event_locked(new_w, &ev);
        damage_rect_locked(win_frame_rect(new_w));
    }
    damage_locked(0, g_sh - TASKBAR_H, g_sw, TASKBAR_H);
}

static void raise_win_locked(struct gui_window *w) {
    uint32_t idx = (uint32_t)(w - g_wins);
    int pos = -1;
    for (uint32_t i = 0; i < g_zcount; i++) {
        if (g_zorder[i] == idx) {
            pos = (int)i;
            break;
        }
    }
    if (pos >= 0 && (uint32_t)pos + 1u < g_zcount) {
        for (uint32_t i = (uint32_t)pos; i + 1u < g_zcount; i++) {
            g_zorder[i] = g_zorder[i + 1u];
        }
        g_zorder[g_zcount - 1u] = idx;
    }
    w->minimized = false;
    damage_rect_locked(win_frame_rect(w));
    set_focus_locked(w->id);
}

static void pick_next_focus_locked(void) {
    for (int i = (int)g_zcount - 1; i >= 0; i--) {
        struct gui_window *w = &g_wins[g_zorder[i]];
        if (w->used && !w->minimized) {
            set_focus_locked(w->id);
            return;
        }
    }
    set_focus_locked(0);
}

/* =========================================================================
 * Backbuffer Clipped Drawing Primitives
 * ========================================================================= */
static void bb_fill_rect(struct g_rect r, uint32_t color, struct g_rect clip) {
    struct g_rect cr;
    if (!rect_intersect(r, clip, &cr)) {
        return;
    }
    uint64_t pair = (uint64_t)color | ((uint64_t)color << 32);
    size_t q = (size_t)cr.w >> 1;
    int odd = cr.w & 1;
    for (int32_t y = cr.y; y < cr.y + cr.h; y++) {
        uint32_t *row = g_backbuf + (int64_t)y * g_sw + cr.x;
        if (q > 0) {
            uint64_t *d = (uint64_t *)row;
            size_t cnt = q;
            __asm__ volatile("rep stosq"
                             : "+D"(d), "+c"(cnt)
                             : "a"(pair)
                             : "memory");
        }
        if (odd) {
            row[cr.w - 1] = color;
        }
    }
}

static void bb_draw_char(int32_t x, int32_t y, char c, uint32_t fg, struct g_rect clip) {
    const uint8_t *glyph = font8x16_glyph(c);
    for (int32_t row = 0; row < FONT_HEIGHT; row++) {
        int32_t py = y + row;
        if (py < clip.y || py >= clip.y + clip.h) continue;
        uint8_t bits = glyph[row];
        uint32_t *line = g_backbuf + (int64_t)py * g_sw;
        for (int32_t col = 0; col < FONT_WIDTH; col++) {
            if (bits & (0x80u >> col)) {
                int32_t px = x + col;
                if (px >= clip.x && px < clip.x + clip.w) {
                    line[px] = fg;
                }
            }
        }
    }
}

static void bb_draw_text(int32_t x, int32_t y, const char *s, uint32_t fg, struct g_rect clip) {
    int32_t cx = x;
    while (*s != '\0') {
        if (cx >= clip.x + clip.w) break;
        if (cx + FONT_WIDTH > clip.x) {
            bb_draw_char(cx, y, *s, fg, clip);
        }
        cx += FONT_WIDTH;
        s++;
    }
}

static void bb_draw_logo(int32_t lx, int32_t ly, int32_t s, struct g_rect clip) {
    static const uint32_t row_cols[BRUNOS_LOGO_H] = {
        COL_LOGO_0, COL_LOGO_1, COL_LOGO_2, COL_LOGO_3, COL_LOGO_4
    };
    for (int r = 0; r < BRUNOS_LOGO_H; r++) {
        const char *row = BRUNOS_LOGO_B[r];
        for (int c = 0; c < BRUNOS_LOGO_W; c++) {
            if (row[c] == '#') {
                bb_fill_rect((struct g_rect){ lx + c * s, ly + r * s, s, s },
                             row_cols[r], clip);
            }
        }
    }
}

static struct g_rect desktop_icon_rect(int idx) {
    int usable_h = g_sh - TASKBAR_H - DESKTOP_ICON_Y0 - 8;
    int per_col = usable_h / DESKTOP_ICON_STEP;
    if (per_col < 1) per_col = 1;
    if (per_col > 6) per_col = 6; /* Keep col 0 identical at 800x600 & 1024x768 */
    int col = idx / per_col;
    int row = idx % per_col;
    return (struct g_rect){
        DESKTOP_ICON_X + col * (DESKTOP_ICON_W + 14),
        DESKTOP_ICON_Y0 + row * DESKTOP_ICON_STEP,
        DESKTOP_ICON_W,
        DESKTOP_ICON_H
    };
}

static struct g_rect ctx_menu_rect(void) {
    return (struct g_rect){ g_ctx_x, g_ctx_y, CTX_MENU_W, CTX_MENU_H };
}

static void bb_draw_ctx_menu(struct g_rect clip) {
    if (!g_ctx_open) return;
    static const char *const ctx_labels[CTX_MENU_ITEMS] = {
        "Theme Settings",
        "Control Panel"
    };
    struct g_rect mr = ctx_menu_rect();
    struct g_rect mv;
    if (!rect_intersect(mr, clip, &mv)) return;
    bb_fill_rect(mr, g_theme.menu_bg, clip);
    bb_fill_rect((struct g_rect){ mr.x, mr.y, mr.w, 1 }, g_theme.border_active, clip);
    bb_fill_rect((struct g_rect){ mr.x, mr.y + mr.h - 1, mr.w, 1 }, g_theme.border_active, clip);
    bb_fill_rect((struct g_rect){ mr.x, mr.y, 1, mr.h }, g_theme.border_active, clip);
    bb_fill_rect((struct g_rect){ mr.x + mr.w - 1, mr.y, 1, mr.h }, g_theme.border_active, clip);
    for (int i = 0; i < CTX_MENU_ITEMS; i++) {
        struct g_rect ir = { mr.x + 2, mr.y + 2 + i * CTX_MENU_ITEM_H, mr.w - 4, CTX_MENU_ITEM_H };
        uint32_t fg = g_theme.menu_text;
        if (g_ctx_hover == i) {
            bb_fill_rect(ir, g_theme.menu_hover, clip);
            fg = theme_contrast_k(g_theme.menu_hover);
        }
        bb_draw_text(mr.x + 12, ir.y + 7, ctx_labels[i], fg, clip);
    }
}

static void bb_draw_desktop_icon(int idx, struct g_rect clip) {
    struct g_rect r = desktop_icon_rect(idx);
    struct g_rect iv;
    if (!rect_intersect(r, clip, &iv)) {
        return;
    }

    if (idx == g_selected_icon) {
        bb_fill_rect(r, theme_blend_k(g_desktop_color, g_theme.accent, 35u), clip);
        bb_fill_rect((struct g_rect){ r.x, r.y, r.w, 1 }, g_theme.border_active, clip);
        bb_fill_rect((struct g_rect){ r.x, r.y + r.h - 1, r.w, 1 }, g_theme.border_active, clip);
        bb_fill_rect((struct g_rect){ r.x, r.y, 1, r.h }, g_theme.border_active, clip);
        bb_fill_rect((struct g_rect){ r.x + r.w - 1, r.y, 1, r.h }, g_theme.border_active, clip);
    }

    /* Original crisp 36x36 flat vector-style icons */
    int32_t ix = r.x + 18;
    int32_t iy = r.y + 8;
    if (idx == 0) {
        /* Terminal icon: dark slate screen + bright ">_" */
        bb_fill_rect((struct g_rect){ ix, iy, 36, 32 }, 0x000B1220u, clip);
        bb_fill_rect((struct g_rect){ ix, iy, 36, 6 }, 0x000078D7u, clip);
        bb_draw_text(ix + 6, iy + 12, ">_", 0x004ADE80u, clip);
    } else if (idx == 1) {
        /* Files icon: flat amber folder */
        bb_fill_rect((struct g_rect){ ix, iy + 2, 16, 6 }, 0x00FBBF24u, clip);
        bb_fill_rect((struct g_rect){ ix, iy + 7, 36, 25 }, 0x00F59E0Bu, clip);
        bb_fill_rect((struct g_rect){ ix + 2, iy + 11, 32, 3 }, 0x00FDE68Au, clip);
    } else if (idx == 2) {
        /* Editor icon: crisp white document with blue header & lines */
        bb_fill_rect((struct g_rect){ ix + 3, iy, 30, 34 }, 0x00E5E7EBu, clip);
        bb_fill_rect((struct g_rect){ ix + 3, iy, 30, 7 }, 0x000078D7u, clip);
        bb_fill_rect((struct g_rect){ ix + 8, iy + 13, 20, 2 }, 0x00475569u, clip);
        bb_fill_rect((struct g_rect){ ix + 8, iy + 19, 16, 2 }, 0x00475569u, clip);
        bb_fill_rect((struct g_rect){ ix + 8, iy + 25, 20, 2 }, 0x00475569u, clip);
    } else if (idx == 3) {
        /* About icon: flat blue tile with original BrunOS block "B" logo */
        bb_fill_rect((struct g_rect){ ix + 1, iy,     34, 34 }, 0x000078D7u, clip);
        bb_fill_rect((struct g_rect){ ix + 1, iy,     34, 2  }, 0x0038BDF8u, clip);
        for (int r = 0; r < BRUNOS_LOGO_H; r++) {
            const char *row = BRUNOS_LOGO_B[r];
            for (int c = 0; c < BRUNOS_LOGO_W; c++) {
                if (row[c] == '#') {
                    bb_fill_rect((struct g_rect){ ix + 6 + c * 3, iy + 10 + r * 3, 3, 3 },
                                 COL_WHITE, clip);
                }
            }
        }
    } else if (idx == 4) {
        /* DOOM icon: flat crimson shield with stylized amber visor/skull */
        bb_fill_rect((struct g_rect){ ix + 1,  iy,      34, 34 }, 0x00991B1Bu, clip);
        bb_fill_rect((struct g_rect){ ix + 3,  iy + 2,  30, 30 }, 0x00DC2626u, clip);
        bb_fill_rect((struct g_rect){ ix + 6,  iy + 6,  24, 10 }, 0x00FBBF24u, clip);
        bb_fill_rect((struct g_rect){ ix + 9,  iy + 9,  6,  4  }, 0x00111827u, clip);
        bb_fill_rect((struct g_rect){ ix + 21, iy + 9,  6,  4  }, 0x00111827u, clip);
        bb_fill_rect((struct g_rect){ ix + 11, iy + 19, 14, 9  }, 0x00111827u, clip);
        bb_fill_rect((struct g_rect){ ix + 14, iy + 22, 8,  4  }, 0x00F59E0Bu, clip);
    } else if (idx == 5) {
        /* Music Player icon: teal badge with crisp white beamed eighth notes */
        bb_fill_rect((struct g_rect){ ix + 1,  iy,      34, 34 }, 0x000F766Eu, clip);
        bb_fill_rect((struct g_rect){ ix + 3,  iy + 2,  30, 30 }, 0x0014B8A6u, clip);
        bb_fill_rect((struct g_rect){ ix + 13, iy + 7,  14, 4  }, COL_WHITE, clip);
        bb_fill_rect((struct g_rect){ ix + 13, iy + 10, 3,  16 }, COL_WHITE, clip);
        bb_fill_rect((struct g_rect){ ix + 24, iy + 10, 3,  14 }, COL_WHITE, clip);
        bb_fill_rect((struct g_rect){ ix + 8,  iy + 22, 8,  6  }, COL_WHITE, clip);
        bb_fill_rect((struct g_rect){ ix + 19, iy + 20, 8,  6  }, COL_WHITE, clip);
    } else if (idx == 6) {
        /* Calculator icon: slate body with blue display and 3x2 keypad dots */
        bb_fill_rect((struct g_rect){ ix + 3,  iy,      30, 34 }, 0x00334155u, clip);
        bb_fill_rect((struct g_rect){ ix + 6,  iy + 4,  24, 9  }, 0x0038BDF8u, clip);
        for (int r = 0; r < 2; r++) {
            for (int c = 0; c < 3; c++) {
                bb_fill_rect((struct g_rect){ ix + 7 + c * 8, iy + 17 + r * 7, 6, 5 },
                             (c == 2 && r == 1) ? 0x000078D7u : COL_WHITE, clip);
            }
        }
    } else if (idx == 7) {
        /* Paint icon: white canvas with colorful swatch dots & diagonal brush */
        bb_fill_rect((struct g_rect){ ix + 1,  iy + 2,  34, 30 }, 0x00E5E7EBu, clip);
        bb_fill_rect((struct g_rect){ ix + 1,  iy + 2,  34, 5  }, 0x000078D7u, clip);
        bb_fill_rect((struct g_rect){ ix + 5,  iy + 11, 8,  8  }, 0x00EF4444u, clip);
        bb_fill_rect((struct g_rect){ ix + 15, iy + 11, 8,  8  }, 0x00F59E0Bu, clip);
        bb_fill_rect((struct g_rect){ ix + 25, iy + 11, 6,  8  }, 0x0022C55Eu, clip);
        bb_fill_rect((struct g_rect){ ix + 5,  iy + 21, 14, 7  }, 0x003B82F6u, clip);
        bb_fill_rect((struct g_rect){ ix + 22, iy + 21, 9,  7  }, 0x00A855F7u, clip);
    } else if (idx == 8) {
        /* Task Manager icon: dark monitor with live green bar chart */
        bb_fill_rect((struct g_rect){ ix + 1,  iy + 2,  34, 30 }, 0x000F172Au, clip);
        bb_fill_rect((struct g_rect){ ix + 1,  iy + 2,  34, 5  }, 0x0038BDF8u, clip);
        bb_fill_rect((struct g_rect){ ix + 5,  iy + 20, 6,  8  }, 0x0022C55Eu, clip);
        bb_fill_rect((struct g_rect){ ix + 14, iy + 13, 6,  15 }, 0x004ADE80u, clip);
        bb_fill_rect((struct g_rect){ ix + 23, iy + 16, 6,  12 }, 0x0038BDF8u, clip);
    } else if (idx == 9) {
        /* Image Viewer icon: sky frame with sun and flat mountains */
        bb_fill_rect((struct g_rect){ ix + 1,  iy + 2,  34, 30 }, 0x000284C7u, clip);
        bb_fill_rect((struct g_rect){ ix + 3,  iy + 4,  30, 26 }, 0x0038BDF8u, clip);
        bb_fill_rect((struct g_rect){ ix + 22, iy + 8,  7,  7  }, 0x00FDE047u, clip);
        bb_fill_rect((struct g_rect){ ix + 3,  iy + 21, 30, 9  }, 0x0015803Du, clip);
        bb_fill_rect((struct g_rect){ ix + 7,  iy + 17, 10, 5  }, 0x0016A34Au, clip);
        bb_fill_rect((struct g_rect){ ix + 18, iy + 15, 10, 7  }, 0x0014532Du, clip);
    } else if (idx == 10) {
        /* Minesweeper icon: slate tile with crisp red warning flag */
        bb_fill_rect((struct g_rect){ ix + 2,  iy + 1,  32, 32 }, 0x00475569u, clip);
        bb_fill_rect((struct g_rect){ ix + 4,  iy + 3,  28, 28 }, 0x00CBD5E1u, clip);
        bb_fill_rect((struct g_rect){ ix + 17, iy + 7,  3,  19 }, 0x000F172Au, clip);
        bb_fill_rect((struct g_rect){ ix + 11, iy + 24, 15, 3  }, 0x000F172Au, clip);
        bb_fill_rect((struct g_rect){ ix + 9,  iy + 7,  9,  9  }, 0x00DC2626u, clip);
        bb_fill_rect((struct g_rect){ ix + 7,  iy + 9,  3,  5  }, 0x00DC2626u, clip);
    } else if (idx == 11) {
        /* Snake icon: dark field with green snake body and red apple */
        bb_fill_rect((struct g_rect){ ix + 1,  iy + 1,  34, 32 }, 0x000F172Au, clip);
        bb_fill_rect((struct g_rect){ ix + 5,  iy + 21, 14, 6  }, 0x0016A34Au, clip);
        bb_fill_rect((struct g_rect){ ix + 13, iy + 9,  6,  12 }, 0x0022C55Eu, clip);
        bb_fill_rect((struct g_rect){ ix + 19, iy + 9,  7,  6  }, 0x004ADE80u, clip);
        bb_fill_rect((struct g_rect){ ix + 24, iy + 10, 2,  2  }, 0x000F172Au, clip);
        bb_fill_rect((struct g_rect){ ix + 24, iy + 21, 6,  6  }, 0x00EF4444u, clip);
    }

    const char *lbl = g_icon_labels[idx];
    int32_t lw = (int32_t)strlen(lbl) * FONT_WIDTH;
    int32_t lx = r.x + (r.w - lw) / 2;
    uint32_t lbl_fg = (g_wall_mode == WALL_MODE_IMAGE && g_wallbuf != NULL)
        ? COL_WHITE : theme_contrast_k(g_desktop_color);
    if (lbl_fg == 0x00FFFFFFu) {
        bb_draw_text(lx + 1, r.y + 49, lbl, 0x00000000u, clip);
    }
    bb_draw_text(lx, r.y + 48, lbl, lbl_fg, clip);
}

static void bb_draw_desktop(struct g_rect clip) {
    if (g_wall_mode == WALL_MODE_IMAGE && g_wallbuf != NULL) {
        size_t row_bytes = (size_t)clip.w * 4u;
        for (int32_t r = 0; r < clip.h; r++) {
            uint32_t *dst = g_backbuf + (int64_t)(clip.y + r) * g_sw + clip.x;
            const uint32_t *src = g_wallbuf + (int64_t)(clip.y + r) * g_sw + clip.x;
            memcpy(dst, src, row_bytes);
        }
    } else {
        bb_fill_rect(clip, g_desktop_color, clip);
        /* Subtle geometric corner accent on solid wallpaper. */
        int32_t bx = g_sw - 140;
        int32_t by = g_sh - TASKBAR_H - 44;
        bb_draw_logo(bx, by, 4, clip);
        uint32_t wm_fg = g_theme.watermark_text;
        uint32_t wm_sh = (theme_luma_k(wm_fg) >= 128u) ? 0x00000000u : 0x00FFFFFFu;
        bb_draw_text(bx + 43, by + 4, "BrunOS", wm_sh, clip);
        bb_draw_text(bx + 42, by + 3, "BrunOS", wm_fg, clip);
    }
    for (int i = 0; i < DESKTOP_ICON_CNT; i++) {
        bb_draw_desktop_icon(i, clip);
    }

    if (!g_disk_mounted || g_safe_mode) {
        const char *badge = g_safe_mode
            ? "SAFE MODE (RAM only, no disk, no audio)"
            : "RAM-only mode (no BRUNOS64 disk)";
        int32_t bw = (int32_t)strlen(badge) * FONT_WIDTH + 20;
        struct g_rect br = { g_sw - bw - 14, 14, bw, 26 };
        struct g_rect bv;
        if (rect_intersect(br, clip, &bv)) {
            uint32_t bg = g_safe_mode ? 0x007C2D12u : 0x001E293Bu;
            uint32_t bd = g_safe_mode ? 0x00F59E0Bu : 0x0038BDF8u;
            bb_fill_rect(br, bg, clip);
            bb_fill_rect((struct g_rect){ br.x, br.y, br.w, 1 }, bd, clip);
            bb_fill_rect((struct g_rect){ br.x, br.y + br.h - 1, br.w, 1 }, bd, clip);
            bb_fill_rect((struct g_rect){ br.x, br.y, 1, br.h }, bd, clip);
            bb_fill_rect((struct g_rect){ br.x + br.w - 1, br.y, 1, br.h }, bd, clip);
            bb_draw_text(br.x + 10, br.y + 5, badge, COL_WHITE, clip);
        }
    }
}

static void bb_draw_window(const struct gui_window *w, struct g_rect clip) {
    struct g_rect frame = win_frame_rect(w);
    struct g_rect fv;
    if (!rect_intersect(frame, clip, &fv)) {
        return;
    }

    bool focused = (w->id == g_focused_id);
    uint32_t border_col = focused ? g_theme.border_active : g_theme.border_inactive;
    uint32_t title_col  = focused ? g_theme.title_active : g_theme.title_inactive;
    uint32_t title_fg   = focused ? g_theme.title_text : g_theme.title_inact_fg;

    /* 1px border */
    bb_fill_rect((struct g_rect){ frame.x, frame.y, frame.w, WIN_BORDER }, border_col, clip);
    bb_fill_rect((struct g_rect){ frame.x, frame.y + frame.h - WIN_BORDER, frame.w, WIN_BORDER }, border_col, clip);
    bb_fill_rect((struct g_rect){ frame.x, frame.y, WIN_BORDER, frame.h }, border_col, clip);
    bb_fill_rect((struct g_rect){ frame.x + frame.w - WIN_BORDER, frame.y, WIN_BORDER, frame.h }, border_col, clip);

    /* Titlebar */
    struct g_rect tr = win_title_rect(w);
    bb_fill_rect(tr, title_col, clip);
    if (g_theme.flags & THEME_FLAG_LUNA_BEVEL) {
        uint32_t hi = focused ? 0x003B8CFFu : 0x009BB4ECu;
        bb_fill_rect((struct g_rect){ tr.x, tr.y, tr.w, 2 }, hi, clip);
        bb_fill_rect((struct g_rect){ tr.x, tr.y + tr.h - 1, tr.w, 1 }, 0x00003C74u, clip);
    }

    struct g_rect title_clip = tr;
    if (title_clip.w > TITLE_BTN_W * 2 + 12) {
        title_clip.w -= TITLE_BTN_W * 2 + 12;
    }
    struct g_rect tc;
    if (rect_intersect(title_clip, clip, &tc)) {
        bb_draw_text(tr.x + 10, tr.y + 6, w->title, title_fg, tc);
    }

    /* Minimize (-) and Close (X) buttons */
    struct g_rect mb = win_min_btn_rect(w);
    bb_fill_rect((struct g_rect){ mb.x + 8, mb.y + 18, 10, 2 }, title_fg, clip);

    struct g_rect cb = win_close_btn_rect(w);
    if (w->close_requested) {
        bb_fill_rect(cb, g_theme.close_bg, clip);
    } else if (focused) {
        bb_fill_rect(cb, g_theme.close_bg, clip);
    }
    uint32_t cb_fg = (w->close_requested || focused) ? theme_contrast_k(g_theme.close_bg) : title_fg;
    bb_draw_text(cb.x + 9, cb.y + 6, "X", cb_fg, clip);

    /* Client pixel buffer blit */
    struct g_rect cr = win_client_rect(w);
    struct g_rect cc;
    if (rect_intersect(cr, clip, &cc) && w->kbuf != NULL) {
        int32_t src_x0 = cc.x - cr.x;
        int32_t src_y0 = cc.y - cr.y;
        size_t row_bytes = (size_t)cc.w * 4u;
        for (int32_t r = 0; r < cc.h; r++) {
            uint32_t *dst = g_backbuf + (int64_t)(cc.y + r) * g_sw + cc.x;
            const uint32_t *src = w->kbuf + (int64_t)(src_y0 + r) * (int32_t)w->w + src_x0;
            memcpy(dst, src, row_bytes);
        }
    }
}

static void bb_draw_taskbar(struct g_rect clip) {
    struct g_rect tb = { 0, g_sh - TASKBAR_H, g_sw, TASKBAR_H };
    struct g_rect tv;
    if (!rect_intersect(tb, clip, &tv)) {
        return;
    }

    bb_fill_rect(tb, g_theme.taskbar_bg, clip);
    if (g_theme.flags & THEME_FLAG_LUNA_BEVEL) {
        bb_fill_rect((struct g_rect){ 0, tb.y, g_sw, 2 }, 0x004F90FFu, clip);
    } else {
        bb_fill_rect((struct g_rect){ 0, tb.y, g_sw, 1 }, g_theme.taskbar_line, clip);
    }

    /* Start button */
    struct g_rect sb = start_btn_rect();
    uint32_t sbg = g_start_open ? g_theme.start_open : g_theme.start_bg;
    bb_fill_rect(sb, sbg, clip);
    if (g_theme.flags & THEME_FLAG_LUNA_BEVEL) {
        bb_fill_rect((struct g_rect){ sb.x, sb.y, sb.w, 2 }, 0x0066C76Bu, clip);
    }
    bb_draw_logo(9, tb.y + 12, 3, clip);
    bb_draw_text(38, tb.y + 11, "Start", g_theme.start_text, clip);

    /* Layout badge + Clock on the right */
    uint32_t tb_fg = theme_contrast_k(g_theme.taskbar_bg);
    uint32_t tb_muted = theme_blend_k(g_theme.taskbar_bg, tb_fg, 65u);
    struct g_rect lb = layout_badge_rect();
    bb_draw_text(lb.x + 8, tb.y + 11, kbd_layout_name(kbd_get_layout()), tb_muted, clip);

    struct brunos_time_info ti;
    rtc_get_info(&ti);
    char tbuf[16];
    char dbuf[16];
    ksnprintf(tbuf, sizeof(tbuf), "%02u:%02u:%02u", ti.hour, ti.minute, ti.second);
    ksnprintf(dbuf, sizeof(dbuf), "%02u/%02u/%04u", ti.day, ti.month, ti.year);
    struct g_rect ck = clock_rect();
    bb_draw_text(ck.x + 16, tb.y + 3,  tbuf, tb_fg, clip);
    bb_draw_text(ck.x + 8,  tb.y + 20, dbuf, tb_muted, clip);

    /* Window tabs */
    int32_t tx = START_BTN_W + 6;
    int32_t max_tx = lb.x - 6;
    uint32_t count = 0;
    for (uint32_t i = 0; i < GUI_MAX_WINDOWS; i++) {
        if (g_wins[i].used) count++;
    }
    if (count == 0 || max_tx <= tx) {
        return;
    }
    int32_t avail = max_tx - tx;
    int32_t tab_w = avail / (int32_t)count;
    if (tab_w > 170) tab_w = 170;
    if (tab_w < 60) tab_w = 60;

    for (uint32_t i = 0; i < GUI_MAX_WINDOWS; i++) {
        const struct gui_window *w = &g_wins[i];
        if (!w->used) continue;
        if (tx + 24 > max_tx) break;
        int32_t rw = min_i32(tab_w - 4, max_tx - tx);
        struct g_rect tab = { tx, tb.y + 4, rw, TASKBAR_H - 8 };
        bool active = (w->id == g_focused_id && !w->minimized);
        uint32_t bg = active ? g_theme.tab_active : (w->minimized ? g_theme.tab_minimized : g_theme.tab_inactive);
        bb_fill_rect(tab, bg, clip);
        if (active) {
            bb_fill_rect((struct g_rect){ tab.x, tab.y + tab.h - 2, tab.w, 2 }, g_theme.border_active, clip);
        }
        uint32_t tab_fg = theme_contrast_k(bg);
        if (w->minimized) {
            tab_fg = theme_blend_k(bg, tab_fg, 70u);
        }
        struct g_rect tclip = { tab.x + 8, tab.y, max_i32(0, tab.w - 14), tab.h };
        struct g_rect tc;
        if (rect_intersect(tclip, clip, &tc)) {
            bb_draw_text(tab.x + 8, tab.y + 7, w->title, tab_fg, tc);
        }
        tx += tab_w;
    }
}

static struct g_rect start_menu_item_rect(struct g_rect mr, int idx) {
    int col = idx / START_MENU_ROWS;
    int row = idx % START_MENU_ROWS;
    return (struct g_rect){
        mr.x + 2 + col * START_MENU_COL_W,
        mr.y + 6 + row * START_MENU_ITEM_H,
        START_MENU_COL_W - 2,
        START_MENU_ITEM_H - 2
    };
}

static int start_menu_hit_item(struct g_rect mr, int32_t mx, int32_t my) {
    int32_t rx = mx - (mr.x + 2);
    int32_t ry = my - (mr.y + 6);
    if (rx < 0 || ry < 0) return -1;
    int col = rx / START_MENU_COL_W;
    int row = ry / START_MENU_ITEM_H;
    if (col < 0 || col > 1 || row < 0 || row >= START_MENU_ROWS) return -1;
    int idx = col * START_MENU_ROWS + row;
    return (idx >= 0 && idx < START_MENU_ITEMS) ? idx : -1;
}

static void bb_draw_start_menu(struct g_rect clip) {
    if (!g_start_open) return;
    struct g_rect mr = start_menu_rect();
    struct g_rect mv;
    if (!rect_intersect(mr, clip, &mv)) {
        return;
    }
    bb_fill_rect(mr, g_theme.menu_bg, clip);
    bb_fill_rect((struct g_rect){ mr.x, mr.y, mr.w, 1 }, g_theme.border_active, clip);
    bb_fill_rect((struct g_rect){ mr.x + mr.w - 1, mr.y, 1, mr.h }, g_theme.border_active, clip);
    bb_fill_rect((struct g_rect){ mr.x, mr.y, 1, mr.h }, g_theme.border_active, clip);
    /* Subtle column divider */
    bb_fill_rect((struct g_rect){ mr.x + START_MENU_COL_W + 1, mr.y + 8, 1, mr.h - 16 },
                 theme_blend_k(g_theme.menu_bg, g_theme.menu_text, 20u), clip);

    for (int i = 0; i < START_MENU_ITEMS; i++) {
        struct g_rect ir = start_menu_item_rect(mr, i);
        uint32_t fg = g_theme.menu_text;
        if (i == g_menu_hover) {
            bb_fill_rect(ir, g_theme.menu_hover, clip);
            fg = theme_contrast_k(g_theme.menu_hover);
        }
        uint32_t dot_col = g_menu_swatches[i];
        bb_fill_rect((struct g_rect){ ir.x + 12, ir.y + 11, 10, 10 }, dot_col, clip);
        bb_draw_text(ir.x + 32, ir.y + 9, g_menu_labels[i], fg, clip);
    }
}

static struct g_rect alt_tab_rect(void) {
    int32_t rows = (int32_t)((g_alt_tab_count > 0) ? g_alt_tab_count : 1u);
    if (rows > 10) rows = 10;
    int32_t w = 360;
    if (w > g_sw - 40) w = g_sw - 40;
    int32_t h = 38 + rows * 30 + 12;
    return (struct g_rect){ (g_sw - w) / 2, (g_sh - TASKBAR_H - h) / 2, w, h };
}

static void bb_draw_alt_tab_overlay(struct g_rect clip) {
    if (!g_alt_tab_active || g_alt_tab_count == 0) return;
    struct g_rect ar = alt_tab_rect();
    struct g_rect av;
    if (!rect_intersect(ar, clip, &av)) return;

    bb_fill_rect(ar, g_theme.menu_bg, clip);
    bb_fill_rect((struct g_rect){ ar.x, ar.y, ar.w, 1 }, g_theme.border_active, clip);
    bb_fill_rect((struct g_rect){ ar.x, ar.y + ar.h - 1, ar.w, 1 }, g_theme.border_active, clip);
    bb_fill_rect((struct g_rect){ ar.x, ar.y, 1, ar.h }, g_theme.border_active, clip);
    bb_fill_rect((struct g_rect){ ar.x + ar.w - 1, ar.y, 1, ar.h }, g_theme.border_active, clip);
    bb_fill_rect((struct g_rect){ ar.x + 1, ar.y + 1, ar.w - 2, 32 }, g_theme.taskbar_bg, clip);
    bb_draw_text(ar.x + 14, ar.y + 9, "Switch Window (Alt+Tab)",
                 theme_contrast_k(g_theme.taskbar_bg), clip);

    uint32_t start = 0;
    if (g_alt_tab_count > 10u && g_alt_tab_sel >= 10u) {
        start = g_alt_tab_sel - 9u;
    }
    uint32_t shown = 0;
    for (uint32_t i = start; i < g_alt_tab_count && shown < 10u; i++, shown++) {
        struct gui_window *w = find_win_by_id_locked(g_alt_tab_ids[i]);
        if (w == NULL) continue;
        bool sel = (i == g_alt_tab_sel);
        struct g_rect row = { ar.x + 8, ar.y + 38 + (int32_t)shown * 30, ar.w - 16, 26 };
        uint32_t rfg = g_theme.menu_text;
        if (sel) {
            bb_fill_rect(row, g_theme.menu_hover, clip);
            rfg = theme_contrast_k(g_theme.menu_hover);
        } else if (i == 0) {
            uint32_t cur_bg = theme_blend_k(g_theme.menu_bg, g_theme.accent, 18u);
            bb_fill_rect(row, cur_bg, clip);
            rfg = theme_contrast_k(cur_bg);
        }
        char line[64];
        if (w->minimized) {
            ksnprintf(line, sizeof(line), "%s [min]", w->title);
        } else {
            ksnprintf(line, sizeof(line), "%s", w->title);
        }
        struct g_rect tclip = { row.x + 8, row.y, max_i32(0, row.w - 16), row.h };
        struct g_rect tc;
        if (rect_intersect(tclip, clip, &tc)) {
            bb_draw_text(row.x + 10, row.y + 5, line, rfg, tc);
        }
    }
}

static void bb_draw_cursor(struct g_rect clip) {
    for (int32_t row = 0; row < CURSOR_H; row++) {
        int32_t py = g_cur_y + row;
        if (py < clip.y || py >= clip.y + clip.h) continue;
        uint32_t *line = g_backbuf + (int64_t)py * g_sw;
        for (int32_t col = 0; col < CURSOR_W; col++) {
            char ch = g_cursor_shape[row][col];
            if (ch == ' ') continue;
            int32_t px = g_cur_x + col;
            if (px >= clip.x && px < clip.x + clip.w) {
                line[px] = (ch == 'X') ? 0x00000000u : 0x00FFFFFFu;
            }
        }
    }
}

static struct g_rect cal_popup_rect(void) {
    return (struct g_rect){ g_sw - CAL_W - 4, g_sh - TASKBAR_H - CAL_H - 2, CAL_W, CAL_H };
}

static struct g_rect cal_prev_btn_rect(struct g_rect cr) {
    return (struct g_rect){ cr.x + 12, cr.y + 62, 28, 24 };
}

static struct g_rect cal_next_btn_rect(struct g_rect cr) {
    return (struct g_rect){ cr.x + cr.w - 40, cr.y + 62, 28, 24 };
}

static struct g_rect cal_settings_btn_rect(struct g_rect cr) {
    return (struct g_rect){ cr.x + 14, cr.y + cr.h - 38, cr.w - 28, 28 };
}

static bool cal_is_leap(int32_t y) {
    return ((y % 4 == 0) && (y % 100 != 0)) || (y % 400 == 0);
}

static int32_t cal_days_in_month(int32_t y, int32_t m) {
    static const int32_t d[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (m < 1 || m > 12) return 30;
    if (m == 2 && cal_is_leap(y)) return 29;
    return d[m - 1];
}

/* Sakamoto algorithm: 0=Sunday .. 6=Saturday */
static int32_t cal_day_of_week(int32_t y, int32_t m, int32_t d) {
    static const int32_t t[12] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    if (m < 3) y -= 1;
    int32_t w = (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7;
    return (w < 0) ? (w + 7) : w;
}

static void bb_draw_calendar_popup(struct g_rect clip) {
    if (!g_cal_open) return;
    struct g_rect cr = cal_popup_rect();
    struct g_rect cv;
    if (!rect_intersect(cr, clip, &cv)) return;

    static const char *const wdays[7] = {
        "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"
    };
    static const char *const months[12] = {
        "January", "February", "March", "April", "May", "June",
        "July", "August", "September", "October", "November", "December"
    };

    struct brunos_time_info ti;
    rtc_get_info(&ti);

    uint32_t bg = g_theme.menu_bg;
    uint32_t hdr = g_theme.taskbar_bg;
    uint32_t bdr = g_theme.border_active;
    uint32_t fg = g_theme.menu_text;
    uint32_t muted = g_theme.menu_muted;
    uint32_t hdr_fg = theme_contrast_k(hdr);
    uint32_t hdr_sub = theme_blend_k(hdr, hdr_fg, 78u);

    bb_fill_rect(cr, bg, clip);
    bb_fill_rect((struct g_rect){ cr.x, cr.y, cr.w, 1 }, bdr, clip);
    bb_fill_rect((struct g_rect){ cr.x, cr.y + cr.h - 1, cr.w, 1 }, bdr, clip);
    bb_fill_rect((struct g_rect){ cr.x, cr.y, 1, cr.h }, bdr, clip);
    bb_fill_rect((struct g_rect){ cr.x + cr.w - 1, cr.y, 1, cr.h }, bdr, clip);

    /* Header: live time + timezone + full spelled-out date */
    bb_fill_rect((struct g_rect){ cr.x + 1, cr.y + 1, cr.w - 2, 54 }, hdr, clip);
    bb_fill_rect((struct g_rect){ cr.x + 1, cr.y + 54, cr.w - 2, 1 }, bdr, clip);

    int32_t tz_mag = (ti.tz_offset_min < 0) ? -ti.tz_offset_min : ti.tz_offset_min;
    char tline[48];
    ksnprintf(tline, sizeof(tline), "%02u:%02u:%02u  UTC%c%02d:%02d",
              ti.hour, ti.minute, ti.second,
              (ti.tz_offset_min < 0) ? '-' : '+',
              tz_mag / 60, tz_mag % 60);
    bb_draw_text(cr.x + 12, cr.y + 10, tline, hdr_fg, clip);

    int32_t dow = cal_day_of_week((int32_t)ti.year, (int32_t)ti.month, (int32_t)ti.day);
    int32_t mo_idx = (ti.month >= 1 && ti.month <= 12) ? ((int32_t)ti.month - 1) : 0;
    char dline[64];
    ksnprintf(dline, sizeof(dline), "%s, %s %u, %u",
              wdays[dow], months[mo_idx], ti.day, ti.year);
    struct g_rect dclip = { cr.x + 10, cr.y + 28, cr.w - 20, 22 };
    struct g_rect dc;
    if (rect_intersect(dclip, clip, &dc)) {
        bb_draw_text(cr.x + 12, cr.y + 31, dline, hdr_sub, dc);
    }

    /* Month navigation */
    struct g_rect pb = cal_prev_btn_rect(cr);
    struct g_rect nb = cal_next_btn_rect(cr);
    uint32_t pb_bg = (g_cal_hover == 1) ? g_theme.menu_hover : g_theme.btn_bg;
    uint32_t nb_bg = (g_cal_hover == 2) ? g_theme.menu_hover : g_theme.btn_bg;
    bb_fill_rect(pb, pb_bg, clip);
    bb_draw_text(pb.x + 10, pb.y + 4, "<", theme_contrast_k(pb_bg), clip);
    bb_fill_rect(nb, nb_bg, clip);
    bb_draw_text(nb.x + 10, nb.y + 4, ">", theme_contrast_k(nb_bg), clip);

    int32_t vmo = (g_cal_month >= 1 && g_cal_month <= 12) ? (g_cal_month - 1) : 0;
    char mtitle[32];
    ksnprintf(mtitle, sizeof(mtitle), "%s %d", months[vmo], g_cal_year);
    int32_t mw = (int32_t)strlen(mtitle) * FONT_WIDTH;
    bb_draw_text(cr.x + (cr.w - mw) / 2, cr.y + 66, mtitle, fg, clip);

    /* Weekday headers */
    static const char *const hdrs[7] = { "Su", "Mo", "Tu", "We", "Th", "Fr", "Sa" };
    int32_t grid_x = cr.x + 14;
    int32_t cell_w = 36;
    int32_t cell_h = 24;
    for (int i = 0; i < 7; i++) {
        bb_draw_text(grid_x + i * cell_w + 10, cr.y + 92, hdrs[i], muted, clip);
    }

    /* Day grid (6x7) */
    int32_t first_dow = cal_day_of_week(g_cal_year, g_cal_month, 1);
    int32_t dim = cal_days_in_month(g_cal_year, g_cal_month);
    for (int32_t d = 1; d <= dim; d++) {
        int32_t pos = first_dow + (d - 1);
        int32_t r = pos / 7;
        int32_t c = pos % 7;
        struct g_rect cell = { grid_x + c * cell_w, cr.y + 112 + r * cell_h, cell_w - 2, cell_h - 2 };
        bool today = (g_cal_year == (int32_t)ti.year &&
                      g_cal_month == (int32_t)ti.month &&
                      d == (int32_t)ti.day);
        uint32_t dfg = fg;
        if (today) {
            bb_fill_rect(cell, g_theme.accent, clip);
            dfg = theme_contrast_k(g_theme.accent);
        }
        char dbuf[4];
        ksnprintf(dbuf, sizeof(dbuf), "%2d", d);
        bb_draw_text(cell.x + 9, cell.y + 3, dbuf, dfg, clip);
    }

    /* Divider + Date & Time Settings button */
    bb_fill_rect((struct g_rect){ cr.x + 12, cr.y + cr.h - 46, cr.w - 24, 1 },
                 theme_blend_k(bg, fg, 18u), clip);
    struct g_rect sb = cal_settings_btn_rect(cr);
    uint32_t sb_bg = (g_cal_hover == 3) ? g_theme.menu_hover : g_theme.btn_bg;
    bb_fill_rect(sb, sb_bg, clip);
    bb_fill_rect((struct g_rect){ sb.x, sb.y, sb.w, 1 }, bdr, clip);
    bb_fill_rect((struct g_rect){ sb.x, sb.y + sb.h - 1, sb.w, 1 }, bdr, clip);
    bb_fill_rect((struct g_rect){ sb.x, sb.y, 1, sb.h }, bdr, clip);
    bb_fill_rect((struct g_rect){ sb.x + sb.w - 1, sb.y, 1, sb.h }, bdr, clip);
    const char *slbl = "Date & Time Settings";
    int32_t slw = (int32_t)strlen(slbl) * FONT_WIDTH;
    bb_draw_text(sb.x + (sb.w - slw) / 2, sb.y + 6, slbl, theme_contrast_k(sb_bg), clip);
}

static void compose_rect_locked(struct g_rect clip) {
    bb_draw_desktop(clip);
    for (uint32_t i = 0; i < g_zcount; i++) {
        const struct gui_window *w = &g_wins[g_zorder[i]];
        if (w->used && !w->minimized) {
            bb_draw_window(w, clip);
        }
    }
    bb_draw_taskbar(clip);
    bb_draw_start_menu(clip);
    bb_draw_ctx_menu(clip);
    bb_draw_calendar_popup(clip);
    bb_draw_alt_tab_overlay(clip);
    bb_draw_cursor(clip);
}

/* =========================================================================
 * Public Compositor Lifecycle & Window API
 * ========================================================================= */
static void free_wallbuf_locked(void) {
    if (g_wallbuf == NULL) return;
    uint64_t pmm_before = pmm_free_page_count();
    for (size_t p = 0; p < g_wallbuf_pages; p++) {
        uint64_t phys = 0;
        if (vmm_unmap_page(vmm_kernel_space(),
                           WALLBUF_KBASE_VA + (uint64_t)p * PAGE_SIZE, &phys) && phys != 0) {
            pmm_free_page(phys);
        }
    }
    g_wallbuf = NULL;
    g_wallbuf_pages = 0;
    uint64_t pmm_after = pmm_free_page_count();
    if (g_gui_initialized && pmm_after > pmm_before) {
        g_base_pmm += (pmm_after - pmm_before);
    }
}

static bool alloc_wallbuf_locked(void) {
    if (g_wallbuf != NULL) return true;
    uint64_t pmm_before = pmm_free_page_count();
    size_t pages = g_backbuf_pages;
    uint64_t map_flags = VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE | VMM_FLAG_NX;
    for (size_t p = 0; p < pages; p++) {
        uint64_t phys = pmm_alloc_page_zeroed();
        if (phys == 0 || !vmm_map_page(vmm_kernel_space(),
                                       WALLBUF_KBASE_VA + (uint64_t)p * PAGE_SIZE,
                                       phys, map_flags)) {
            if (phys != 0) pmm_free_page(phys);
            for (size_t j = 0; j < p; j++) {
                uint64_t op = 0;
                if (vmm_unmap_page(vmm_kernel_space(),
                                   WALLBUF_KBASE_VA + (uint64_t)j * PAGE_SIZE, &op) && op != 0) {
                    pmm_free_page(op);
                }
            }
            return false;
        }
    }
    g_wallbuf = (uint32_t *)(uintptr_t)WALLBUF_KBASE_VA;
    g_wallbuf_pages = pages;
    uint64_t pmm_after = pmm_free_page_count();
    if (g_gui_initialized && pmm_before > pmm_after) {
        g_base_pmm -= (pmm_before - pmm_after);
    }
    return true;
}

int64_t gui_set_wallpaper(struct vmm_space *space, const struct wallpaper_req *req) {
    if (req == NULL) return -BRUNOS_EINVAL;
    if (req->mode == WALL_MODE_SOLID) {
        uint64_t irq = spin_lock_irqsave(&g_gui_lock);
        g_desktop_color = req->color;
        g_wall_mode = WALL_MODE_SOLID;
        free_wallbuf_locked();
        damage_locked(0, 0, g_sw, g_sh);
        spin_unlock_irqrestore(&g_gui_lock, irq);
        kprintf("[GUI] Wallpaper set to solid color 0x%06x\n", req->color & 0xFFFFFFu);
        return 0;
    }
    if (req->mode != WALL_MODE_IMAGE) {
        return -BRUNOS_EINVAL;
    }
    if (req->width != (uint32_t)g_sw || req->height != (uint32_t)g_sh) {
        return -BRUNOS_EINVAL;
    }
    size_t bytes = (size_t)g_sw * (size_t)g_sh * 4u;
    if (!vmm_validate_user_range(space, (const void *)(uintptr_t)req->pixels, bytes, false)) {
        return -BRUNOS_EFAULT;
    }
    uint64_t irq = spin_lock_irqsave(&g_gui_lock);
    if (!alloc_wallbuf_locked()) {
        spin_unlock_irqrestore(&g_gui_lock, irq);
        return -BRUNOS_ENOMEM;
    }
    memcpy(g_wallbuf, (const void *)(uintptr_t)req->pixels, bytes);
    g_wall_mode = WALL_MODE_IMAGE;
    damage_locked(0, 0, g_sw, g_sh);
    spin_unlock_irqrestore(&g_gui_lock, irq);
    kprintf("[GUI] Wallpaper set to cached image (%dx%d)\n", g_sw, g_sh);
    return 0;
}

struct wall_cache_hdr {
    char magic[4];
    uint32_t width;
    uint32_t height;
    uint32_t reserved;
};

static uint32_t parse_hex_color(const char *s, uint32_t fallback) {
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
    else if (s[0] == '#') s++;
    uint32_t val = 0;
    int digits = 0;
    while (*s != '\0' && digits < 8) {
        char c = *s++;
        int d = -1;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else break;
        val = (val << 4) | (uint32_t)d;
        digits++;
    }
    return (digits > 0) ? (val & 0x00FFFFFFu) : fallback;
}

static void gui_load_saved_wallpaper(void) {
    g_wall_mode = WALL_MODE_SOLID;
    g_desktop_color = COL_DESKTOP;
    g_pending_wall_apply = false;

    struct vfs_file *cf = NULL;
    if (vfs_kernel_open("/disk/System/wallpaper.cfg", VFS_O_RDONLY, &cf) != 0) {
        return;
    }
    char cfg[384];
    int64_t n = vfs_kernel_read(cf, cfg, sizeof(cfg) - 1);
    vfs_kernel_close(cf);
    if (n <= 0) return;
    cfg[n] = '\0';

    bool want_image = false;
    char img_path[VFS_PATH_MAX];
    img_path[0] = '\0';

    char *p = cfg;
    while (*p != '\0') {
        char *line = p;
        while (*p != '\0' && *p != '\n' && *p != '\r') p++;
        if (*p != '\0') { *p++ = '\0'; while (*p == '\n' || *p == '\r') p++; }
        if (strncmp(line, "mode=image", 10) == 0) want_image = true;
        else if (strncmp(line, "mode=solid", 10) == 0) want_image = false;
        else if (strncmp(line, "color=", 6) == 0) g_desktop_color = parse_hex_color(line + 6, COL_DESKTOP);
        else if (strncmp(line, "path=", 5) == 0) {
            strncpy(img_path, line + 5, sizeof(img_path) - 1);
            img_path[sizeof(img_path) - 1] = '\0';
        }
    }

    if (!want_image || img_path[0] == '\0') {
        kprintf("[GUI] Restored solid wallpaper 0x%06x\n", g_desktop_color);
        return;
    }

    struct vfs_stat st;
    if (vfs_stat(img_path, &st) != 0 || st.type != VFS_TYPE_FILE) {
        kprintf("[GUI] Saved wallpaper missing (%s); falling back to solid 0x%06x\n",
                img_path, g_desktop_color);
        return;
    }

    struct vfs_file *cache = NULL;
    if (vfs_kernel_open("/disk/System/wallpaper.cache", VFS_O_RDONLY, &cache) == 0) {
        struct wall_cache_hdr hdr;
        memset(&hdr, 0, sizeof(hdr));
        int64_t hr = vfs_kernel_read(cache, &hdr, sizeof(hdr));
        size_t need = (size_t)g_sw * (size_t)g_sh * 4u;
        if (hr == (int64_t)sizeof(hdr) && memcmp(hdr.magic, "BWAL", 4) == 0 &&
            hdr.width == (uint32_t)g_sw && hdr.height == (uint32_t)g_sh) {
            if (alloc_wallbuf_locked()) {
                size_t got = 0;
                uint8_t *dst = (uint8_t *)g_wallbuf;
                while (got < need) {
                    int64_t r = vfs_kernel_read(cache, dst + got, need - got);
                    if (r <= 0) break;
                    got += (size_t)r;
                }
                if (got == need) {
                    g_wall_mode = WALL_MODE_IMAGE;
                    vfs_kernel_close(cache);
                    kprintf("[GUI] Restored cached wallpaper (%dx%d) from /disk\n", g_sw, g_sh);
                    return;
                }
                free_wallbuf_locked();
            }
        }
        vfs_kernel_close(cache);
    }

    g_pending_wall_apply = true;
}

static void gui_load_saved_theme(void) {
    theme_fill_preset_k(THEME_ID_DARK, &g_theme);
    g_theme.generation = 1u;

    struct vfs_file *cf = NULL;
    if (vfs_kernel_open("/disk/System/theme.cfg", VFS_O_RDONLY, &cf) != 0) {
        return;
    }
    char cfg[512];
    int64_t n = vfs_kernel_read(cf, cfg, sizeof(cfg) - 1);
    vfs_kernel_close(cf);
    if (n <= 0) return;
    cfg[n] = '\0';

    uint32_t id = THEME_ID_DARK;
    struct brunos_theme custom;
    theme_fill_preset_k(THEME_ID_CUSTOM, &custom);

    char *p = cfg;
    while (*p != '\0') {
        char *line = p;
        while (*p != '\0' && *p != '\n' && *p != '\r') p++;
        if (*p != '\0') { *p++ = '\0'; while (*p == '\n' || *p == '\r') p++; }
        if (strncmp(line, "id=", 3) == 0) {
            uint32_t v = 0;
            const char *s = line + 3;
            while (*s >= '0' && *s <= '9') { v = v * 10u + (uint32_t)(*s - '0'); s++; }
            if (v < THEME_ID_COUNT) id = v;
        } else if (strncmp(line, "title_active=", 13) == 0) {
            custom.title_active = parse_hex_color(line + 13, custom.title_active);
        } else if (strncmp(line, "title_inactive=", 15) == 0) {
            custom.title_inactive = parse_hex_color(line + 15, custom.title_inactive);
        } else if (strncmp(line, "taskbar_bg=", 11) == 0) {
            custom.taskbar_bg = parse_hex_color(line + 11, custom.taskbar_bg);
        } else if (strncmp(line, "start_bg=", 9) == 0) {
            custom.start_bg = parse_hex_color(line + 9, custom.start_bg);
        } else if (strncmp(line, "menu_bg=", 8) == 0) {
            custom.menu_bg = parse_hex_color(line + 8, custom.menu_bg);
        } else if (strncmp(line, "win_bg=", 7) == 0) {
            custom.win_bg = parse_hex_color(line + 7, custom.win_bg);
        } else if (strncmp(line, "text_primary=", 13) == 0) {
            custom.text_primary = parse_hex_color(line + 13, custom.text_primary);
        } else if (strncmp(line, "border_active=", 14) == 0) {
            custom.border_active = parse_hex_color(line + 14, custom.border_active);
        } else if (strncmp(line, "accent=", 7) == 0) {
            custom.accent = parse_hex_color(line + 7, custom.accent);
        } else if (strncmp(line, "watermark_text=", 15) == 0) {
            custom.watermark_text = parse_hex_color(line + 15, custom.watermark_text);
        } else if (strncmp(line, "luna_bevel=", 11) == 0) {
            if (line[11] == '1') custom.flags |= THEME_FLAG_LUNA_BEVEL;
            else custom.flags &= ~THEME_FLAG_LUNA_BEVEL;
        }
    }

    if (id == THEME_ID_CUSTOM) {
        theme_normalize_custom_k(&custom);
        g_theme = custom;
    } else {
        theme_fill_preset_k(id, &g_theme);
    }
    g_theme.generation = 1u;
    kprintf("[GUI] Restored theme %s (id=%u)\n", theme_name_k(g_theme.id), g_theme.id);
}

void gui_theme_get(struct brunos_theme *out) {
    if (out == NULL) return;
    uint64_t irq = spin_lock_irqsave(&g_gui_lock);
    *out = g_theme;
    spin_unlock_irqrestore(&g_gui_lock, irq);
}

int64_t gui_theme_set(const struct brunos_theme *req) {
    if (req == NULL || req->id >= THEME_ID_COUNT) {
        return -BRUNOS_EINVAL;
    }
    struct brunos_theme nt;
    if (req->id == THEME_ID_CUSTOM) {
        nt = *req;
        theme_normalize_custom_k(&nt);
    } else {
        theme_fill_preset_k(req->id, &nt);
    }

    uint64_t irq = spin_lock_irqsave(&g_gui_lock);
    nt.generation = g_theme.generation + 1u;
    if (nt.generation == 0u) nt.generation = 1u;
    g_theme = nt;
    if (g_gui_active) {
        damage_locked(0, 0, g_sw, g_sh);
    }
    spin_unlock_irqrestore(&g_gui_lock, irq);

    kprintf("[GUI] Theme set to %s (id=%u)\n", theme_name_k(nt.id), nt.id);
    return 0;
}

void gui_init(void) {
    g_sw = (int32_t)fb_width();
    g_sh = (int32_t)fb_height();

    size_t bb_bytes = (size_t)g_sw * (size_t)g_sh * 4u;
    g_backbuf_pages = (size_t)(align_up_page(bb_bytes) / PAGE_SIZE);
    if (g_backbuf_pages > 16384u) {
        kernel_panic("gui_init: framebuffer exceeds 64 MiB backbuffer slot");
    }

    uint64_t map_flags = VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE | VMM_FLAG_NX;
    for (size_t p = 0; p < g_backbuf_pages; p++) {
        uint64_t phys = pmm_alloc_page_zeroed();
        if (phys == 0 || !vmm_map_page(vmm_kernel_space(),
                                       BACKBUF_BASE_VA + (uint64_t)p * PAGE_SIZE,
                                       phys, map_flags)) {
            kernel_panic("gui_init: out of memory allocating backbuffer");
        }
    }
    g_backbuf = (uint32_t *)(uintptr_t)BACKBUF_BASE_VA;

    memset(g_wins, 0, sizeof(g_wins));
    memset(g_zorder, 0, sizeof(g_zorder));
    g_zcount = 0;
    g_focused_id = 0;
    g_next_win_id = 1;
    g_cascade = 0;
    g_dirty_count = 0;
    g_dragging = false;
    g_mouse_win_id = 0;
    g_start_open = false;
    g_menu_hover = -1;
    g_wants_shell = false;
    g_had_windows = false;
    g_mem_checked = false;

    g_cur_x = g_sw / 2;
    g_cur_y = g_sh / 2;
    g_drawn_cur_x = g_cur_x;
    g_drawn_cur_y = g_cur_y;
    g_last_clock_key = UINT64_MAX;
    g_ctx_open = false;
    g_ctx_hover = -1;
    g_cal_open = false;
    g_cal_hover = 0;
    g_disk_mounted = vfs_disk_mounted();

    gui_load_saved_theme();
    gui_load_saved_wallpaper();

    g_base_pmm = pmm_free_page_count();
    g_base_heap_used = heap_used_bytes();
    g_base_heap_free = heap_free_bytes();

    g_gui_active = true;
    g_gui_initialized = true;
    g_wants_shell = false;
    g_wants_desktop = false;
    damage_locked(0, 0, g_sw, g_sh);
    gui_compose();
    kprintf("[OK] GUI compositor ready (%dx%d double-buffered, 12x19 cursor)\n", g_sw, g_sh);
}

void gui_benchmark_full_redraw(void) {
    const uint32_t frames = 20u;
    uint64_t t0_ms = pit_uptime_ms();
    uint64_t c0 = rdtsc();

    for (uint32_t i = 0; i < frames; i++) {
        uint64_t irq = spin_lock_irqsave(&g_gui_lock);
        g_dirty_count = 0;
        damage_locked(0, 0, g_sw, g_sh);
        spin_unlock_irqrestore(&g_gui_lock, irq);
        gui_compose();
    }

    uint64_t c1 = rdtsc();
    uint64_t t1_ms = pit_uptime_ms();
    uint64_t total_ms = t1_ms - t0_ms;
    uint64_t avg_tenths = (total_ms * 10ULL) / frames;
    uint64_t avg_cycles = (c1 - c0) / frames;

    kprintf("[GUI] Full-screen redraw (%dx%d): %lu ms for %u frames (%lu.%lu ms/frame, %lu cycles/frame)\n",
            g_sw, g_sh, total_ms, frames, avg_tenths / 10ULL, avg_tenths % 10ULL, avg_cycles);
}

void gui_compose(void) {
    uint64_t irq = spin_lock_irqsave(&g_gui_lock);
    if (!g_gui_active || g_backbuf == NULL || g_dirty_count == 0) {
        spin_unlock_irqrestore(&g_gui_lock, irq);
        return;
    }

    struct g_rect local[DIRTY_MAX];
    uint32_t n = g_dirty_count;
    for (uint32_t i = 0; i < n; i++) {
        local[i] = g_dirty[i];
        compose_rect_locked(local[i]);
    }
    g_dirty_count = 0;
    g_drawn_cur_x = g_cur_x;
    g_drawn_cur_y = g_cur_y;
    spin_unlock_irqrestore(&g_gui_lock, irq);

    for (uint32_t i = 0; i < n; i++) {
        fb_blit_xrgb_rect(local[i].x, local[i].y, local[i].w, local[i].h,
                          g_backbuf, (uint32_t)g_sw);
    }
}

static void free_win_buffers(struct gui_window *w) {
    if (w->phys_pages == NULL) {
        return;
    }
    uint64_t kbase = WINBUF_KBASE_VA + (uint64_t)w->slot * WIN_SLOT_STRIDE;
    for (size_t p = 0; p < w->page_count; p++) {
        uint64_t phys = w->phys_pages[p];
        if (w->owner_space != NULL) {
            (void)vmm_unmap_page(w->owner_space, w->ubuf + (uint64_t)p * PAGE_SIZE, NULL);
        }
        (void)vmm_unmap_page(vmm_kernel_space(), kbase + (uint64_t)p * PAGE_SIZE, NULL);
        if (phys != 0) {
            pmm_free_page(phys);
        }
    }
    kfree(w->phys_pages);
    w->phys_pages = NULL;
    w->kbuf = NULL;
    w->ubuf = 0;
    w->page_count = 0;
}

int64_t gui_win_create(uint64_t owner_tid, struct vmm_space *owner_space,
                       const struct win_create_req *req, struct win_info *out_info) {
    if (owner_space == NULL || req == NULL || out_info == NULL) {
        return -BRUNOS_EINVAL;
    }
    if (req->width < 64u || req->height < 48u ||
        req->width > (uint32_t)g_sw ||
        req->height > (uint32_t)(g_sh - TASKBAR_H - TITLEBAR_H - 4)) {
        return -BRUNOS_EINVAL;
    }
    uint64_t buf_bytes = (uint64_t)req->width * (uint64_t)req->height * 4ULL;
    if (buf_bytes > WIN_SLOT_STRIDE) {
        return -BRUNOS_ENOMEM;
    }
    size_t page_count = (size_t)(align_up_page(buf_bytes) / PAGE_SIZE);

    uint64_t irq = spin_lock_irqsave(&g_gui_lock);
    if (req->flags & WIN_FLAG_SINGLE_INSTANCE) {
        for (uint32_t i = 0; i < GUI_MAX_WINDOWS; i++) {
            if (g_wins[i].used && strncmp(g_wins[i].title, req->title, GUI_TITLE_MAX) == 0) {
                uint32_t ex_id = g_wins[i].id;
                char ex_title[GUI_TITLE_MAX];
                strncpy(ex_title, g_wins[i].title, GUI_TITLE_MAX - 1);
                ex_title[GUI_TITLE_MAX - 1] = '\0';
                raise_win_locked(&g_wins[i]);
                spin_unlock_irqrestore(&g_gui_lock, irq);
                kprintf("[GUI] Focused existing single-instance window id=%u '%s'\n",
                        ex_id, ex_title);
                return -BRUNOS_EEXIST;
            }
        }
    }
    int slot = -1;
    for (int i = 0; i < (int)GUI_MAX_WINDOWS; i++) {
        if (!g_wins[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        spin_unlock_irqrestore(&g_gui_lock, irq);
        return -BRUNOS_ENOMEM;
    }

    uint64_t *phys_pages = (uint64_t *)kmalloc(sizeof(uint64_t) * page_count);
    if (phys_pages == NULL) {
        spin_unlock_irqrestore(&g_gui_lock, irq);
        return -BRUNOS_ENOMEM;
    }
    memset(phys_pages, 0, sizeof(uint64_t) * page_count);

    uint64_t kbase = WINBUF_KBASE_VA + (uint64_t)slot * WIN_SLOT_STRIDE;
    uint64_t ubase = USER_WINBUF_BASE + (uint64_t)slot * WIN_SLOT_STRIDE;
    uint64_t kflags = VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE | VMM_FLAG_NX;
    uint64_t uflags = VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE | VMM_FLAG_USER | VMM_FLAG_NX;

    bool ok = true;
    for (size_t p = 0; p < page_count; p++) {
        uint64_t phys = pmm_alloc_page_zeroed();
        if (phys == 0) {
            ok = false;
            break;
        }
        phys_pages[p] = phys;
        if (!vmm_map_page(vmm_kernel_space(), kbase + (uint64_t)p * PAGE_SIZE, phys, kflags) ||
            !vmm_map_page(owner_space, ubase + (uint64_t)p * PAGE_SIZE, phys, uflags)) {
            ok = false;
            break;
        }
    }

    if (!ok) {
        for (size_t p = 0; p < page_count; p++) {
            if (phys_pages[p] != 0) {
                (void)vmm_unmap_page(owner_space, ubase + (uint64_t)p * PAGE_SIZE, NULL);
                (void)vmm_unmap_page(vmm_kernel_space(), kbase + (uint64_t)p * PAGE_SIZE, NULL);
                pmm_free_page(phys_pages[p]);
            }
        }
        kfree(phys_pages);
        spin_unlock_irqrestore(&g_gui_lock, irq);
        return -BRUNOS_ENOMEM;
    }

    struct gui_window *w = &g_wins[slot];
    memset(w, 0, sizeof(*w));
    w->used = true;
    w->id = g_next_win_id++;
    w->slot = (uint32_t)slot;
    w->owner_tid = owner_tid;
    w->owner_space = owner_space;
    w->w = req->width;
    w->h = req->height;
    w->kbuf = (uint32_t *)(uintptr_t)kbase;
    w->ubuf = ubase;
    w->phys_pages = phys_pages;
    w->page_count = page_count;
    w->single_instance = (req->flags & WIN_FLAG_SINGLE_INSTANCE) != 0;
    w->last_poll_ms = pit_uptime_ms();
    strncpy(w->title, req->title, GUI_TITLE_MAX - 1);
    w->title[GUI_TITLE_MAX - 1] = '\0';

    if (req->x < 0 || req->y < 0) {
        w->x = 60 + (g_cascade % 8) * 32;
        w->y = 50 + (g_cascade % 8) * 28;
        g_cascade++;
    } else {
        w->x = req->x;
        w->y = req->y;
    }
    if (w->x + (int32_t)w->w + 2 > g_sw) w->x = max_i32(0, g_sw - (int32_t)w->w - 2);
    if (w->y + (int32_t)w->h + TITLEBAR_H + 2 > g_sh - TASKBAR_H) {
        w->y = max_i32(0, g_sh - TASKBAR_H - (int32_t)w->h - TITLEBAR_H - 2);
    }

    g_zorder[g_zcount++] = (uint32_t)slot;
    g_had_windows = true;
    g_mem_checked = false;
    set_focus_locked(w->id);
    damage_rect_locked(win_frame_rect(w));
    damage_locked(0, g_sh - TASKBAR_H, g_sw, TASKBAR_H);

    out_info->id = w->id;
    out_info->width = w->w;
    out_info->height = w->h;
    out_info->pitch = w->w * 4u;
    out_info->reserved = 0;
    out_info->buffer = w->ubuf;

    uint32_t wid = w->id;
    int32_t wx = w->x, wy = w->y;
    uint32_t ww = w->w, wh = w->h;
    spin_unlock_irqrestore(&g_gui_lock, irq);

    kprintf("[GUI] Window created id=%u '%s' pid=%lu rect=(%d,%d,%u,%u)\n",
            wid, req->title, owner_tid, wx, wy, ww, wh);
    return 0;
}

static int64_t destroy_win_locked(struct gui_window *w) {
    uint32_t wid = w->id;
    uint32_t idx = (uint32_t)(w - g_wins);
    struct g_rect old_frame = win_frame_rect(w);

    for (uint32_t i = 0; i < g_zcount; i++) {
        if (g_zorder[i] == idx) {
            for (uint32_t j = i; j + 1u < g_zcount; j++) {
                g_zorder[j] = g_zorder[j + 1u];
            }
            g_zcount--;
            break;
        }
    }

    if (g_dragging && g_drag_win_id == wid) {
        g_dragging = false;
        g_drag_win_id = 0;
    }
    if (g_mouse_win_id == wid) {
        g_mouse_win_id = 0;
    }
    if (g_alt_tab_active) {
        damage_rect_locked(alt_tab_rect());
        g_alt_tab_active = false;
        g_alt_tab_count = 0;
        g_alt_tab_sel = 0;
    }

    free_win_buffers(w);
    w->used = false;
    w->id = 0;

    if (g_focused_id == wid) {
        g_focused_id = 0;
        pick_next_focus_locked();
    }

    damage_rect_locked(old_frame);
    damage_locked(0, g_sh - TASKBAR_H, g_sw, TASKBAR_H);
    return 0;
}

int64_t gui_win_destroy(uint64_t owner_tid, uint32_t win_id) {
    uint64_t irq = spin_lock_irqsave(&g_gui_lock);
    struct gui_window *w = find_win_by_id_locked(win_id);
    if (w == NULL) {
        spin_unlock_irqrestore(&g_gui_lock, irq);
        return -BRUNOS_ENOENT;
    }
    if (w->owner_tid != owner_tid) {
        spin_unlock_irqrestore(&g_gui_lock, irq);
        return -BRUNOS_EACCES;
    }
    destroy_win_locked(w);
    spin_unlock_irqrestore(&g_gui_lock, irq);

    kprintf("[GUI] Window destroyed id=%u (pid=%lu)\n", win_id, owner_tid);
    return 0;
}

void gui_cleanup_process(uint64_t owner_tid) {
    uint32_t closed_ids[GUI_MAX_WINDOWS];
    uint32_t closed_count = 0;

    uint64_t irq = spin_lock_irqsave(&g_gui_lock);
    for (uint32_t i = 0; i < GUI_MAX_WINDOWS; i++) {
        if (g_wins[i].used && g_wins[i].owner_tid == owner_tid) {
            closed_ids[closed_count++] = g_wins[i].id;
            destroy_win_locked(&g_wins[i]);
        }
    }
    spin_unlock_irqrestore(&g_gui_lock, irq);

    for (uint32_t i = 0; i < closed_count; i++) {
        kprintf("[GUI] Window destroyed id=%u (cleanup pid=%lu)\n", closed_ids[i], owner_tid);
    }
}

int64_t gui_win_present(uint64_t owner_tid, uint32_t win_id, const struct win_rect *damage) {
    uint64_t irq = spin_lock_irqsave(&g_gui_lock);
    struct gui_window *w = find_win_by_id_locked(win_id);
    if (w == NULL) {
        spin_unlock_irqrestore(&g_gui_lock, irq);
        return -BRUNOS_ENOENT;
    }
    if (w->owner_tid != owner_tid) {
        spin_unlock_irqrestore(&g_gui_lock, irq);
        return -BRUNOS_EACCES;
    }
    if (!w->minimized) {
        struct g_rect cr = win_client_rect(w);
        if (damage == NULL) {
            damage_rect_locked(cr);
        } else {
            struct g_rect req = { cr.x + damage->x, cr.y + damage->y, damage->w, damage->h };
            struct g_rect clipped;
            if (rect_intersect(req, cr, &clipped)) {
                damage_rect_locked(clipped);
            }
        }
    }
    spin_unlock_irqrestore(&g_gui_lock, irq);
    return 0;
}

int64_t gui_win_poll_event(uint64_t owner_tid, uint32_t win_id,
                           struct win_event *out_ev, uint32_t wait_ms) {
    if (out_ev == NULL) {
        return -BRUNOS_EFAULT;
    }
    uint64_t start = pit_uptime_ms();

    for (;;) {
        uint64_t irq = spin_lock_irqsave(&g_gui_lock);
        struct gui_window *w = find_win_by_id_locked(win_id);
        if (w == NULL) {
            spin_unlock_irqrestore(&g_gui_lock, irq);
            return -BRUNOS_ENOENT;
        }
        if (w->owner_tid != owner_tid) {
            spin_unlock_irqrestore(&g_gui_lock, irq);
            return -BRUNOS_EACCES;
        }
        w->last_poll_ms = pit_uptime_ms();
        if (w->ev_tail != w->ev_head) {
            *out_ev = w->events[w->ev_tail];
            w->ev_tail = (w->ev_tail + 1u) & EV_QUEUE_MASK;
            spin_unlock_irqrestore(&g_gui_lock, irq);
            return 1;
        }
        spin_unlock_irqrestore(&g_gui_lock, irq);

        if (wait_ms == 0 || (pit_uptime_ms() - start) >= (uint64_t)wait_ms) {
            return 0;
        }
        thread_exit_if_killed();
        thread_sleep_ms(5);
    }
}

static struct gui_window *hit_test_window_locked(int32_t x, int32_t y) {
    for (int i = (int)g_zcount - 1; i >= 0; i--) {
        struct gui_window *w = &g_wins[g_zorder[i]];
        if (w->used && !w->minimized && point_in_rect(x, y, win_frame_rect(w))) {
            return w;
        }
    }
    return NULL;
}

static void request_close_win_locked(struct gui_window *w,
                                     uint64_t *out_kill_pid, uint32_t *out_kill_wid) {
    if (w == NULL) return;
    uint64_t now = pit_uptime_ms();
    bool unresponsive = (now - w->last_poll_ms) >= 500ULL;
    if (w->close_requested && !w->kill_sent && unresponsive) {
        w->kill_sent = true;
        *out_kill_pid = w->owner_tid;
        *out_kill_wid = w->id;
    } else {
        w->close_requested = true;
        w->close_req_ms = now;
        struct win_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = WIN_EV_CLOSE;
        win_push_event_locked(w, &ev);
        damage_rect_locked(win_close_btn_rect(w));
    }
}

static void handle_mouse_click_locked(int32_t mx, int32_t my, uint8_t btns,
                                      uint64_t *out_kill_pid, uint32_t *out_kill_wid,
                                      int *out_menu_action) {
    /* 0. Desktop right-click context menu */
    if (g_ctx_open) {
        struct g_rect cr = ctx_menu_rect();
        g_ctx_open = false;
        g_ctx_hover = -1;
        damage_rect_locked(cr);
        if (point_in_rect(mx, my, cr)) {
            int item = (my - (cr.y + 2)) / CTX_MENU_ITEM_H;
            if (item == 0) {
                *out_menu_action = 100; /* open Theme Settings */
            } else if (item == 1) {
                *out_menu_action = 105; /* open Control Panel */
            }
            return;
        }
    }

    /* 0b. Calendar popup */
    if (g_cal_open) {
        struct g_rect cr = cal_popup_rect();
        if (point_in_rect(mx, my, cr)) {
            if (point_in_rect(mx, my, cal_prev_btn_rect(cr))) {
                g_cal_month--;
                if (g_cal_month < 1) { g_cal_month = 12; g_cal_year--; }
                damage_rect_locked(cr);
            } else if (point_in_rect(mx, my, cal_next_btn_rect(cr))) {
                g_cal_month++;
                if (g_cal_month > 12) { g_cal_month = 1; g_cal_year++; }
                damage_rect_locked(cr);
            } else if (point_in_rect(mx, my, cal_settings_btn_rect(cr))) {
                g_cal_open = false;
                g_cal_hover = 0;
                damage_rect_locked(cr);
                *out_menu_action = 101; /* open Date & Time Settings */
            }
            return;
        }
        if (!point_in_rect(mx, my, clock_rect())) {
            g_cal_open = false;
            g_cal_hover = 0;
            damage_rect_locked(cr);
        }
    }

    /* 1. Start Menu popup */
    if (g_start_open) {
        struct g_rect mr = start_menu_rect();
        if (point_in_rect(mx, my, mr)) {
            int item = start_menu_hit_item(mr, mx, my);
            g_start_open = false;
            g_menu_hover = -1;
            damage_rect_locked(mr);
            damage_rect_locked(start_btn_rect());
            if (item >= 0 && item < START_MENU_ITEMS) {
                *out_menu_action = item;
            }
            return;
        }
        g_start_open = false;
        g_menu_hover = -1;
        damage_rect_locked(mr);
        damage_rect_locked(start_btn_rect());
    }

    /* 2. Taskbar */
    if (my >= g_sh - TASKBAR_H) {
        if (point_in_rect(mx, my, start_btn_rect())) {
            if (g_cal_open) {
                g_cal_open = false;
                g_cal_hover = 0;
                damage_rect_locked(cal_popup_rect());
            }
            g_start_open = !g_start_open;
            damage_rect_locked(start_menu_rect());
            damage_rect_locked(start_btn_rect());
            return;
        }
        if (point_in_rect(mx, my, layout_badge_rect())) {
            kbd_toggle_layout();
            damage_rect_locked(layout_badge_rect());
            return;
        }
        if (point_in_rect(mx, my, clock_rect())) {
            if (g_cal_open) {
                g_cal_open = false;
                g_cal_hover = 0;
                damage_rect_locked(cal_popup_rect());
            } else {
                struct brunos_time_info ti;
                rtc_get_info(&ti);
                g_cal_year = (int32_t)ti.year;
                g_cal_month = (int32_t)ti.month;
                g_cal_hover = 0;
                g_cal_open = true;
                if (g_start_open) {
                    g_start_open = false;
                    g_menu_hover = -1;
                    damage_rect_locked(start_menu_rect());
                    damage_rect_locked(start_btn_rect());
                }
                if (g_ctx_open) {
                    g_ctx_open = false;
                    g_ctx_hover = -1;
                    damage_rect_locked(ctx_menu_rect());
                }
                damage_rect_locked(cal_popup_rect());
            }
            kprintf("[GUI] Calendar popup %s\n", g_cal_open ? "opened" : "closed");
            return;
        }

        /* Window tabs */
        int32_t tx = START_BTN_W + 6;
        int32_t max_tx = layout_badge_rect().x - 6;
        uint32_t count = 0;
        for (uint32_t i = 0; i < GUI_MAX_WINDOWS; i++) {
            if (g_wins[i].used) count++;
        }
        if (count > 0 && max_tx > tx) {
            int32_t tab_w = (max_tx - tx) / (int32_t)count;
            if (tab_w > 170) tab_w = 170;
            if (tab_w < 60) tab_w = 60;
            for (uint32_t i = 0; i < GUI_MAX_WINDOWS; i++) {
                struct gui_window *w = &g_wins[i];
                if (!w->used) continue;
                int32_t rw = min_i32(tab_w - 4, max_tx - tx);
                struct g_rect tab = { tx, g_sh - TASKBAR_H + 4, rw, TASKBAR_H - 8 };
                if (point_in_rect(mx, my, tab)) {
                    if (!w->minimized && w->id == g_focused_id) {
                        w->minimized = true;
                        damage_rect_locked(win_frame_rect(w));
                        pick_next_focus_locked();
                        kprintf("[GUI] Window minimized id=%u\n", w->id);
                    } else {
                        raise_win_locked(w);
                        kprintf("[GUI] Window restored id=%u\n", w->id);
                    }
                    return;
                }
                tx += tab_w;
            }
        }
        return;
    }

    /* 3. Windows (top-to-bottom hit test) */
    struct gui_window *w = hit_test_window_locked(mx, my);
    if (w == NULL) {
        set_focus_locked(0);
        int32_t old_sel = g_selected_icon;
        g_selected_icon = -1;
        for (int i = 0; i < DESKTOP_ICON_CNT; i++) {
            struct g_rect ir = desktop_icon_rect(i);
            if (point_in_rect(mx, my, ir)) {
                uint64_t now = pit_uptime_ms();
                g_selected_icon = i;
                damage_rect_locked(ir);
                if (old_sel == i || (g_last_icon_click == i && (now - g_last_icon_ms) < 500ULL)) {
                    *out_menu_action = (i < 6) ? i : (i + 2);
                    g_last_icon_click = -1;
                } else {
                    g_last_icon_click = i;
                    g_last_icon_ms = now;
                }
                break;
            }
        }
        if (old_sel >= 0 && old_sel != g_selected_icon) {
            damage_rect_locked(desktop_icon_rect(old_sel));
        }
        return;
    }

    raise_win_locked(w);

    if (point_in_rect(mx, my, win_close_btn_rect(w))) {
        request_close_win_locked(w, out_kill_pid, out_kill_wid);
        return;
    }

    if (point_in_rect(mx, my, win_min_btn_rect(w))) {
        w->minimized = true;
        damage_rect_locked(win_frame_rect(w));
        pick_next_focus_locked();
        kprintf("[GUI] Window minimized id=%u\n", w->id);
        return;
    }

    if (point_in_rect(mx, my, win_title_rect(w))) {
        g_dragging = true;
        g_drag_win_id = w->id;
        g_drag_off_x = mx - w->x;
        g_drag_off_y = my - w->y;
        return;
    }

    struct g_rect cr = win_client_rect(w);
    if (point_in_rect(mx, my, cr)) {
        g_mouse_win_id = w->id;
        struct win_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = WIN_EV_MOUSE_DOWN;
        ev.mouse_x = mx - cr.x;
        ev.mouse_y = my - cr.y;
        ev.buttons = btns;
        ev.changed = MOUSE_BTN_LEFT;
        win_push_event_locked(w, &ev);
    }
}

static bool focus_existing_by_title(const char *title) {
    uint64_t irq = spin_lock_irqsave(&g_gui_lock);
    for (uint32_t i = 0; i < GUI_MAX_WINDOWS; i++) {
        if (g_wins[i].used && strncmp(g_wins[i].title, title, GUI_TITLE_MAX) == 0) {
            uint32_t ex_id = g_wins[i].id;
            raise_win_locked(&g_wins[i]);
            spin_unlock_irqrestore(&g_gui_lock, irq);
            kprintf("[GUI] Focused existing single-instance window id=%u '%s'\n", ex_id, title);
            return true;
        }
    }
    spin_unlock_irqrestore(&g_gui_lock, irq);
    return false;
}

static void execute_menu_action(int action) {
    if (action == 100 || action == 14) {
        if (!focus_existing_by_title("Theme Settings")) {
            (void)process_spawn_path("/initrd/bin/wallpaper.elf", 0, NULL);
        }
    } else if (action == 101) {
        if (!focus_existing_by_title("Date & Time Settings")) {
            (void)process_spawn_path("/initrd/bin/timeset.elf", 0, NULL);
        }
    } else if (action == 102) {
        if (!focus_existing_by_title("Hardware Info")) {
            (void)process_spawn_path("/initrd/bin/hwinfo.elf", 0, NULL);
        }
    } else if (action == 103) {
        if (!focus_existing_by_title("Input Diagnostics")) {
            (void)process_spawn_path("/initrd/bin/inputdiag.elf", 0, NULL);
        }
    } else if (action == 104) {
        if (!focus_existing_by_title("About BrunOS")) {
            static const char *const sargv[3] = { "about", "--shortcuts", NULL };
            (void)process_spawn_path("/initrd/bin/about.elf", 2, sargv);
        }
    } else if (action == 105 || action == 15) {
        if (!focus_existing_by_title("Control Panel")) {
            (void)process_spawn_path("/initrd/bin/ctrlpanel.elf", 0, NULL);
        }
    } else if (action == 3) {
        if (!focus_existing_by_title("About BrunOS")) {
            (void)process_spawn_path("/initrd/bin/about.elf", 0, NULL);
        }
    } else if (action >= 0 && action < 6) {
        (void)process_spawn_path(g_app_paths[action], 0, NULL);
    } else if (action == 6) {
        g_wants_shell = true;
    } else if (action == 7) {
        serial_puts("[SYS] Reboot requested\n");
        __asm__ volatile("cli");
        for (uint32_t i = 0; i < 100000u; i++) {
            if ((inb(0x64) & 0x02u) == 0) break;
        }
        outb(0x64, 0xFE);
        io_wait();
        outb(0xCF9, 0x02);
        io_wait();
        outb(0xCF9, 0x06);
        io_wait();
        for (;;) __asm__ volatile("cli; hlt");
    } else if (action == 8) {
        (void)process_spawn_path("/initrd/bin/calc.elf", 0, NULL);
    } else if (action == 9) {
        (void)process_spawn_path("/initrd/bin/paint.elf", 0, NULL);
    } else if (action == 10) {
        (void)process_spawn_path("/initrd/bin/taskmgr.elf", 0, NULL);
    } else if (action == 11) {
        (void)process_spawn_path("/initrd/bin/imgview.elf", 0, NULL);
    } else if (action == 12) {
        (void)process_spawn_path("/initrd/bin/mines.elf", 0, NULL);
    } else if (action == 13) {
        (void)process_spawn_path("/initrd/bin/snake.elf", 0, NULL);
    }
}

void gui_step(void) {
    ps2_poll_service();
    uint64_t kill_pids[GUI_MAX_WINDOWS];
    uint32_t kill_wids[GUI_MAX_WINDOWS];
    uint32_t kill_count = 0;
    int menu_action = -1;
    const char *hotkey_spawn = NULL;

    /* 1. Drain mouse events */
    struct mouse_event mev;
    while (mouse_pop_event(&mev)) {
        uint64_t irq = spin_lock_irqsave(&g_gui_lock);
        if (mev.x != g_cur_x || mev.y != g_cur_y) {
            damage_locked(g_drawn_cur_x, g_drawn_cur_y, CURSOR_W, CURSOR_H);
            g_cur_x = mev.x;
            g_cur_y = mev.y;
            damage_locked(g_cur_x, g_cur_y, CURSOR_W, CURSOR_H);

            if (g_ctx_open) {
                struct g_rect cmr = ctx_menu_rect();
                int32_t nh = -1;
                if (point_in_rect(mev.x, mev.y, cmr)) {
                    int32_t idx = (mev.y - (cmr.y + 2)) / CTX_MENU_ITEM_H;
                    if (idx >= 0 && idx < CTX_MENU_ITEMS) nh = idx;
                }
                if (nh != g_ctx_hover) {
                    g_ctx_hover = nh;
                    damage_rect_locked(cmr);
                }
            }
            if (g_cal_open) {
                struct g_rect calr = cal_popup_rect();
                int32_t nh = 0;
                if (point_in_rect(mev.x, mev.y, cal_prev_btn_rect(calr))) nh = 1;
                else if (point_in_rect(mev.x, mev.y, cal_next_btn_rect(calr))) nh = 2;
                else if (point_in_rect(mev.x, mev.y, cal_settings_btn_rect(calr))) nh = 3;
                if (nh != g_cal_hover) {
                    g_cal_hover = nh;
                    damage_rect_locked(calr);
                }
            }
            if (g_start_open) {
                struct g_rect mr = start_menu_rect();
                int32_t nh = -1;
                if (point_in_rect(mev.x, mev.y, mr)) {
                    nh = start_menu_hit_item(mr, mev.x, mev.y);
                }
                if (nh != g_menu_hover) {
                    g_menu_hover = nh;
                    damage_rect_locked(mr);
                }
            }

            if (g_dragging) {
                struct gui_window *dw = find_win_by_id_locked(g_drag_win_id);
                if (dw != NULL) {
                    struct g_rect old_r = win_frame_rect(dw);
                    int32_t nx = mev.x - g_drag_off_x;
                    int32_t ny = mev.y - g_drag_off_y;
                    if (nx < 0) nx = 0;
                    if (ny < 0) ny = 0;
                    if (nx + old_r.w > g_sw) nx = g_sw - old_r.w;
                    if (ny + TITLEBAR_H > g_sh - TASKBAR_H) ny = g_sh - TASKBAR_H - TITLEBAR_H;
                    if (nx != dw->x || ny != dw->y) {
                        dw->x = nx;
                        dw->y = ny;
                        damage_rect_locked(old_r);
                        damage_rect_locked(win_frame_rect(dw));
                    }
                } else {
                    g_dragging = false;
                }
            } else {
                struct gui_window *target = g_mouse_win_id
                    ? find_win_by_id_locked(g_mouse_win_id)
                    : find_win_by_id_locked(g_focused_id);
                if (target != NULL && !target->minimized) {
                    struct g_rect cr = win_client_rect(target);
                    if (g_mouse_win_id == target->id || point_in_rect(mev.x, mev.y, cr)) {
                        struct win_event wev;
                        memset(&wev, 0, sizeof(wev));
                        wev.type = WIN_EV_MOUSE_MOVE;
                        wev.mouse_x = mev.x - cr.x;
                        wev.mouse_y = mev.y - cr.y;
                        wev.buttons = mev.buttons;
                        win_push_event_locked(target, &wev);
                    }
                }
            }
        }

        if (mev.changed) {
            if (g_super_down) {
                g_super_tainted = true;
            }
            if ((mev.changed & MOUSE_BTN_LEFT) && (mev.buttons & MOUSE_BTN_LEFT)) {
                uint64_t kp = 0;
                uint32_t kw = 0;
                handle_mouse_click_locked(mev.x, mev.y, mev.buttons, &kp, &kw, &menu_action);
                if (kp != 0 && kill_count < GUI_MAX_WINDOWS) {
                    kill_pids[kill_count] = kp;
                    kill_wids[kill_count] = kw;
                    kill_count++;
                }
            }
            if ((mev.changed & MOUSE_BTN_LEFT) && !(mev.buttons & MOUSE_BTN_LEFT)) {
                g_dragging = false;
                g_drag_win_id = 0;
                if (g_mouse_win_id != 0) {
                    struct gui_window *mw = find_win_by_id_locked(g_mouse_win_id);
                    if (mw != NULL) {
                        struct g_rect cr = win_client_rect(mw);
                        struct win_event wev;
                        memset(&wev, 0, sizeof(wev));
                        wev.type = WIN_EV_MOUSE_UP;
                        wev.mouse_x = mev.x - cr.x;
                        wev.mouse_y = mev.y - cr.y;
                        wev.buttons = mev.buttons;
                        wev.changed = MOUSE_BTN_LEFT;
                        win_push_event_locked(mw, &wev);
                    }
                    g_mouse_win_id = 0;
                }
            }
            if (mev.changed & (MOUSE_BTN_RIGHT | MOUSE_BTN_MIDDLE)) {
                struct gui_window *fw = find_win_by_id_locked(g_focused_id);
                bool hit_any_win = (hit_test_window_locked(mev.x, mev.y) != NULL);
                if ((mev.changed & MOUSE_BTN_RIGHT) && (mev.buttons & MOUSE_BTN_RIGHT) &&
                    !hit_any_win && mev.y < g_sh - TASKBAR_H && !g_start_open) {
                    if (g_ctx_open) damage_rect_locked(ctx_menu_rect());
                    if (g_cal_open) {
                        g_cal_open = false;
                        g_cal_hover = 0;
                        damage_rect_locked(cal_popup_rect());
                    }
                    g_ctx_x = mev.x;
                    g_ctx_y = mev.y;
                    if (g_ctx_x + CTX_MENU_W > g_sw) g_ctx_x = g_sw - CTX_MENU_W - 2;
                    if (g_ctx_y + CTX_MENU_H > g_sh - TASKBAR_H) g_ctx_y = g_sh - TASKBAR_H - CTX_MENU_H - 2;
                    if (g_ctx_x < 0) g_ctx_x = 0;
                    if (g_ctx_y < 0) g_ctx_y = 0;
                    g_ctx_open = true;
                    g_ctx_hover = -1;
                    damage_rect_locked(ctx_menu_rect());
                } else if (fw != NULL && !fw->minimized) {
                    struct g_rect cr = win_client_rect(fw);
                    if (point_in_rect(mev.x, mev.y, cr)) {
                        struct win_event wev;
                        memset(&wev, 0, sizeof(wev));
                        uint8_t btn = (mev.changed & MOUSE_BTN_RIGHT) ? MOUSE_BTN_RIGHT : MOUSE_BTN_MIDDLE;
                        wev.type = (mev.buttons & btn) ? WIN_EV_MOUSE_DOWN : WIN_EV_MOUSE_UP;
                        wev.mouse_x = mev.x - cr.x;
                        wev.mouse_y = mev.y - cr.y;
                        wev.buttons = mev.buttons;
                        wev.changed = btn;
                        win_push_event_locked(fw, &wev);
                    }
                }
            }
        }
        spin_unlock_irqrestore(&g_gui_lock, irq);
    }

    /* 2. Drain keyboard events (global shortcuts + strictly routed to focused window) */
    struct key_event kev;
    while (kbd_pop_event(&kev)) {
        bool is_super = (kev.keycode == KEY_SUPER_L || kev.keycode == KEY_SUPER_R);
        bool is_alt   = (kev.keycode == KEY_LALT || kev.keycode == KEY_RALT);

        /* Super/Win key tap toggles Start Menu; holding with another key taints it. */
        if (is_super) {
            if (kev.pressed) {
                g_super_down = true;
                g_super_tainted = false;
            } else {
                if (g_super_down && !g_super_tainted) {
                    uint64_t irq = spin_lock_irqsave(&g_gui_lock);
                    if (g_ctx_open) {
                        damage_rect_locked(ctx_menu_rect());
                        g_ctx_open = false;
                        g_ctx_hover = -1;
                    }
                    if (g_cal_open) {
                        damage_rect_locked(cal_popup_rect());
                        g_cal_open = false;
                        g_cal_hover = 0;
                    }
                    g_start_open = !g_start_open;
                    g_menu_hover = -1;
                    damage_rect_locked(start_menu_rect());
                    damage_rect_locked(start_btn_rect());
                    spin_unlock_irqrestore(&g_gui_lock, irq);
                    kprintf("[GUI] Super toggled Start Menu (%s)\n", g_start_open ? "open" : "closed");
                }
                g_super_down = false;
                g_super_tainted = false;
            }
            continue;
        }
        if (kev.pressed && g_super_down) {
            g_super_tainted = true;
        }

        /* Esc closes open context/Start/Calendar menu before reaching focused app. */
        if (kev.pressed && kev.keycode == KEY_ESC && !g_alt_tab_active) {
            bool closed_menu = false;
            uint64_t irq = spin_lock_irqsave(&g_gui_lock);
            if (g_ctx_open) {
                damage_rect_locked(ctx_menu_rect());
                g_ctx_open = false;
                g_ctx_hover = -1;
                closed_menu = true;
            } else if (g_cal_open) {
                damage_rect_locked(cal_popup_rect());
                g_cal_open = false;
                g_cal_hover = 0;
                closed_menu = true;
            } else if (g_start_open) {
                damage_rect_locked(start_menu_rect());
                damage_rect_locked(start_btn_rect());
                g_start_open = false;
                g_menu_hover = -1;
                closed_menu = true;
            }
            spin_unlock_irqrestore(&g_gui_lock, irq);
            if (closed_menu) {
                kprintf("[GUI] Esc closed menu\n");
                continue;
            }
        }

        /* Alt+Tab / Alt+Shift+Tab window switcher overlay. */
        if (kev.pressed && kev.keycode == KEY_TAB &&
            (kev.modifiers & KEY_MOD_ALT) && !(kev.modifiers & KEY_MOD_CTRL)) {
            uint64_t irq = spin_lock_irqsave(&g_gui_lock);
            if (g_zcount > 0) {
                bool back = (kev.modifiers & KEY_MOD_SHIFT) != 0;
                if (!g_alt_tab_active) {
                    if (g_ctx_open) {
                        damage_rect_locked(ctx_menu_rect());
                        g_ctx_open = false;
                        g_ctx_hover = -1;
                    }
                    if (g_cal_open) {
                struct g_rect calr = cal_popup_rect();
                int32_t nh = 0;
                if (point_in_rect(mev.x, mev.y, cal_prev_btn_rect(calr))) nh = 1;
                else if (point_in_rect(mev.x, mev.y, cal_next_btn_rect(calr))) nh = 2;
                else if (point_in_rect(mev.x, mev.y, cal_settings_btn_rect(calr))) nh = 3;
                if (nh != g_cal_hover) {
                    g_cal_hover = nh;
                    damage_rect_locked(calr);
                }
            }
            if (g_start_open) {
                        damage_rect_locked(start_menu_rect());
                        damage_rect_locked(start_btn_rect());
                        g_start_open = false;
                        g_menu_hover = -1;
                    }
                    g_alt_tab_count = 0;
                    if (g_focused_id != 0) {
                        struct gui_window *fw = find_win_by_id_locked(g_focused_id);
                        if (fw != NULL && fw->used) {
                            g_alt_tab_ids[g_alt_tab_count++] = fw->id;
                        }
                    }
                    for (int i = (int)g_zcount - 1; i >= 0; i--) {
                        struct gui_window *w = &g_wins[g_zorder[i]];
                        if (w->used && w->id != g_focused_id &&
                            g_alt_tab_count < GUI_MAX_WINDOWS) {
                            g_alt_tab_ids[g_alt_tab_count++] = w->id;
                        }
                    }
                    if (g_alt_tab_count > 0) {
                        g_alt_tab_active = true;
                        g_alt_tab_sel = (g_alt_tab_count > 1u)
                            ? (back ? (g_alt_tab_count - 1u) : 1u)
                            : 0u;
                    }
                } else {
                    damage_rect_locked(alt_tab_rect());
                    if (back) {
                        g_alt_tab_sel = (g_alt_tab_sel + g_alt_tab_count - 1u) % g_alt_tab_count;
                    } else {
                        g_alt_tab_sel = (g_alt_tab_sel + 1u) % g_alt_tab_count;
                    }
                }
                if (g_alt_tab_active) {
                    damage_rect_locked(alt_tab_rect());
                }
            }
            spin_unlock_irqrestore(&g_gui_lock, irq);
            continue;
        }

        if (g_alt_tab_active) {
            if (kev.pressed && kev.keycode == KEY_ESC) {
                uint64_t irq = spin_lock_irqsave(&g_gui_lock);
                damage_rect_locked(alt_tab_rect());
                g_alt_tab_active = false;
                g_alt_tab_count = 0;
                g_alt_tab_sel = 0;
                spin_unlock_irqrestore(&g_gui_lock, irq);
                continue;
            }
            if (!kev.pressed && is_alt && (kev.modifiers & KEY_MOD_ALT) == 0) {
                uint32_t old_focus = 0;
                uint32_t new_focus = 0;
                char sw_title[GUI_TITLE_MAX];
                sw_title[0] = '\0';
                uint64_t irq = spin_lock_irqsave(&g_gui_lock);
                damage_rect_locked(alt_tab_rect());
                old_focus = g_focused_id;
                if (g_alt_tab_sel < g_alt_tab_count) {
                    struct gui_window *sw = find_win_by_id_locked(g_alt_tab_ids[g_alt_tab_sel]);
                    if (sw != NULL) {
                        new_focus = sw->id;
                        strncpy(sw_title, sw->title, GUI_TITLE_MAX - 1);
                        sw_title[GUI_TITLE_MAX - 1] = '\0';
                        raise_win_locked(sw);
                    }
                }
                g_alt_tab_active = false;
                g_alt_tab_count = 0;
                g_alt_tab_sel = 0;
                /* If focus did not change, forward Alt UP so modifier never stays stuck. */
                if (new_focus != 0 && new_focus == old_focus) {
                    struct gui_window *fw = find_win_by_id_locked(new_focus);
                    if (fw != NULL && !fw->minimized) {
                        struct win_event wev;
                        memset(&wev, 0, sizeof(wev));
                        wev.type = WIN_EV_KEY_UP;
                        wev.keycode = kev.keycode;
                        wev.scancode = kev.scancode;
                        wev.extended = kev.extended;
                        wev.modifiers = kev.modifiers;
                        wev.ch = 0;
                        win_push_event_locked(fw, &wev);
                    }
                }
                spin_unlock_irqrestore(&g_gui_lock, irq);
                if (new_focus != 0) {
                    kprintf("[GUI] Alt+Tab switched to id=%u '%s'\n", new_focus, sw_title);
                }
                continue;
            }
            if (kev.pressed) {
                continue;
            }
        }

        /* Alt+F4 closes focused window (same flow as clicking X). */
        if (kev.pressed && kev.keycode == KEY_F4 && (kev.modifiers & KEY_MOD_ALT)) {
            uint64_t kp = 0;
            uint32_t kw = 0;
            uint64_t irq = spin_lock_irqsave(&g_gui_lock);
            struct gui_window *fw = find_win_by_id_locked(g_focused_id);
            if (fw != NULL) {
                request_close_win_locked(fw, &kp, &kw);
            }
            spin_unlock_irqrestore(&g_gui_lock, irq);
            if (kp != 0 && kill_count < GUI_MAX_WINDOWS) {
                kill_pids[kill_count] = kp;
                kill_wids[kill_count] = kw;
                kill_count++;
            }
            continue;
        }

        /* Ctrl+Alt+T opens a new Terminal. */
        if (kev.pressed && kev.keycode == KEY_T &&
            (kev.modifiers & KEY_MOD_CTRL) && (kev.modifiers & KEY_MOD_ALT)) {
            uint64_t irq = spin_lock_irqsave(&g_gui_lock);
            if (g_ctx_open) {
                damage_rect_locked(ctx_menu_rect());
                g_ctx_open = false;
                g_ctx_hover = -1;
            }
            if (g_cal_open) {
                struct g_rect calr = cal_popup_rect();
                int32_t nh = 0;
                if (point_in_rect(mev.x, mev.y, cal_prev_btn_rect(calr))) nh = 1;
                else if (point_in_rect(mev.x, mev.y, cal_next_btn_rect(calr))) nh = 2;
                else if (point_in_rect(mev.x, mev.y, cal_settings_btn_rect(calr))) nh = 3;
                if (nh != g_cal_hover) {
                    g_cal_hover = nh;
                    damage_rect_locked(calr);
                }
            }
            if (g_start_open) {
                damage_rect_locked(start_menu_rect());
                damage_rect_locked(start_btn_rect());
                g_start_open = false;
                g_menu_hover = -1;
            }
            spin_unlock_irqrestore(&g_gui_lock, irq);
            kprintf("[GUI] Ctrl+Alt+T launching Terminal\n");
            hotkey_spawn = "/initrd/bin/terminal.elf";
            continue;
        }

        if (kev.pressed && kev.keycode == KEY_F2) {
            kbd_toggle_layout();
            uint64_t irq = spin_lock_irqsave(&g_gui_lock);
            damage_rect_locked(layout_badge_rect());
            spin_unlock_irqrestore(&g_gui_lock, irq);
            continue;
        }
        if (kev.pressed && kev.keycode == KEY_F1 && (kev.modifiers & KEY_MOD_ALT)) {
            g_wants_shell = true;
            continue;
        }
        if (kev.pressed && kev.keycode == KEY_F9) {
            hotkey_spawn = "/initrd/tests/gui_crash.elf";
            continue;
        }
        if (kev.pressed && kev.keycode == KEY_F10) {
            hotkey_spawn = "/initrd/tests/gui_hung.elf";
            continue;
        }

        uint64_t irq = spin_lock_irqsave(&g_gui_lock);
        struct gui_window *fw = find_win_by_id_locked(g_focused_id);
        if (fw != NULL && !fw->minimized) {
            struct win_event wev;
            memset(&wev, 0, sizeof(wev));
            wev.type = kev.pressed ? WIN_EV_KEY_DOWN : WIN_EV_KEY_UP;
            wev.keycode = kev.keycode;
            wev.scancode = kev.scancode;
            wev.extended = kev.extended;
            wev.modifiers = kev.modifiers;
            wev.ch = kev.ch;
            win_push_event_locked(fw, &wev);
        }
        spin_unlock_irqrestore(&g_gui_lock, irq);
    }

    /* 3. Clock update & unresponsive app close timeout check */
    struct brunos_time_info ti;
    rtc_get_info(&ti);
    uint64_t clock_key = ((uint64_t)ti.second) |
                         ((uint64_t)ti.minute << 6) |
                         ((uint64_t)ti.hour << 12) |
                         ((uint64_t)ti.day << 17) |
                         ((uint64_t)ti.month << 22) |
                         ((uint64_t)(ti.year & 0xFFFu) << 26) |
                         ((uint64_t)((uint32_t)(ti.tz_offset_min + 1024)) << 38) |
                         ((uint64_t)ti.rtc_local << 50);
    uint64_t now_ms = pit_uptime_ms();

    bool check_mem = false;
    {
        uint64_t irq = spin_lock_irqsave(&g_gui_lock);
        if (clock_key != g_last_clock_key) {
            g_last_clock_key = clock_key;
            damage_rect_locked(clock_rect());
            if (g_cal_open) {
                damage_rect_locked(cal_popup_rect());
            }
        }
        for (uint32_t i = 0; i < GUI_MAX_WINDOWS; i++) {
            struct gui_window *w = &g_wins[i];
            if (w->used && w->close_requested && !w->kill_sent &&
                (now_ms - w->close_req_ms) >= UNRESP_TIMEOUT_MS &&
                (now_ms - w->last_poll_ms) >= UNRESP_TIMEOUT_MS) {
                w->kill_sent = true;
                if (kill_count < GUI_MAX_WINDOWS) {
                    kill_pids[kill_count] = w->owner_tid;
                    kill_wids[kill_count] = w->id;
                    kill_count++;
                }
            }
        }
        if (g_had_windows && g_zcount == 0 && !g_mem_checked) {
            g_mem_checked = true;
            check_mem = true;
        }
        spin_unlock_irqrestore(&g_gui_lock, irq);
    }

    /* Execute deferred actions outside g_gui_lock. */
    for (uint32_t i = 0; i < kill_count; i++) {
        kprintf("[GUI] Force-closing unresponsive window id=%u (pid=%lu)\n",
                kill_wids[i], kill_pids[i]);
        (void)thread_kill(kill_pids[i], -137);
    }
    if (hotkey_spawn != NULL) {
        (void)process_spawn_path(hotkey_spawn, 0, NULL);
    }
    if (menu_action >= 0) {
        execute_menu_action(menu_action);
    }
    if (g_pending_wall_apply) {
        g_pending_wall_apply = false;
        static const char *const wargv[3] = { "wallpaper", "--apply", NULL };
        (void)process_spawn_path("/initrd/bin/wallpaper.elf", 2, wargv);
    }
    if (check_mem) {
        sched_reap_zombies();
        kprintf("[GUI] Memory check: wins=0 pmm=%lu/%lu heap_used=%lu/%lu heap_free=%lu/%lu open_files=%lu\n",
                pmm_free_page_count(), g_base_pmm,
                (uint64_t)heap_used_bytes(), (uint64_t)g_base_heap_used,
                (uint64_t)heap_free_bytes(), (uint64_t)g_base_heap_free,
                vfs_open_file_count());
    }
}

void gui_shutdown(void) {
    uint64_t kill_pids[GUI_MAX_WINDOWS];
    uint32_t kill_count = 0;

    uint64_t irq = spin_lock_irqsave(&g_gui_lock);
    g_gui_active = false;
    for (uint32_t i = 0; i < GUI_MAX_WINDOWS; i++) {
        if (g_wins[i].used) {
            kill_pids[kill_count++] = g_wins[i].owner_tid;
        }
    }
    spin_unlock_irqrestore(&g_gui_lock, irq);

    for (uint32_t i = 0; i < kill_count; i++) {
        (void)thread_kill(kill_pids[i], -137);
    }
}

bool gui_is_active(void) {
    return g_gui_active;
}

bool gui_is_initialized(void) {
    return g_gui_initialized;
}

bool gui_wants_shell(void) {
    return g_wants_shell;
}

bool gui_wants_desktop(void) {
    return g_wants_desktop;
}

void gui_request_desktop(void) {
    uint64_t irq = spin_lock_irqsave(&g_gui_lock);
    g_wants_desktop = true;
    spin_unlock_irqrestore(&g_gui_lock, irq);
}

void gui_suspend(void) {
    uint64_t irq = spin_lock_irqsave(&g_gui_lock);
    g_gui_active = false;
    g_wants_shell = false;
    g_wants_desktop = false;
    g_start_open = false;
    g_ctx_open = false;
    g_ctx_hover = -1;
    g_cal_open = false;
    g_cal_hover = 0;
    g_dragging = false;
    g_mouse_win_id = 0;
    g_alt_tab_active = false;
    g_alt_tab_count = 0;
    g_alt_tab_sel = 0;
    g_super_down = false;
    g_super_tainted = false;
    spin_unlock_irqrestore(&g_gui_lock, irq);
}

void gui_resume(void) {
    if (!g_gui_initialized) {
        gui_init();
        return;
    }
    uint64_t now = pit_uptime_ms();
    uint64_t irq = spin_lock_irqsave(&g_gui_lock);
    g_gui_active = true;
    g_wants_shell = false;
    g_wants_desktop = false;
    g_start_open = false;
    for (uint32_t i = 0; i < GUI_MAX_WINDOWS; i++) {
        if (g_wins[i].used) {
            g_wins[i].last_poll_ms = now;
        }
    }
    g_dirty_count = 0;
    damage_locked(0, 0, g_sw, g_sh);
    spin_unlock_irqrestore(&g_gui_lock, irq);
    gui_compose();
    kprintf("[GUI] Returned to desktop (%u window(s) preserved)\n", g_zcount);
}

void gui_set_safe_mode(bool safe) {
    g_safe_mode = safe;
}

void gui_refresh_disk_status(void) {
    uint64_t irq = spin_lock_irqsave(&g_gui_lock);
    g_disk_mounted = vfs_disk_mounted();
    if (g_gui_active) {
        damage_locked(0, 0, g_sw, g_sh);
    }
    spin_unlock_irqrestore(&g_gui_lock, irq);
}

void gui_notify_time_changed(void) {
    uint64_t irq = spin_lock_irqsave(&g_gui_lock);
    g_last_clock_key = UINT64_MAX;
    if (g_gui_active) {
        damage_rect_locked(clock_rect());
    }
    spin_unlock_irqrestore(&g_gui_lock, irq);
}

void gui_force_unlock(void) {
    spin_force_unlock(&g_gui_lock);
}

void gui_fill_window_counts(struct brunos_proc_snapshot *snap) {
    if (snap == NULL) return;
    uint64_t irq = spin_lock_irqsave(&g_gui_lock);
    snap->total_windows = g_zcount;
    for (uint32_t i = 0; i < snap->count; i++) {
        uint64_t pid = snap->procs[i].pid;
        uint32_t wc = 0;
        for (uint32_t w = 0; w < GUI_MAX_WINDOWS; w++) {
            if (g_wins[w].used && g_wins[w].owner_tid == pid) {
                wc++;
            }
        }
        snap->procs[i].window_count = wc;
    }
    spin_unlock_irqrestore(&g_gui_lock, irq);
}

#include <brunos/fs.h>
#include <brunos/gui.h>
#include <brunos/syscall.h>
#include <brunos/theme.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define WIN_W       560
#define WIN_H       400
#define TEXT_MAX    16384
#define VIS_ROWS    19
#define VIS_COLS    66
#define TEXT_X      12
#define TEXT_Y      46
#define PROMPT_X    108
#define PROMPT_W    340
#define PROMPT_TX   114
#define PROMPT_VIS  41
#define BLINK_MS    500ULL

static struct brunos_theme g_theme;

#define BG          (g_theme.win_bg)
#define TOOLBAR     (g_theme.panel_bg)
#define EDITOR_BG   (g_theme.panel_bg)
#define BORDER      (g_theme.border_inactive)
#define ACCENT      (g_theme.accent)
#define BTN_BG      (g_theme.btn_bg)
#define SAVE_BG     (g_theme.title_active)
#define WARN_BG     0x007C2D12u
#define WHITE       (g_theme.btn_text)
#define FG          (g_theme.text_primary)
#define MUTED       (g_theme.text_muted)

enum ui_mode { MODE_EDIT = 0, MODE_OPEN_PROMPT = 1, MODE_SAVE_PROMPT = 2, MODE_UNSAVED = 3 };
enum pending_act { ACT_NONE = 0, ACT_NEW = 1, ACT_OPEN = 2, ACT_CLOSE = 3 };

static struct win_info g_win;
static char g_text[TEXT_MAX];
static int g_len = 0;
static int g_cursor = 0;
static int g_scroll_row = 0;
static bool g_modified = false;
static char g_path[VFS_PATH_MAX] = "";
static char g_status[72] = "New file";
static bool g_has_disk = false;

static void save_editor_cfg(void) {
    if (!g_has_disk) return;
    int64_t fd = open("/disk/System/editor.cfg", O_CREAT | O_WRONLY | O_TRUNC);
    if (fd < 0) return;
    char buf[VFS_PATH_MAX + 32];
    int n = snprintf(buf, sizeof(buf), "last_file=%s\n", g_path);
    if (n > 0) (void)write((int)fd, buf, (size_t)n);
    close((int)fd);
}

static void load_editor_cfg(char out_last[VFS_PATH_MAX]) {
    out_last[0] = '\0';
    if (!g_has_disk) return;
    int64_t fd = open("/disk/System/editor.cfg", O_RDONLY);
    if (fd < 0) return;
    char buf[VFS_PATH_MAX + 32];
    int64_t n = read((int)fd, buf, sizeof(buf) - 1);
    close((int)fd);
    if (n <= 0) return;
    buf[n] = '\0';
    if (strncmp(buf, "last_file=", 10) == 0) {
        char *val = buf + 10;
        size_t len = strlen(val);
        while (len > 0 && (val[len - 1] == '\n' || val[len - 1] == '\r')) val[--len] = '\0';
        strncpy(out_last, val, VFS_PATH_MAX - 1);
        out_last[VFS_PATH_MAX - 1] = '\0';
    }
}

static enum ui_mode g_mode = MODE_EDIT;
static enum pending_act g_pending = ACT_NONE;
static char g_pbuf[VFS_PATH_MAX];
static int g_plen = 0;
static int g_pcursor = 0;
static int g_pscroll = 0;
static bool g_focused = true;
static uint64_t g_blink_base_ms = 0;
static bool g_cursor_vis = true;
static bool g_sel_all = false;

static void blink_reset(void) {
    g_blink_base_ms = sys_uptime_ms();
    g_cursor_vis = true;
}

static bool compute_blink_vis(void) {
    if (!g_focused) return false;
    return (((sys_uptime_ms() - g_blink_base_ms) / BLINK_MS) % 2ULL) == 0ULL;
}

static void ensure_prompt_visible(void) {
    if (g_pcursor < g_pscroll) g_pscroll = g_pcursor;
    if (g_pcursor > g_pscroll + PROMPT_VIS) g_pscroll = g_pcursor - PROMPT_VIS;
    if (g_pscroll < 0) g_pscroll = 0;
}

static void ensure_cursor_visible(void);

static void click_to_text_cursor(int32_t mx, int32_t my) {
    int target_r = g_scroll_row + (my - TEXT_Y) / FONT_HEIGHT;
    int target_c = (mx - TEXT_X + FONT_WIDTH / 2) / FONT_WIDTH;
    if (target_r < 0) target_r = 0;
    if (target_c < 0) target_c = 0;

    int r = 0, c = 0;
    for (int i = 0; i <= g_len; i++) {
        if (r == target_r && (c == target_c || i == g_len || g_text[i] == '\n')) {
            g_cursor = i;
            ensure_cursor_visible();
            blink_reset();
            return;
        }
        if (i < g_len) {
            if (g_text[i] == '\n') { r++; c = 0; }
            else c++;
        }
    }
    g_cursor = g_len;
    ensure_cursor_visible();
    blink_reset();
}

static void compute_cursor_rc(int pos, int *out_row, int *out_col) {
    int r = 0, c = 0;
    for (int i = 0; i < pos; i++) {
        if (g_text[i] == '\n') { r++; c = 0; }
        else c++;
    }
    *out_row = r;
    *out_col = c;
}

static void ensure_cursor_visible(void) {
    int r = 0, c = 0;
    compute_cursor_rc(g_cursor, &r, &c);
    (void)c;
    if (r < g_scroll_row) g_scroll_row = r;
    if (r >= g_scroll_row + VIS_ROWS) g_scroll_row = r - VIS_ROWS + 1;
}

static void load_file(const char *path) {
    int64_t fd = open(path, O_RDONLY);
    if (fd < 0) {
        snprintf(g_status, sizeof(g_status), "Open failed (err=%ld)", fd);
        return;
    }
    g_len = 0;
    int64_t n;
    while (g_len < TEXT_MAX - 1 && (n = read((int)fd, g_text + g_len, (size_t)(TEXT_MAX - 1 - g_len))) > 0) {
        g_len += (int)n;
    }
    close((int)fd);
    g_text[g_len] = '\0';
    g_cursor = 0;
    g_scroll_row = 0;
    g_modified = false;
    strncpy(g_path, path, VFS_PATH_MAX - 1);
    g_path[VFS_PATH_MAX - 1] = '\0';
    snprintf(g_status, sizeof(g_status), "Loaded %d B", g_len);
    save_editor_cfg();
}

static bool save_file(const char *path) {
    int64_t fd = open(path, O_CREAT | O_WRONLY | O_TRUNC);
    if (fd < 0) {
        snprintf(g_status, sizeof(g_status), "Save failed (err=%ld)", fd);
        return false;
    }
    int written = 0;
    while (written < g_len) {
        int64_t n = write((int)fd, g_text + written, (size_t)(g_len - written));
        if (n <= 0) {
            close((int)fd);
            snprintf(g_status, sizeof(g_status), "Write error (%ld)", n);
            return false;
        }
        written += (int)n;
    }
    close((int)fd);
    strncpy(g_path, path, VFS_PATH_MAX - 1);
    g_path[VFS_PATH_MAX - 1] = '\0';
    g_modified = false;
    snprintf(g_status, sizeof(g_status), "Saved %d B", g_len);
    save_editor_cfg();
    return true;
}

static void insert_char(char ch) {
    if (g_len >= TEXT_MAX - 1) return;
    memmove(g_text + g_cursor + 1, g_text + g_cursor, (size_t)(g_len - g_cursor));
    g_text[g_cursor++] = ch;
    g_len++;
    g_text[g_len] = '\0';
    g_modified = true;
    ensure_cursor_visible();
}

static void delete_before(void) {
    if (g_cursor <= 0) return;
    memmove(g_text + g_cursor - 1, g_text + g_cursor, (size_t)(g_len - g_cursor));
    g_cursor--;
    g_len--;
    g_text[g_len] = '\0';
    g_modified = true;
    ensure_cursor_visible();
}

static void delete_at(void) {
    if (g_cursor >= g_len) return;
    memmove(g_text + g_cursor, g_text + g_cursor + 1, (size_t)(g_len - g_cursor - 1));
    g_len--;
    g_text[g_len] = '\0';
    g_modified = true;
}

static void move_vert(int delta) {
    int cur_r = 0, cur_c = 0;
    compute_cursor_rc(g_cursor, &cur_r, &cur_c);
    int target_r = cur_r + delta;
    if (target_r < 0) return;

    int r = 0, c = 0;
    for (int i = 0; i <= g_len; i++) {
        if (r == target_r && (c == cur_c || i == g_len || g_text[i] == '\n')) {
            g_cursor = i;
            ensure_cursor_visible();
            return;
        }
        if (i < g_len) {
            if (g_text[i] == '\n') { r++; c = 0; }
            else c++;
        }
    }
}

static void render_btn(int32_t x, int32_t y, int32_t w, const char *lbl, uint32_t bg) {
    gfx_fill_rect(&g_win, x, y, w, 24, bg);
    int32_t tx = x + (w - (int32_t)strlen(lbl) * FONT_WIDTH) / 2;
    if (tx < x + 2) tx = x + 2;
    gfx_draw_text(&g_win, tx, y + 4, lbl, WHITE, bg);
}

static void render(void) {
    gfx_fill_rect(&g_win, 0, 0, WIN_W, WIN_H, BG);

    /* Toolbar */
    gfx_fill_rect(&g_win, 0, 0, WIN_W, 36, TOOLBAR);
    render_btn(8,   6, 48, "New",  BTN_BG);
    render_btn(62,  6, 54, "Open", BTN_BG);
    render_btn(122, 6, 54, "Save", SAVE_BG);

    char title[80];
    snprintf(title, sizeof(title), "%s%s",
             (g_path[0] != '\0') ? g_path : "(untitled)",
             g_modified ? " *" : "");
    gfx_draw_text(&g_win, 190, 10, title, g_modified ? 0x00FBBF24u : ACCENT, TOOLBAR);

    /* Editor area */
    gfx_fill_rect(&g_win, 8, 42, WIN_W - 16, VIS_ROWS * FONT_HEIGHT + 12, EDITOR_BG);
    gfx_draw_border(&g_win, 8, 42, WIN_W - 16, VIS_ROWS * FONT_HEIGHT + 12, BORDER);

    int r = 0, c = 0;
    for (int i = 0; i < g_len; i++) {
        char ch = g_text[i];
        if (ch == '\n') { r++; c = 0; continue; }
        if (r >= g_scroll_row && r < g_scroll_row + VIS_ROWS && c < VIS_COLS) {
            gfx_draw_char(&g_win, TEXT_X + c * FONT_WIDTH,
                          TEXT_Y + (r - g_scroll_row) * FONT_HEIGHT,
                          ch, FG, g_sel_all ? 0x001D4ED8u : EDITOR_BG);
        }
        c++;
    }

    int cr = 0, cc = 0;
    compute_cursor_rc(g_cursor, &cr, &cc);
    if (g_mode == MODE_EDIT && g_focused && g_cursor_vis &&
        cr >= g_scroll_row && cr < g_scroll_row + VIS_ROWS && cc < VIS_COLS) {
        gfx_fill_rect(&g_win, TEXT_X + cc * FONT_WIDTH,
                      TEXT_Y + (cr - g_scroll_row) * FONT_HEIGHT + 1,
                      2, FONT_HEIGHT - 2, ACCENT);
    }

    /* Bottom bar: unsaved warning, prompt, or status */
    if (g_mode == MODE_UNSAVED) {
        gfx_fill_rect(&g_win, 0, WIN_H - 42, WIN_W, 42, WARN_BG);
        gfx_draw_text(&g_win, 12, WIN_H - 29, "Unsaved changes!", WHITE, WARN_BG);
        render_btn(240, WIN_H - 33, 62, "Save",    SAVE_BG);
        render_btn(310, WIN_H - 33, 76, "Discard", 0x00DC2626u);
        render_btn(394, WIN_H - 33, 70, "Cancel",  BTN_BG);
    } else if (g_mode == MODE_OPEN_PROMPT || g_mode == MODE_SAVE_PROMPT) {
        const char *lbl = (g_mode == MODE_OPEN_PROMPT) ? "Open path: " : "Save path: ";
        gfx_fill_rect(&g_win, 0, WIN_H - 42, WIN_W, 42, TOOLBAR);
        gfx_draw_text(&g_win, 12, WIN_H - 29, lbl, ACCENT, TOOLBAR);
        gfx_fill_rect(&g_win, PROMPT_X, WIN_H - 33, PROMPT_W, 24, EDITOR_BG);
        gfx_draw_border(&g_win, PROMPT_X, WIN_H - 33, PROMPT_W, 24, ACCENT);
        char pvis[PROMPT_VIS + 1];
        int avail = g_plen - g_pscroll;
        if (avail < 0) avail = 0;
        if (avail > PROMPT_VIS) avail = PROMPT_VIS;
        if (avail > 0) memcpy(pvis, g_pbuf + g_pscroll, (size_t)avail);
        pvis[avail] = '\0';
        gfx_draw_text(&g_win, PROMPT_TX, WIN_H - 29, pvis, WHITE, EDITOR_BG);
        if (g_focused && g_cursor_vis) {
            int pcc = g_pcursor - g_pscroll;
            if (pcc >= 0 && pcc <= PROMPT_VIS) {
                gfx_fill_rect(&g_win, PROMPT_TX + pcc * FONT_WIDTH,
                              WIN_H - 29, 2, FONT_HEIGHT - 2, ACCENT);
            }
        }
        gfx_draw_text(&g_win, 458, WIN_H - 29, "Enter/Esc", MUTED, TOOLBAR);
    } else {
        gfx_fill_rect(&g_win, 0, WIN_H - 34, WIN_W, 34, TOOLBAR);
        gfx_draw_text(&g_win, 12, WIN_H - 25, g_status, FG, TOOLBAR);
        char pos[32];
        snprintf(pos, sizeof(pos), "Ln %d Col %d", cr + 1, cc + 1);
        gfx_draw_text(&g_win, WIN_W - 120, WIN_H - 25, pos, MUTED, TOOLBAR);
    }
    gfx_draw_border(&g_win, 0, 0, WIN_W, WIN_H, BORDER);
    (void)win_present(g_win.id, NULL);
}

static void start_prompt(enum ui_mode m, const char *init) {
    g_mode = m;
    g_pbuf[0] = '\0';
    g_plen = 0;
    g_pcursor = 0;
    g_pscroll = 0;
    if (init != NULL) {
        strncpy(g_pbuf, init, sizeof(g_pbuf) - 1);
        g_pbuf[sizeof(g_pbuf) - 1] = '\0';
        g_plen = (int)strlen(g_pbuf);
        g_pcursor = g_plen;
        ensure_prompt_visible();
    }
    blink_reset();
}

static bool perform_pending(void) {
    enum pending_act act = g_pending;
    g_pending = ACT_NONE;
    if (act == ACT_NEW) {
        g_len = 0; g_cursor = 0; g_scroll_row = 0;
        g_text[0] = '\0'; g_path[0] = '\0'; g_modified = false;
        strcpy(g_status, "New file");
    } else if (act == ACT_OPEN) {
        start_prompt(MODE_OPEN_PROMPT, (g_path[0] != '\0') ? g_path : (g_has_disk ? "/disk/Notes/" : ""));
    } else if (act == ACT_CLOSE) {
        return true; /* exit app */
    }
    return false;
}

static bool request_action(enum pending_act act) {
    if (g_modified) {
        g_pending = act;
        g_mode = MODE_UNSAVED;
        return false;
    }
    g_pending = act;
    return perform_pending();
}

int main(int argc, char **argv) {
    (void)theme_get(&g_theme);
    if (win_create(240, 80, WIN_W, WIN_H, "Text Editor", &g_win) < 0) {
        return 1;
    }
    struct vfs_stat disk_st;
    if (stat("/disk", &disk_st) == 0 && disk_st.type == VFS_TYPE_DIR) {
        g_has_disk = true;
        (void)mkdir("/disk/Notes");
        (void)mkdir("/disk/System");
    }
    if (argc > 1 && argv[1] != NULL && argv[1][0] != '\0') {
        load_file(argv[1]);
    } else if (g_has_disk) {
        char last_file[VFS_PATH_MAX];
        load_editor_cfg(last_file);
        if (last_file[0] != '\0') {
            snprintf(g_status, sizeof(g_status), "Last: %s", last_file);
        }
    }
    blink_reset();
    render();

    bool exit_app = false;
    while (!exit_app) {
        struct win_event ev;
        int64_t r = win_wait_event(g_win.id, &ev, 80);
        if (r < 0) break;
        if (r == 0) {
            bool vis = compute_blink_vis();
            struct brunos_theme nt;
            if (theme_get(&nt) == 0 && nt.generation != g_theme.generation) {
                g_theme = nt;
                render();
            }
            if (vis != g_cursor_vis) {
                g_cursor_vis = vis;
                if (g_mode == MODE_EDIT || g_mode == MODE_OPEN_PROMPT || g_mode == MODE_SAVE_PROMPT) {
                    render();
                }
            }
            continue;
        }

        if (ev.type == WIN_EV_CLOSE) {
            exit_app = request_action(ACT_CLOSE);
        } else if (ev.type == WIN_EV_FOCUS_IN) {
            g_focused = true;
            blink_reset();
        } else if (ev.type == WIN_EV_FOCUS_OUT) {
            g_focused = false;
            g_cursor_vis = false;
        } else if (ev.type == WIN_EV_KEY_DOWN) {
            blink_reset();
            if (g_mode == MODE_UNSAVED) {
                if (ev.keycode == KEY_ESC) { g_mode = MODE_EDIT; g_pending = ACT_NONE; }
                else if (ev.ch == 'd' || ev.ch == 'D') { g_mode = MODE_EDIT; exit_app = perform_pending(); }
                else if (ev.ch == 's' || ev.ch == 'S') {
                    if (g_path[0] != '\0' && save_file(g_path)) {
                        g_mode = MODE_EDIT; exit_app = perform_pending();
                    } else {
                        start_prompt(MODE_SAVE_PROMPT, g_path);
                    }
                }
            } else if (g_mode == MODE_OPEN_PROMPT || g_mode == MODE_SAVE_PROMPT) {
                if (ev.keycode == KEY_ESC) { g_mode = MODE_EDIT; g_pending = ACT_NONE; }
                else if (ev.keycode == KEY_ENTER) {
                    if (g_mode == MODE_OPEN_PROMPT) {
                        if (g_plen > 0) load_file(g_pbuf);
                        g_mode = MODE_EDIT;
                    } else {
                        if (g_plen > 0 && save_file(g_pbuf)) {
                            g_mode = MODE_EDIT;
                            exit_app = perform_pending();
                        } else {
                            g_mode = MODE_EDIT;
                        }
                    }
                } else if (ev.keycode == KEY_LEFT) {
                    if (g_pcursor > 0) { g_pcursor--; ensure_prompt_visible(); }
                } else if (ev.keycode == KEY_RIGHT) {
                    if (g_pcursor < g_plen) { g_pcursor++; ensure_prompt_visible(); }
                } else if (ev.keycode == KEY_HOME) {
                    g_pcursor = 0; ensure_prompt_visible();
                } else if (ev.keycode == KEY_END) {
                    g_pcursor = g_plen; ensure_prompt_visible();
                } else if (ev.keycode == KEY_DELETE) {
                    if (g_pcursor < g_plen) {
                        memmove(g_pbuf + g_pcursor, g_pbuf + g_pcursor + 1,
                                (size_t)(g_plen - g_pcursor - 1));
                        g_plen--;
                        g_pbuf[g_plen] = '\0';
                        ensure_prompt_visible();
                    }
                } else if (ev.ch == '\b') {
                    if (g_pcursor > 0) {
                        memmove(g_pbuf + g_pcursor - 1, g_pbuf + g_pcursor,
                                (size_t)(g_plen - g_pcursor));
                        g_pcursor--;
                        g_plen--;
                        g_pbuf[g_plen] = '\0';
                        ensure_prompt_visible();
                    }
                } else if ((ev.ch >= 0x20 && ev.ch <= 0x7E) || ev.ch >= 0xA0) {
                    if (g_plen < (int)sizeof(g_pbuf) - 1) {
                        memmove(g_pbuf + g_pcursor + 1, g_pbuf + g_pcursor,
                                (size_t)(g_plen - g_pcursor));
                        g_pbuf[g_pcursor++] = (char)ev.ch;
                        g_plen++;
                        g_pbuf[g_plen] = '\0';
                        ensure_prompt_visible();
                    }
                }
            } else {
                if ((ev.modifiers & KEY_MOD_CTRL) && ev.keycode == KEY_S) {
                    if (g_path[0] != '\0') (void)save_file(g_path);
                    else start_prompt(MODE_SAVE_PROMPT, g_has_disk ? "/disk/Notes/" : "");
                } else if ((ev.modifiers & KEY_MOD_CTRL) && ev.keycode == KEY_N) {
                    g_sel_all = false;
                    exit_app = request_action(ACT_NEW);
                } else if ((ev.modifiers & KEY_MOD_CTRL) && ev.keycode == KEY_O) {
                    g_sel_all = false;
                    exit_app = request_action(ACT_OPEN);
                } else if ((ev.modifiers & KEY_MOD_CTRL) && ev.keycode == KEY_A) {
                    g_sel_all = (g_len > 0);
                } else if (ev.keycode == KEY_LEFT) {
                    g_sel_all = false;
                    if (g_cursor > 0) { g_cursor--; ensure_cursor_visible(); }
                } else if (ev.keycode == KEY_RIGHT) {
                    g_sel_all = false;
                    if (g_cursor < g_len) { g_cursor++; ensure_cursor_visible(); }
                } else if (ev.keycode == KEY_UP) {
                    g_sel_all = false;
                    move_vert(-1);
                } else if (ev.keycode == KEY_DOWN) {
                    g_sel_all = false;
                    move_vert(1);
                } else if (ev.keycode == KEY_HOME) {
                    g_sel_all = false;
                    while (g_cursor > 0 && g_text[g_cursor - 1] != '\n') g_cursor--;
                } else if (ev.keycode == KEY_END) {
                    g_sel_all = false;
                    while (g_cursor < g_len && g_text[g_cursor] != '\n') g_cursor++;
                } else if (ev.keycode == KEY_DELETE) {
                    if (g_sel_all) {
                        g_len = 0; g_cursor = 0; g_scroll_row = 0; g_text[0] = '\0';
                        g_sel_all = false; g_modified = true;
                    } else {
                        delete_at();
                    }
                } else if (ev.ch == '\b') {
                    if (g_sel_all) {
                        g_len = 0; g_cursor = 0; g_scroll_row = 0; g_text[0] = '\0';
                        g_sel_all = false; g_modified = true;
                    } else {
                        delete_before();
                    }
                } else if (ev.ch == '\n') {
                    if (g_sel_all) {
                        g_len = 0; g_cursor = 0; g_scroll_row = 0; g_text[0] = '\0';
                        g_sel_all = false; g_modified = true;
                    }
                    insert_char('\n');
                } else if (ev.ch == '\t') {
                    if (g_sel_all) {
                        g_len = 0; g_cursor = 0; g_scroll_row = 0; g_text[0] = '\0';
                        g_sel_all = false; g_modified = true;
                    }
                    insert_char(' '); insert_char(' ');
                } else if (!(ev.modifiers & KEY_MOD_CTRL) &&
                           ((ev.ch >= 0x20 && ev.ch <= 0x7E) || ev.ch >= 0xA0)) {
                    if (g_sel_all) {
                        g_len = 0; g_cursor = 0; g_scroll_row = 0; g_text[0] = '\0';
                        g_sel_all = false; g_modified = true;
                    }
                    insert_char((char)ev.ch);
                }
            }
        } else if (ev.type == WIN_EV_MOUSE_DOWN && (ev.changed & MOUSE_BTN_LEFT)) {
            if (g_mode == MODE_UNSAVED && ev.mouse_y >= WIN_H - 42) {
                if (ev.mouse_x >= 240 && ev.mouse_x < 302) {
                    if (g_path[0] != '\0' && save_file(g_path)) {
                        g_mode = MODE_EDIT; exit_app = perform_pending();
                    } else {
                        start_prompt(MODE_SAVE_PROMPT, g_path);
                    }
                } else if (ev.mouse_x >= 310 && ev.mouse_x < 386) {
                    g_mode = MODE_EDIT; exit_app = perform_pending();
                } else if (ev.mouse_x >= 394 && ev.mouse_x < 464) {
                    g_mode = MODE_EDIT; g_pending = ACT_NONE;
                }
            } else if ((g_mode == MODE_OPEN_PROMPT || g_mode == MODE_SAVE_PROMPT) &&
                       ev.mouse_x >= PROMPT_X && ev.mouse_x < PROMPT_X + PROMPT_W &&
                       ev.mouse_y >= WIN_H - 33 && ev.mouse_y < WIN_H - 9) {
                int col = (ev.mouse_x - PROMPT_TX + FONT_WIDTH / 2) / FONT_WIDTH;
                if (col < 0) col = 0;
                int np = g_pscroll + col;
                if (np > g_plen) np = g_plen;
                g_pcursor = np;
                blink_reset();
            } else if (ev.mouse_y < 36) {
                if (ev.mouse_x >= 8 && ev.mouse_x < 56) exit_app = request_action(ACT_NEW);
                else if (ev.mouse_x >= 62 && ev.mouse_x < 116) exit_app = request_action(ACT_OPEN);
                else if (ev.mouse_x >= 122 && ev.mouse_x < 176) {
                    if (g_path[0] != '\0') (void)save_file(g_path);
                    else start_prompt(MODE_SAVE_PROMPT, g_has_disk ? "/disk/Notes/" : "");
                }
            } else if (g_mode == MODE_EDIT &&
                       ev.mouse_x >= 8 && ev.mouse_x < WIN_W - 8 &&
                       ev.mouse_y >= 42 && ev.mouse_y < 42 + VIS_ROWS * FONT_HEIGHT + 12) {
                g_sel_all = false;
                click_to_text_cursor(ev.mouse_x, ev.mouse_y);
            }
        }
        if (!exit_app) render();
    }

    (void)win_destroy(g_win.id);
    return 0;
}

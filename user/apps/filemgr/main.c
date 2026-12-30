#include <brunos/fs.h>
#include <brunos/gui.h>
#include <brunos/syscall.h>
#include <brunos/theme.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#define WIN_W       520
#define WIN_H       380
#define MAX_ENTRIES 64
#define ROW_H       22
#define LIST_Y      68
#define LIST_ROWS   12
#define PROMPT_BW   260
#define PROMPT_VIS  31
#define BLINK_MS    500ULL

static struct brunos_theme g_theme;

#define BG          (g_theme.win_bg)
#define TOOLBAR     (g_theme.panel_bg)
#define CARD        (g_theme.panel_bg)
#define BORDER      (g_theme.border_inactive)
#define SEL_BG      (g_theme.accent)
#define ACCENT      (g_theme.accent)
#define BTN_BG      (g_theme.btn_bg)
#define DANGER_BG   0x00991B1Bu
#define WHITE       (g_theme.btn_text)
#define FG          (g_theme.text_primary)
#define MUTED       (g_theme.text_muted)

struct fm_entry {
    char name[VFS_NAME_MAX];
    uint32_t type;
    uint64_t size;
};

enum prompt_mode { PM_NONE = 0, PM_MKDIR = 1, PM_NEWFILE = 2, PM_RENAME = 3, PM_CONFIRM_DEL = 4 };

static struct win_info g_win;
static char g_cwd[VFS_PATH_MAX] = "/";
static struct fm_entry g_entries[MAX_ENTRIES];
static int g_count = 0;
static int g_sel = 0;
static int g_scroll = 0;
static char g_status[80] = "Ready";
static enum prompt_mode g_pmode = PM_NONE;
static char g_pbuf[64];
static int g_plen = 0;
static int g_pcursor = 0;
static int g_pscroll = 0;
static bool g_focused = true;
static uint64_t g_blink_base_ms = 0;
static bool g_cursor_vis = true;
static int g_last_click_idx = -1;
static uint64_t g_last_click_ms = 0;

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

static const char *prompt_label(void) {
    return (g_pmode == PM_MKDIR) ? "New Dir: " :
           (g_pmode == PM_NEWFILE ? "New File: " : "Rename to: ");
}

static void join_path(const char *dir, const char *name, char out[VFS_PATH_MAX]) {
    if (strcmp(dir, "/") == 0) {
        snprintf(out, VFS_PATH_MAX, "/%s", name);
    } else {
        snprintf(out, VFS_PATH_MAX, "%s/%s", dir, name);
    }
}

static void parent_dir(char path[VFS_PATH_MAX]) {
    size_t len = strlen(path);
    if (len <= 1) return;
    while (len > 1 && path[len - 1] != '/') len--;
    if (len > 1) len--;
    path[len] = '\0';
}

static void load_dir(void) {
    g_count = 0;
    int64_t fd = open(g_cwd, O_RDONLY);
    if (fd < 0) {
        snprintf(g_status, sizeof(g_status), "open failed (err=%ld)", fd);
        return;
    }
    struct vfs_dirent ent;
    while (g_count < MAX_ENTRIES && readdir((int)fd, &ent) == 1) {
        strncpy(g_entries[g_count].name, ent.name, VFS_NAME_MAX - 1);
        g_entries[g_count].name[VFS_NAME_MAX - 1] = '\0';
        g_entries[g_count].type = ent.type;
        g_entries[g_count].size = ent.size;
        g_count++;
    }
    close((int)fd);

    /* Sort: dirs first, then alphabetical. */
    for (int i = 0; i < g_count; i++) {
        for (int j = i + 1; j < g_count; j++) {
            bool swap = false;
            if (g_entries[i].type != g_entries[j].type) {
                swap = (g_entries[j].type == VFS_TYPE_DIR);
            } else {
                swap = (strcmp(g_entries[j].name, g_entries[i].name) < 0);
            }
            if (swap) {
                struct fm_entry tmp = g_entries[i];
                g_entries[i] = g_entries[j];
                g_entries[j] = tmp;
            }
        }
    }

    if (g_sel >= g_count) g_sel = (g_count > 0) ? g_count - 1 : 0;
    g_scroll = 0;
    snprintf(g_status, sizeof(g_status), "%d item(s)", g_count);
}

static bool is_image_file(const char *name) {
    const char *dot = strrchr(name, '.');
    if (dot == NULL) return false;
    return strcasecmp(dot, ".png") == 0 ||
           strcasecmp(dot, ".jpg") == 0 ||
           strcasecmp(dot, ".jpeg") == 0 ||
           strcasecmp(dot, ".bmp") == 0;
}

static void open_selected(void) {
    if (g_count == 0 || g_sel < 0 || g_sel >= g_count) return;
    char full[VFS_PATH_MAX];
    join_path(g_cwd, g_entries[g_sel].name, full);
    if (g_entries[g_sel].type == VFS_TYPE_DIR) {
        strcpy(g_cwd, full);
        load_dir();
    } else if (is_image_file(g_entries[g_sel].name)) {
        const char *argv[3] = { "imgview", full, NULL };
        int64_t pid = spawn("/initrd/bin/imgview.elf", argv);
        if (pid < 0) {
            snprintf(g_status, sizeof(g_status), "spawn imgview err=%ld", pid);
        } else {
            snprintf(g_status, sizeof(g_status), "Viewing %s", g_entries[g_sel].name);
        }
    } else {
        const char *argv[3] = { "editor", full, NULL };
        int64_t pid = spawn("/initrd/bin/editor.elf", argv);
        if (pid < 0) {
            snprintf(g_status, sizeof(g_status), "spawn editor err=%ld", pid);
        } else {
            snprintf(g_status, sizeof(g_status), "Opened %s", g_entries[g_sel].name);
        }
    }
}

static void delete_selected(void) {
    if (g_count == 0 || g_sel < 0 || g_sel >= g_count) return;
    char full[VFS_PATH_MAX];
    join_path(g_cwd, g_entries[g_sel].name, full);
    int64_t r = unlink(full);
    if (r < 0) {
        snprintf(g_status, sizeof(g_status), "delete failed (err=%ld)", r);
    } else {
        snprintf(g_status, sizeof(g_status), "Deleted %s", g_entries[g_sel].name);
        load_dir();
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
    render_btn(8,   6, 42, "Up",       BTN_BG);
    render_btn(56,  6, 74, "New Dir",  BTN_BG);
    render_btn(136, 6, 82, "New File", BTN_BG);
    render_btn(224, 6, 66, "Rename",   BTN_BG);
    render_btn(296, 6, 66, "Delete",   DANGER_BG);
    render_btn(368, 6, 54, "Open",     SEL_BG);

    /* Path bar */
    gfx_fill_rect(&g_win, 8, 42, WIN_W - 16, 22, CARD);
    gfx_draw_border(&g_win, 8, 42, WIN_W - 16, 22, BORDER);
    gfx_draw_text(&g_win, 14, 45, g_cwd, ACCENT, CARD);

    /* Directory listing */
    gfx_fill_rect(&g_win, 8, LIST_Y, WIN_W - 16, LIST_ROWS * ROW_H + 4, CARD);
    gfx_draw_border(&g_win, 8, LIST_Y, WIN_W - 16, LIST_ROWS * ROW_H + 4, BORDER);

    for (int i = 0; i < LIST_ROWS; i++) {
        int idx = g_scroll + i;
        if (idx >= g_count) break;
        int32_t ry = LIST_Y + 2 + i * ROW_H;
        uint32_t rbg = (idx == g_sel) ? SEL_BG : CARD;
        gfx_fill_rect(&g_win, 9, ry, WIN_W - 18, ROW_H, rbg);

        if (g_entries[idx].type == VFS_TYPE_DIR) {
            gfx_fill_rect(&g_win, 16, ry + 5, 14, 11, 0x00F59E0Bu);
            gfx_fill_rect(&g_win, 16, ry + 3, 7, 3, 0x00FBBF24u);
            gfx_draw_text(&g_win, 38, ry + 3, g_entries[idx].name,
                          (idx == g_sel) ? WHITE : ACCENT, rbg);
        } else {
            gfx_fill_rect(&g_win, 18, ry + 4, 11, 14, 0x00CBD5E1u);
            gfx_draw_text(&g_win, 38, ry + 3, g_entries[idx].name, WHITE, rbg);
            char sz[24];
            snprintf(sz, sizeof(sz), "%lu B", g_entries[idx].size);
            gfx_draw_text(&g_win, WIN_W - 108, ry + 3, sz,
                          (idx == g_sel) ? WHITE : MUTED, rbg);
        }
    }
    if (g_count == 0) {
        gfx_draw_text(&g_win, 18, LIST_Y + 10, "(empty directory)", MUTED, CARD);
    }

    /* Bottom prompt or status bar */
    if (g_pmode == PM_CONFIRM_DEL) {
        char msg[128];
        const char *nm = (g_count > 0 && g_sel >= 0 && g_sel < g_count) ? g_entries[g_sel].name : "";
        snprintf(msg, sizeof(msg), "Delete '%s'? [Enter/Y=Yes  Esc/N=No]", nm);
        gfx_fill_rect(&g_win, 0, WIN_H - 36, WIN_W, 36, 0x007C2D12u);
        gfx_draw_text(&g_win, 12, WIN_H - 26, msg, WHITE, 0x007C2D12u);
    } else if (g_pmode != PM_NONE) {
        const char *lbl = prompt_label();
        gfx_fill_rect(&g_win, 0, WIN_H - 36, WIN_W, 36, TOOLBAR);
        gfx_draw_text(&g_win, 12, WIN_H - 26, lbl, ACCENT, TOOLBAR);
        int32_t bx = 12 + (int32_t)strlen(lbl) * FONT_WIDTH;
        gfx_fill_rect(&g_win, bx, WIN_H - 29, PROMPT_BW, 22, CARD);
        gfx_draw_border(&g_win, bx, WIN_H - 29, PROMPT_BW, 22, ACCENT);
        char pvis[PROMPT_VIS + 1];
        int avail = g_plen - g_pscroll;
        if (avail < 0) avail = 0;
        if (avail > PROMPT_VIS) avail = PROMPT_VIS;
        if (avail > 0) memcpy(pvis, g_pbuf + g_pscroll, (size_t)avail);
        pvis[avail] = '\0';
        gfx_draw_text(&g_win, bx + 6, WIN_H - 26, pvis, WHITE, CARD);
        if (g_focused && g_cursor_vis) {
            int pcc = g_pcursor - g_pscroll;
            if (pcc >= 0 && pcc <= PROMPT_VIS) {
                gfx_fill_rect(&g_win, bx + 6 + pcc * FONT_WIDTH,
                              WIN_H - 26, 2, FONT_HEIGHT - 2, ACCENT);
            }
        }
        gfx_draw_text(&g_win, bx + PROMPT_BW + 10, WIN_H - 26, "Enter/Esc", MUTED, TOOLBAR);
    } else {
        gfx_fill_rect(&g_win, 0, WIN_H - 28, WIN_W, 28, TOOLBAR);
        gfx_draw_text(&g_win, 12, WIN_H - 22, g_status, FG, TOOLBAR);
    }
    gfx_draw_border(&g_win, 0, 0, WIN_W, WIN_H, BORDER);
    (void)win_present(g_win.id, NULL);
}

static void start_prompt(enum prompt_mode m, const char *initial) {
    g_pmode = m;
    g_pbuf[0] = '\0';
    g_plen = 0;
    g_pcursor = 0;
    g_pscroll = 0;
    if (initial != NULL) {
        strncpy(g_pbuf, initial, sizeof(g_pbuf) - 1);
        g_pbuf[sizeof(g_pbuf) - 1] = '\0';
        g_plen = (int)strlen(g_pbuf);
        g_pcursor = g_plen;
        ensure_prompt_visible();
    }
    blink_reset();
}

static void submit_prompt(void) {
    if (g_plen == 0) {
        g_pmode = PM_NONE;
        return;
    }
    char full[VFS_PATH_MAX];
    join_path(g_cwd, g_pbuf, full);
    int64_t r = 0;
    if (g_pmode == PM_MKDIR) {
        r = mkdir(full);
        snprintf(g_status, sizeof(g_status), (r < 0) ? "mkdir err=%ld" : "Created dir", r);
    } else if (g_pmode == PM_NEWFILE) {
        r = open(full, O_CREAT | O_WRONLY);
        if (r >= 0) close((int)r);
        snprintf(g_status, sizeof(g_status), (r < 0) ? "create err=%ld" : "Created file", r);
    } else if (g_pmode == PM_RENAME && g_count > 0) {
        char oldp[VFS_PATH_MAX];
        join_path(g_cwd, g_entries[g_sel].name, oldp);
        r = rename(oldp, full);
        snprintf(g_status, sizeof(g_status), (r < 0) ? "rename err=%ld" : "Renamed OK", r);
    }
    g_pmode = PM_NONE;
    if (r >= 0) load_dir();
}

int main(void) {
    (void)theme_get(&g_theme);
    if (win_create(200, 100, WIN_W, WIN_H, "File Manager", &g_win) < 0) {
        return 1;
    }
    load_dir();
    blink_reset();
    render();

    for (;;) {
        struct win_event ev;
        int64_t r = win_wait_event(g_win.id, &ev, 80);
        if (r < 0) break;
        if (r == 0) {
            if (g_pmode != PM_NONE) {
                bool vis = compute_blink_vis();
                if (vis != g_cursor_vis) {
                    g_cursor_vis = vis;
                    render();
                }
            }
            continue;
        }

        if (ev.type == WIN_EV_CLOSE) {
            break;
        } else if (ev.type == WIN_EV_FOCUS_IN) {
            struct brunos_theme nt;
            if (theme_get(&nt) == 0 && nt.generation != g_theme.generation) {
                g_theme = nt;
                render();
            }
            g_focused = true;
            blink_reset();
            if (g_pmode != PM_NONE) render();
        } else if (ev.type == WIN_EV_FOCUS_OUT) {
            g_focused = false;
            g_cursor_vis = false;
            if (g_pmode != PM_NONE) render();
        } else if (ev.type == WIN_EV_KEY_DOWN) {
            if (g_pmode == PM_CONFIRM_DEL) {
                if (ev.keycode == KEY_ENTER || ev.ch == 'y' || ev.ch == 'Y') {
                    g_pmode = PM_NONE;
                    delete_selected();
                } else if (ev.keycode == KEY_ESC || ev.ch == 'n' || ev.ch == 'N') {
                    g_pmode = PM_NONE;
                    snprintf(g_status, sizeof(g_status), "Delete cancelled");
                }
            } else if (g_pmode != PM_NONE) {
                blink_reset();
                if (ev.keycode == KEY_ESC) {
                    g_pmode = PM_NONE;
                } else if (ev.keycode == KEY_ENTER) {
                    submit_prompt();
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
                if (ev.keycode == KEY_UP && g_sel > 0) {
                    g_sel--;
                    if (g_sel < g_scroll) g_scroll = g_sel;
                } else if (ev.keycode == KEY_DOWN && g_sel + 1 < g_count) {
                    g_sel++;
                    if (g_sel >= g_scroll + LIST_ROWS) g_scroll = g_sel - LIST_ROWS + 1;
                } else if (ev.keycode == KEY_ENTER) {
                    open_selected();
                } else if (ev.keycode == KEY_BACKSPACE) {
                    parent_dir(g_cwd);
                    load_dir();
                } else if (ev.keycode == KEY_F5) {
                    load_dir();
                    snprintf(g_status, sizeof(g_status), "Refreshed (%d item(s))", g_count);
                } else if (ev.keycode == KEY_DELETE) {
                    if (g_count > 0 && g_sel >= 0 && g_sel < g_count) {
                        g_pmode = PM_CONFIRM_DEL;
                    }
                }
            }
            render();
        } else if (ev.type == WIN_EV_MOUSE_DOWN && (ev.changed & MOUSE_BTN_LEFT)) {
            if (g_pmode != PM_NONE) {
                int32_t bx = 12 + (int32_t)strlen(prompt_label()) * FONT_WIDTH;
                if (ev.mouse_x >= bx && ev.mouse_x < bx + PROMPT_BW &&
                    ev.mouse_y >= WIN_H - 29 && ev.mouse_y < WIN_H - 7) {
                    int col = (ev.mouse_x - (bx + 6) + FONT_WIDTH / 2) / FONT_WIDTH;
                    if (col < 0) col = 0;
                    int np = g_pscroll + col;
                    if (np > g_plen) np = g_plen;
                    g_pcursor = np;
                    blink_reset();
                    render();
                    continue;
                }
            }
            if (ev.mouse_y < 36) {
                if (ev.mouse_x >= 8 && ev.mouse_x < 50) { parent_dir(g_cwd); load_dir(); }
                else if (ev.mouse_x >= 56 && ev.mouse_x < 130) start_prompt(PM_MKDIR, "");
                else if (ev.mouse_x >= 136 && ev.mouse_x < 218) start_prompt(PM_NEWFILE, "");
                else if (ev.mouse_x >= 224 && ev.mouse_x < 290 && g_count > 0)
                    start_prompt(PM_RENAME, g_entries[g_sel].name);
                else if (ev.mouse_x >= 296 && ev.mouse_x < 362) delete_selected();
                else if (ev.mouse_x >= 368 && ev.mouse_x < 422) open_selected();
            } else if (ev.mouse_y >= LIST_Y + 2 && ev.mouse_y < LIST_Y + 2 + LIST_ROWS * ROW_H) {
                int idx = g_scroll + (ev.mouse_y - (LIST_Y + 2)) / ROW_H;
                if (idx >= 0 && idx < g_count) {
                    uint64_t now = sys_uptime_ms();
                    if (idx == g_last_click_idx && (now - g_last_click_ms) < 500ULL) {
                        g_sel = idx;
                        open_selected();
                        g_last_click_idx = -1;
                    } else {
                        g_sel = idx;
                        g_last_click_idx = idx;
                        g_last_click_ms = now;
                    }
                }
            }
            render();
        }
    }

    (void)win_destroy(g_win.id);
    return 0;
}

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "brunos/fs.h"
#include "brunos/gui.h"
#include "brunos/input.h"
#include "brunos/syscall.h"
#include "brunos/sysinfo.h"
#include "stb_image.h"

/* Window geometry */
#define WIN_INIT_X  170
#define WIN_INIT_Y  75
#define WIN_W       680
#define WIN_H       500

/* Toolbar (y=0..38) */
#define TB_H        38
#define BTN_Y       6
#define BTN_H       26

#define BTN_OPEN_X  8
#define BTN_OPEN_W  52
#define BTN_PREV_X  66
#define BTN_PREV_W  52
#define BTN_NEXT_X  124
#define BTN_NEXT_W  52

#define BTN_FIT_X   192
#define BTN_FIT_W   48
#define BTN_1TO1_X  246
#define BTN_1TO1_W  48
#define BTN_ZOUT_X  300
#define BTN_ZOUT_W  32
#define BTN_ZIN_X   338
#define BTN_ZIN_W   32

#define ZOOM_LBL_X  378

#define BTN_WALL_X  584
#define BTN_WALL_W  88

/* Viewport (x=8, y=44, w=664, h=420) */
#define VP_X        8
#define VP_Y        44
#define VP_W        664
#define VP_H        420
#define CHECK_SZ    16

/* Status bar (y=468..500) */
#define SB_Y        468
#define SB_H        32

/* Inline Open prompt inside status bar */
#define PROMPT_LBL_X 10
#define PROMPT_BOX_X 60
#define PROMPT_BOX_Y 472
#define PROMPT_BOX_W 612
#define PROMPT_BOX_H 24
#define PROMPT_TX    66
#define PROMPT_TY    476
#define PROMPT_VIS   74
#define BLINK_MS     500ULL

/* Safety limits */
#define MAX_IMG_FILE_SIZE (64ULL * 1024ULL * 1024ULL)
#define MAX_IMG_DIM       8192
#define MAX_IMG_PIXELS    32000000ULL
#define IO_CHUNK_MAX      65536u
#define READ_BUF_SIZE     32768
#define MAX_FILES         256

/* Wallpaper persistence */
#define DISK_ROOT       "/disk"
#define PIC_DIR         "/disk/Pictures"
#define SYS_DIR         "/disk/System"
#define WALL_CFG_PATH   "/disk/System/wallpaper.cfg"
#define WALL_CACHE_PATH "/disk/System/wallpaper.cache"
#define WALL_BG_COLOR   0x000F2942u

/* Flat Windows 8.1-inspired BrunOS palette */
#define COL_BG         0x001E293Bu
#define COL_TOOLBAR    0x000F172Au
#define COL_STATUS_BG  0x000B1220u
#define COL_BORDER     0x00334155u
#define COL_ACCENT     0x000078D7u
#define COL_ACCENT_HI  0x0038BDF8u
#define COL_BTN        0x00263549u
#define COL_BTN_DIS    0x00182230u
#define COL_PROMPT_BG  0x00111827u
#define COL_CHECK_A    0x001E293Bu
#define COL_CHECK_B    0x00263549u
#define COL_TEXT       0x00F1F5F9u
#define COL_MUTED      0x0094A3B8u
#define COL_OK         0x004ADE80u
#define COL_ERR        0x00F87171u

enum zoom_mode {
    ZOOM_FIT    = 0,
    ZOOM_CUSTOM = 1
};

struct wall_cache_hdr {
    char magic[4];
    uint32_t width;
    uint32_t height;
    uint32_t reserved;
};

struct img_entry {
    char name[VFS_NAME_MAX];
};

struct vfs_reader {
    int fd;
    uint8_t buf[READ_BUF_SIZE];
    int pos;
    int len;
    int eof;
};

static const int g_zoom_steps[] = {
    25, 33, 50, 67, 75, 100, 125, 150, 200, 250, 300, 400
};
static const int g_zoom_step_count = (int)(sizeof(g_zoom_steps) / sizeof(g_zoom_steps[0]));

/* Window & focus state */
static struct win_info g_win;
static int g_focused = 1;

/* Loaded image (RGBA8888 from stbi_load_from_callbacks) */
static unsigned char *g_img_rgba = NULL;
static uint32_t g_img_w = 0;
static uint32_t g_img_h = 0;
static char g_cur_path[VFS_PATH_MAX];

/* Directory listing for Prev/Next */
static char g_cur_dir[VFS_PATH_MAX];
static struct img_entry g_files[MAX_FILES];
static int g_file_count = 0;
static int g_cur_idx = -1;

/* View transform */
static enum zoom_mode g_zoom_mode = ZOOM_FIT;
static int g_zoom_pct = 100;
static int32_t g_pan_x = 0;
static int32_t g_pan_y = 0;

/* Mouse-drag panning */
static int g_dragging = 0;
static int32_t g_drag_last_x = 0;
static int32_t g_drag_last_y = 0;

/* Viewport & status messages */
static char g_err_msg[128];
static char g_info_msg[128];
static char g_status_msg[128];
static uint32_t g_status_col = COL_MUTED;
static int g_status_temp = 0;

/* Inline Open prompt state */
static int g_prompt_active = 0;
static char g_pbuf[VFS_PATH_MAX];
static int g_plen = 0;
static int g_pcursor = 0;
static int g_pscroll = 0;
static uint64_t g_blink_base_ms = 0;
static int g_cursor_vis = 1;

/* -------------------------------------------------------------------------- */
/* Helpers                                                                    */
/* -------------------------------------------------------------------------- */

static int pt_in(int32_t px, int32_t py, int32_t x, int32_t y, int32_t w, int32_t h) {
    return px >= x && px < x + w && py >= y && py < y + h;
}

static int disk_available(void) {
    struct vfs_stat st;
    return (sys_stat(DISK_ROOT, &st) == 0 && st.type == VFS_TYPE_DIR);
}

static const char *path_basename(const char *path) {
    const char *slash = strrchr(path, '/');
    return (slash != NULL) ? (slash + 1) : path;
}

static int has_image_ext(const char *name) {
    const char *dot = strrchr(name, '.');
    if (dot == NULL || dot[1] == '\0') return 0;
    return (strcasecmp(dot, ".png") == 0 ||
            strcasecmp(dot, ".jpg") == 0 ||
            strcasecmp(dot, ".jpeg") == 0 ||
            strcasecmp(dot, ".bmp") == 0);
}

static void build_child_path(char *dst, size_t dst_sz, const char *dir, const char *name) {
    size_t dlen = strlen(dir);
    if (dlen == 0 || strcmp(dir, ".") == 0) {
        snprintf(dst, dst_sz, "%s", name);
    } else if (dir[dlen - 1] == '/') {
        snprintf(dst, dst_sz, "%s%s", dir, name);
    } else {
        snprintf(dst, dst_sz, "%s/%s", dir, name);
    }
}

static void split_parent_dir(const char *path, char *dir_out, size_t dir_sz) {
    char tmp[VFS_PATH_MAX];
    strncpy(tmp, path, sizeof(tmp) - 1);
    tmp[sizeof(tmp) - 1] = '\0';

    size_t len = strlen(tmp);
    while (len > 1 && tmp[len - 1] == '/') {
        tmp[--len] = '\0';
    }

    char *slash = strrchr(tmp, '/');
    if (slash == NULL) {
        strncpy(dir_out, ".", dir_sz - 1);
        dir_out[dir_sz - 1] = '\0';
    } else if (slash == tmp) {
        strncpy(dir_out, "/", dir_sz - 1);
        dir_out[dir_sz - 1] = '\0';
    } else {
        *slash = '\0';
        strncpy(dir_out, tmp, dir_sz - 1);
        dir_out[dir_sz - 1] = '\0';
    }
}

static void set_status_temp(const char *msg, uint32_t col) {
    strncpy(g_status_msg, msg, sizeof(g_status_msg) - 1);
    g_status_msg[sizeof(g_status_msg) - 1] = '\0';
    g_status_col = col;
    g_status_temp = 1;
}

static void clear_status_temp(void) {
    g_status_temp = 0;
}

static void blink_reset(void) {
    g_blink_base_ms = sys_uptime_ms();
    g_cursor_vis = 1;
}

static int compute_blink_vis(void) {
    if (!g_focused || !g_prompt_active) return 0;
    return (((sys_uptime_ms() - g_blink_base_ms) / BLINK_MS) % 2ULL) == 0ULL;
}

static void ensure_prompt_visible(void) {
    if (g_pcursor < g_pscroll) g_pscroll = g_pcursor;
    if (g_pcursor > g_pscroll + PROMPT_VIS) g_pscroll = g_pcursor - PROMPT_VIS;
    if (g_pscroll < 0) g_pscroll = 0;
}

static void draw_clipped_text(int32_t x, int32_t y, const char *s, int max_chars,
                              uint32_t fg, uint32_t bg) {
    char buf[128];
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

static void draw_button(int32_t x, int32_t y, int32_t w, int32_t h,
                        const char *label, uint32_t bg, uint32_t border, uint32_t fg) {
    gfx_fill_rect(&g_win, x, y, w, h, bg);
    gfx_draw_border(&g_win, x, y, w, h, border);
    int32_t tw = (int32_t)strlen(label) * FONT_WIDTH;
    int32_t tx = x + (w - tw) / 2;
    int32_t ty = y + (h - FONT_HEIGHT) / 2;
    gfx_draw_text(&g_win, tx, ty, label, fg, bg);
}

static void draw_centered_text(int32_t cx, int32_t cy, const char *msg, uint32_t fg, uint32_t bg) {
    int len = (int)strlen(msg);
    int max_chars = (VP_W - 32) / FONT_WIDTH;
    if (len <= max_chars) {
        int32_t x = cx - (len * FONT_WIDTH) / 2;
        gfx_draw_text(&g_win, x, cy - FONT_HEIGHT / 2, msg, fg, bg);
        return;
    }
    /* Split near the middle on a space when message exceeds one line. */
    int split = max_chars;
    while (split > 0 && msg[split] != ' ') split--;
    if (split <= 0) split = max_chars;

    char line1[128];
    if (split >= (int)sizeof(line1)) split = (int)sizeof(line1) - 1;
    memcpy(line1, msg, (size_t)split);
    line1[split] = '\0';

    const char *rest = msg + split;
    while (*rest == ' ') rest++;

    int32_t x1 = cx - ((int)strlen(line1) * FONT_WIDTH) / 2;
    int32_t x2 = cx - ((int)strlen(rest) * FONT_WIDTH) / 2;
    gfx_draw_text(&g_win, x1, cy - FONT_HEIGHT - 2, line1, fg, bg);
    draw_clipped_text(x2, cy + 4, rest, max_chars, fg, bg);
}

/* -------------------------------------------------------------------------- */
/* Streaming VFS I/O for stb_image                                            */
/* -------------------------------------------------------------------------- */

static int64_t write_all(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0;
    while (sent < len) {
        size_t chunk = len - sent;
        if (chunk > IO_CHUNK_MAX) chunk = IO_CHUNK_MAX;
        int64_t w = sys_write(fd, p + sent, chunk);
        if (w <= 0) return -1;
        sent += (size_t)w;
    }
    return (int64_t)sent;
}

static int reader_refill(struct vfs_reader *r) {
    if (r->eof) return 0;
    int64_t n = sys_read(r->fd, r->buf, sizeof(r->buf));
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
            int64_t n = sys_read(r->fd, data + total, (size_t)chunk);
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
    (void)sys_seek(r->fd, delta, VFS_SEEK_CUR);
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
    .eof  = cb_eof,
};

/* -------------------------------------------------------------------------- */
/* Image management & view scaling math                                       */
/* -------------------------------------------------------------------------- */

static void clear_image(void) {
    if (g_img_rgba != NULL) {
        stbi_image_free(g_img_rgba);
        g_img_rgba = NULL;
    }
    g_img_w = 0;
    g_img_h = 0;
    g_pan_x = 0;
    g_pan_y = 0;
    g_dragging = 0;
}

static void compute_display_dims(uint32_t *out_dw, uint32_t *out_dh, int *out_pct) {
    if (g_img_rgba == NULL || g_img_w == 0 || g_img_h == 0) {
        *out_dw = 0;
        *out_dh = 0;
        *out_pct = 100;
        return;
    }

    uint32_t dw = 1u;
    uint32_t dh = 1u;
    int pct = 100;

    if (g_zoom_mode == ZOOM_FIT) {
        if ((uint64_t)g_img_w * (uint64_t)VP_H > (uint64_t)g_img_h * (uint64_t)VP_W) {
            dw = (uint32_t)VP_W;
            dh = (uint32_t)(((uint64_t)g_img_h * (uint64_t)VP_W + (uint64_t)g_img_w / 2u) / (uint64_t)g_img_w);
        } else {
            dh = (uint32_t)VP_H;
            dw = (uint32_t)(((uint64_t)g_img_w * (uint64_t)VP_H + (uint64_t)g_img_h / 2u) / (uint64_t)g_img_h);
        }
        if (dw < 1u) dw = 1u;
        if (dh < 1u) dh = 1u;
        if (g_img_w >= g_img_h) {
            pct = (int)(((uint64_t)dw * 100u + (uint64_t)g_img_w / 2u) / (uint64_t)g_img_w);
        } else {
            pct = (int)(((uint64_t)dh * 100u + (uint64_t)g_img_h / 2u) / (uint64_t)g_img_h);
        }
        if (pct < 1) pct = 1;
    } else {
        pct = g_zoom_pct;
        if (pct < 25) pct = 25;
        if (pct > 400) pct = 400;
        dw = (uint32_t)(((uint64_t)g_img_w * (uint64_t)pct + 50u) / 100u);
        dh = (uint32_t)(((uint64_t)g_img_h * (uint64_t)pct + 50u) / 100u);
        if (dw < 1u) dw = 1u;
        if (dh < 1u) dh = 1u;
    }

    *out_dw = dw;
    *out_dh = dh;
    *out_pct = pct;
}

static void clamp_pan(uint32_t dw, uint32_t dh) {
    if (dw <= (uint32_t)VP_W) {
        g_pan_x = 0;
    } else {
        int32_t max_px = (int32_t)(dw - (uint32_t)VP_W);
        if (g_pan_x < 0) g_pan_x = 0;
        if (g_pan_x > max_px) g_pan_x = max_px;
    }
    if (dh <= (uint32_t)VP_H) {
        g_pan_y = 0;
    } else {
        int32_t max_py = (int32_t)(dh - (uint32_t)VP_H);
        if (g_pan_y < 0) g_pan_y = 0;
        if (g_pan_y > max_py) g_pan_y = max_py;
    }
}

static void set_zoom_fit(void) {
    g_zoom_mode = ZOOM_FIT;
    g_pan_x = 0;
    g_pan_y = 0;
    g_dragging = 0;
    clear_status_temp();
}

static void set_zoom_1to1(void) {
    g_zoom_mode = ZOOM_CUSTOM;
    g_zoom_pct = 100;
    if (g_img_rgba != NULL) {
        g_pan_x = (g_img_w > (uint32_t)VP_W) ? (int32_t)((g_img_w - (uint32_t)VP_W) / 2u) : 0;
        g_pan_y = (g_img_h > (uint32_t)VP_H) ? (int32_t)((g_img_h - (uint32_t)VP_H) / 2u) : 0;
        clamp_pan(g_img_w, g_img_h);
    } else {
        g_pan_x = 0;
        g_pan_y = 0;
    }
    g_dragging = 0;
    clear_status_temp();
}

static void apply_new_zoom_pct(int new_pct) {
    if (new_pct < 25) new_pct = 25;
    if (new_pct > 400) new_pct = 400;

    if (g_img_rgba == NULL) {
        g_zoom_mode = ZOOM_CUSTOM;
        g_zoom_pct = new_pct;
        return;
    }

    uint32_t old_dw = 0, old_dh = 0;
    int old_pct = 100;
    compute_display_dims(&old_dw, &old_dh, &old_pct);
    clamp_pan(old_dw, old_dh);

    int64_t cx = (old_dw > (uint32_t)VP_W) ? ((int64_t)g_pan_x + VP_W / 2) : ((int64_t)old_dw / 2);
    int64_t cy = (old_dh > (uint32_t)VP_H) ? ((int64_t)g_pan_y + VP_H / 2) : ((int64_t)old_dh / 2);

    g_zoom_mode = ZOOM_CUSTOM;
    g_zoom_pct = new_pct;

    uint32_t new_dw = 0, new_dh = 0;
    int eff_pct = new_pct;
    compute_display_dims(&new_dw, &new_dh, &eff_pct);

    if (old_dw > 0 && new_dw > (uint32_t)VP_W) {
        g_pan_x = (int32_t)((cx * (int64_t)new_dw) / (int64_t)old_dw - VP_W / 2);
    } else {
        g_pan_x = 0;
    }
    if (old_dh > 0 && new_dh > (uint32_t)VP_H) {
        g_pan_y = (int32_t)((cy * (int64_t)new_dh) / (int64_t)old_dh - VP_H / 2);
    } else {
        g_pan_y = 0;
    }
    clamp_pan(new_dw, new_dh);
    g_dragging = 0;
    clear_status_temp();
}

static void zoom_in(void) {
    uint32_t dw = 0, dh = 0;
    int cur_pct = g_zoom_pct;
    if (g_img_rgba != NULL) {
        compute_display_dims(&dw, &dh, &cur_pct);
    }
    int next_pct = 400;
    for (int i = 0; i < g_zoom_step_count; i++) {
        if (g_zoom_steps[i] > cur_pct) {
            next_pct = g_zoom_steps[i];
            break;
        }
    }
    apply_new_zoom_pct(next_pct);
}

static void zoom_out(void) {
    uint32_t dw = 0, dh = 0;
    int cur_pct = g_zoom_pct;
    if (g_img_rgba != NULL) {
        compute_display_dims(&dw, &dh, &cur_pct);
    }
    int next_pct = 25;
    for (int i = g_zoom_step_count - 1; i >= 0; i--) {
        if (g_zoom_steps[i] < cur_pct) {
            next_pct = g_zoom_steps[i];
            break;
        }
    }
    apply_new_zoom_pct(next_pct);
}

/* -------------------------------------------------------------------------- */
/* File loading & directory scanning                                          */
/* -------------------------------------------------------------------------- */

static int cmp_img_entry(const void *a, const void *b) {
    const struct img_entry *ea = (const struct img_entry *)a;
    const struct img_entry *eb = (const struct img_entry *)b;
    int c = strcasecmp(ea->name, eb->name);
    if (c != 0) return c;
    return strcmp(ea->name, eb->name);
}

static void scan_dir(const char *dir, const char *select_name) {
    strncpy(g_cur_dir, dir, sizeof(g_cur_dir) - 1);
    g_cur_dir[sizeof(g_cur_dir) - 1] = '\0';
    g_file_count = 0;
    g_cur_idx = -1;

    int fd = (int)sys_open(dir, VFS_O_RDONLY);
    if (fd < 0) return;

    struct vfs_dirent ent;
    while (g_file_count < MAX_FILES) {
        int64_t rc = sys_readdir(fd, &ent);
        if (rc <= 0) break;
        if (ent.type != VFS_TYPE_FILE) continue;
        if (!has_image_ext(ent.name)) continue;

        struct img_entry *fe = &g_files[g_file_count++];
        strncpy(fe->name, ent.name, sizeof(fe->name) - 1);
        fe->name[sizeof(fe->name) - 1] = '\0';
    }
    (void)sys_close(fd);

    if (g_file_count > 1) {
        qsort(g_files, (size_t)g_file_count, sizeof(g_files[0]), cmp_img_entry);
    }

    if (select_name != NULL && select_name[0] != '\0') {
        for (int i = 0; i < g_file_count; i++) {
            if (strcmp(g_files[i].name, select_name) == 0) {
                g_cur_idx = i;
                break;
            }
        }
    }
    if (g_cur_idx < 0 && g_file_count > 0 && (select_name == NULL || select_name[0] == '\0')) {
        g_cur_idx = 0;
    }
}

static int load_image_file(const char *path) {
    clear_image();
    g_err_msg[0] = '\0';
    g_info_msg[0] = '\0';
    strncpy(g_cur_path, path, sizeof(g_cur_path) - 1);
    g_cur_path[sizeof(g_cur_path) - 1] = '\0';

    if (path == NULL || path[0] == '\0') {
        strncpy(g_err_msg, "Empty path", sizeof(g_err_msg) - 1);
        set_status_temp(g_err_msg, COL_ERR);
        return -1;
    }

    struct vfs_stat st;
    if (sys_stat(path, &st) != 0) {
        strncpy(g_err_msg, "File not found", sizeof(g_err_msg) - 1);
        set_status_temp(g_err_msg, COL_ERR);
        return -1;
    }
    if (st.type != VFS_TYPE_FILE) {
        strncpy(g_err_msg, "Path is not a file", sizeof(g_err_msg) - 1);
        set_status_temp(g_err_msg, COL_ERR);
        return -1;
    }
    if (st.size == 0) {
        strncpy(g_err_msg, "File is empty", sizeof(g_err_msg) - 1);
        set_status_temp(g_err_msg, COL_ERR);
        return -1;
    }
    if (st.size > MAX_IMG_FILE_SIZE) {
        strncpy(g_err_msg, "File too large (max 64 MiB)", sizeof(g_err_msg) - 1);
        set_status_temp(g_err_msg, COL_ERR);
        return -1;
    }

    int fd = (int)sys_open(path, VFS_O_RDONLY);
    if (fd < 0) {
        strncpy(g_err_msg, "Cannot open file", sizeof(g_err_msg) - 1);
        set_status_temp(g_err_msg, COL_ERR);
        return -1;
    }

    struct vfs_reader *rd = (struct vfs_reader *)malloc(sizeof(struct vfs_reader));
    if (rd == NULL) {
        (void)sys_close(fd);
        strncpy(g_err_msg, "Out of memory", sizeof(g_err_msg) - 1);
        set_status_temp(g_err_msg, COL_ERR);
        return -1;
    }
    rd->fd = fd;
    rd->pos = 0;
    rd->len = 0;
    rd->eof = 0;

    int iw = 0, ih = 0, icomp = 0;
    if (!stbi_info_from_callbacks(&g_io_cbs, rd, &iw, &ih, &icomp)) {
        free(rd);
        (void)sys_close(fd);
        strncpy(g_err_msg, "Failed to decode image (corrupt or unsupported)", sizeof(g_err_msg) - 1);
        set_status_temp(g_err_msg, COL_ERR);
        return -1;
    }

    if (iw <= 0 || ih <= 0 || iw > MAX_IMG_DIM || ih > MAX_IMG_DIM ||
        (uint64_t)iw * (uint64_t)ih > MAX_IMG_PIXELS) {
        free(rd);
        (void)sys_close(fd);
        strncpy(g_err_msg, "Image dimensions exceed limit (max 8192px / 32MP)", sizeof(g_err_msg) - 1);
        set_status_temp(g_err_msg, COL_ERR);
        return -1;
    }

    if (sys_seek(fd, 0, VFS_SEEK_SET) < 0) {
        free(rd);
        (void)sys_close(fd);
        strncpy(g_err_msg, "Seek failed while reading image", sizeof(g_err_msg) - 1);
        set_status_temp(g_err_msg, COL_ERR);
        return -1;
    }
    rd->pos = 0;
    rd->len = 0;
    rd->eof = 0;

    unsigned char *rgba = stbi_load_from_callbacks(&g_io_cbs, rd, &iw, &ih, &icomp, 4);
    free(rd);
    (void)sys_close(fd);

    if (rgba == NULL) {
        strncpy(g_err_msg, "Failed to decode image (corrupt or unsupported)", sizeof(g_err_msg) - 1);
        set_status_temp(g_err_msg, COL_ERR);
        return -1;
    }
    if (iw <= 0 || ih <= 0 || iw > MAX_IMG_DIM || ih > MAX_IMG_DIM ||
        (uint64_t)iw * (uint64_t)ih > MAX_IMG_PIXELS) {
        stbi_image_free(rgba);
        strncpy(g_err_msg, "Image dimensions exceed limit (max 8192px / 32MP)", sizeof(g_err_msg) - 1);
        set_status_temp(g_err_msg, COL_ERR);
        return -1;
    }

    g_img_rgba = rgba;
    g_img_w = (uint32_t)iw;
    g_img_h = (uint32_t)ih;
    set_zoom_fit();
    return 0;
}

static void open_path_and_scan(const char *path) {
    char dir[VFS_PATH_MAX];
    split_parent_dir(path, dir, sizeof(dir));
    scan_dir(dir, path_basename(path));
    (void)load_image_file(path);
}

static void navigate_relative(int delta) {
    if (g_file_count <= 0) return;
    if (g_cur_idx < 0) {
        g_cur_idx = (delta >= 0) ? 0 : (g_file_count - 1);
    } else {
        g_cur_idx = (g_cur_idx + delta + g_file_count) % g_file_count;
    }
    char full[VFS_PATH_MAX];
    build_child_path(full, sizeof(full), g_cur_dir, g_files[g_cur_idx].name);
    (void)load_image_file(full);
}

/* -------------------------------------------------------------------------- */
/* Wallpaper export (center-crop cover scaling + optional /disk cache)        */
/* -------------------------------------------------------------------------- */

static uint32_t blend_rgba_over_rgb(uint32_t r, uint32_t g, uint32_t b, uint32_t a, uint32_t bg) {
    if (a == 255u) return (r << 16) | (g << 8) | b;
    uint32_t br = (bg >> 16) & 0xFFu;
    uint32_t bg_c = (bg >> 8) & 0xFFu;
    uint32_t bb = bg & 0xFFu;
    if (a == 0u) return bg & 0x00FFFFFFu;
    uint32_t ia = 255u - a;
    uint32_t or_c = (r * a + br * ia + 127u) / 255u;
    uint32_t og_c = (g * a + bg_c * ia + 127u) / 255u;
    uint32_t ob_c = (b * a + bb * ia + 127u) / 255u;
    if (or_c > 255u) or_c = 255u;
    if (og_c > 255u) og_c = 255u;
    if (ob_c > 255u) ob_c = 255u;
    return (or_c << 16) | (og_c << 8) | ob_c;
}

static void cover_scale_rgba_to_xrgb(const uint8_t *rgba, uint32_t iw, uint32_t ih,
                                     uint32_t *out, uint32_t ow, uint32_t oh, uint32_t bg) {
    uint32_t crop_x = 0, crop_y = 0, crop_w = iw, crop_h = ih;
    if ((uint64_t)iw * (uint64_t)oh > (uint64_t)ih * (uint64_t)ow) {
        crop_h = ih;
        crop_w = (uint32_t)(((uint64_t)ih * (uint64_t)ow + (uint64_t)oh / 2u) / (uint64_t)oh);
        if (crop_w < 1u) crop_w = 1u;
        if (crop_w > iw) crop_w = iw;
        crop_x = (iw - crop_w) / 2u;
    } else {
        crop_w = iw;
        crop_h = (uint32_t)(((uint64_t)iw * (uint64_t)oh + (uint64_t)ow / 2u) / (uint64_t)ow);
        if (crop_h < 1u) crop_h = 1u;
        if (crop_h > ih) crop_h = ih;
        crop_y = (ih - crop_h) / 2u;
    }

    uint32_t bg_r = (bg >> 16) & 0xFFu;
    uint32_t bg_g = (bg >> 8) & 0xFFu;
    uint32_t bg_b = bg & 0xFFu;

    if (crop_w > ow || crop_h > oh) {
        uint32_t *sx_edges = (uint32_t *)malloc((size_t)(ow + 1u) * sizeof(uint32_t));
        uint32_t *sy_edges = (uint32_t *)malloc((size_t)(oh + 1u) * sizeof(uint32_t));
        if (sx_edges != NULL && sy_edges != NULL) {
            for (uint32_t x = 0; x <= ow; x++) {
                sx_edges[x] = crop_x + (uint32_t)(((uint64_t)x * (uint64_t)crop_w) / (uint64_t)ow);
            }
            for (uint32_t y = 0; y <= oh; y++) {
                sy_edges[y] = crop_y + (uint32_t)(((uint64_t)y * (uint64_t)crop_h) / (uint64_t)oh);
            }
            for (uint32_t dy = 0; dy < oh; dy++) {
                uint32_t sy0 = sy_edges[dy];
                uint32_t sy1 = sy_edges[dy + 1u];
                if (sy1 <= sy0) sy1 = sy0 + 1u;
                if (sy1 > ih) sy1 = ih;
                uint32_t *dst_row = out + (size_t)dy * (size_t)ow;

                for (uint32_t dx = 0; dx < ow; dx++) {
                    uint32_t sx0 = sx_edges[dx];
                    uint32_t sx1 = sx_edges[dx + 1u];
                    if (sx1 <= sx0) sx1 = sx0 + 1u;
                    if (sx1 > iw) sx1 = iw;

                    uint32_t sr = 0, sg = 0, sb = 0, sa = 0, cnt = 0;
                    for (uint32_t sy = sy0; sy < sy1; sy++) {
                        const uint8_t *p = rgba + ((size_t)sy * (size_t)iw + (size_t)sx0) * 4u;
                        for (uint32_t sx = sx0; sx < sx1; sx++) {
                            uint32_t a = p[3];
                            sr += p[0] * a;
                            sg += p[1] * a;
                            sb += p[2] * a;
                            sa += a;
                            p += 4;
                        }
                        cnt += (sx1 - sx0);
                    }
                    uint32_t avg_a = sa / cnt;
                    uint32_t ia = 255u - avg_a;
                    uint32_t r = (sr / cnt + bg_r * ia + 127u) / 255u;
                    uint32_t g = (sg / cnt + bg_g * ia + 127u) / 255u;
                    uint32_t b = (sb / cnt + bg_b * ia + 127u) / 255u;
                    if (r > 255u) r = 255u;
                    if (g > 255u) g = 255u;
                    if (b > 255u) b = 255u;
                    dst_row[dx] = (r << 16) | (g << 8) | b;
                }
            }
            free(sx_edges);
            free(sy_edges);
            return;
        }
        if (sx_edges != NULL) free(sx_edges);
        if (sy_edges != NULL) free(sy_edges);
    }

    /* 16.16 fixed-point bilinear interpolation for upscaling (or OOM fallback). */
    uint64_t x_step = (ow > 1u && crop_w > 1u)
        ? (((uint64_t)(crop_w - 1u) << 16) / (uint64_t)(ow - 1u)) : 0u;
    uint64_t y_step = (oh > 1u && crop_h > 1u)
        ? (((uint64_t)(crop_h - 1u) << 16) / (uint64_t)(oh - 1u)) : 0u;

    for (uint32_t dy = 0; dy < oh; dy++) {
        uint64_t fy = ((uint64_t)crop_y << 16) + (uint64_t)dy * y_step;
        uint32_t y0 = (uint32_t)(fy >> 16);
        uint32_t y1 = (y0 + 1u < ih) ? (y0 + 1u) : y0;
        uint32_t wy = (uint32_t)((fy >> 8) & 0xFFu);
        uint32_t iwy = 256u - wy;

        const uint8_t *row0 = rgba + (size_t)y0 * (size_t)iw * 4u;
        const uint8_t *row1 = rgba + (size_t)y1 * (size_t)iw * 4u;
        uint32_t *dst_row = out + (size_t)dy * (size_t)ow;

        for (uint32_t dx = 0; dx < ow; dx++) {
            uint64_t fx = ((uint64_t)crop_x << 16) + (uint64_t)dx * x_step;
            uint32_t x0 = (uint32_t)(fx >> 16);
            uint32_t x1 = (x0 + 1u < iw) ? (x0 + 1u) : x0;
            uint32_t wx = (uint32_t)((fx >> 8) & 0xFFu);
            uint32_t iwx = 256u - wx;

            const uint8_t *p00 = row0 + (size_t)x0 * 4u;
            const uint8_t *p10 = row0 + (size_t)x1 * 4u;
            const uint8_t *p01 = row1 + (size_t)x0 * 4u;
            const uint8_t *p11 = row1 + (size_t)x1 * 4u;

            uint32_t w00 = iwx * iwy;
            uint32_t w10 = wx * iwy;
            uint32_t w01 = iwx * wy;
            uint32_t w11 = wx * wy;

            uint32_t r = (p00[0] * w00 + p10[0] * w10 + p01[0] * w01 + p11[0] * w11) >> 16;
            uint32_t g = (p00[1] * w00 + p10[1] * w10 + p01[1] * w01 + p11[1] * w11) >> 16;
            uint32_t b = (p00[2] * w00 + p10[2] * w10 + p01[2] * w01 + p11[2] * w11) >> 16;
            uint32_t a = (p00[3] * w00 + p10[3] * w10 + p01[3] * w01 + p11[3] * w11) >> 16;
            dst_row[dx] = blend_rgba_over_rgb(r, g, b, a, bg);
        }
    }
}

static int save_wallpaper_files(const char *path, const uint32_t *pixels, uint32_t w, uint32_t h) {
    if (!disk_available()) return 0;
    (void)sys_mkdir(SYS_DIR);

    int cfd = (int)sys_open(WALL_CACHE_PATH, VFS_O_WRONLY | VFS_O_CREAT | VFS_O_TRUNC);
    if (cfd < 0) return -1;

    struct wall_cache_hdr hdr;
    hdr.magic[0] = 'B';
    hdr.magic[1] = 'W';
    hdr.magic[2] = 'A';
    hdr.magic[3] = 'L';
    hdr.width = w;
    hdr.height = h;
    hdr.reserved = 0;

    size_t px_bytes = (size_t)w * (size_t)h * 4u;
    const uint8_t *px_src = (const uint8_t *)pixels;
    uint8_t first_sec[512];
    int rc = 0;

    if (px_bytes >= 496u) {
        /* Keep subsequent cache writes 512-byte aligned after the 16-byte header. */
        memcpy(first_sec, &hdr, sizeof(hdr));
        memcpy(first_sec + sizeof(hdr), px_src, 496u);
        if (write_all(cfd, first_sec, sizeof(first_sec)) != (int64_t)sizeof(first_sec) ||
            write_all(cfd, px_src + 496u, px_bytes - 496u) != (int64_t)(px_bytes - 496u)) {
            rc = -1;
        }
    } else {
        if (write_all(cfd, &hdr, sizeof(hdr)) != (int64_t)sizeof(hdr) ||
            write_all(cfd, px_src, px_bytes) != (int64_t)px_bytes) {
            rc = -1;
        }
    }
    (void)sys_close(cfd);
    if (rc != 0) {
        (void)sys_unlink(WALL_CACHE_PATH);
        return -1;
    }

    int fd = (int)sys_open(WALL_CFG_PATH, VFS_O_WRONLY | VFS_O_CREAT | VFS_O_TRUNC);
    if (fd < 0) return -1;

    char cfg_buf[VFS_PATH_MAX + 64];
    int len = snprintf(cfg_buf, sizeof(cfg_buf),
                       "mode=image\ncolor=0x0f2942\npath=%s\n", path);
    if (len <= 0 || len >= (int)sizeof(cfg_buf) ||
        write_all(fd, cfg_buf, (size_t)len) != (int64_t)len) {
        rc = -1;
    }
    (void)sys_close(fd);
    return rc;
}

static void action_set_wallpaper(void) {
    if (g_img_rgba == NULL || g_img_w == 0 || g_img_h == 0) {
        set_status_temp("No image loaded", COL_ERR);
        return;
    }

    struct brunos_sysinfo info;
    memset(&info, 0, sizeof(info));
    if (sys_sysinfo(&info) != 0 || info.fb_width == 0 || info.fb_height == 0 ||
        info.fb_width > MAX_IMG_DIM || info.fb_height > MAX_IMG_DIM ||
        info.fb_width * info.fb_height > MAX_IMG_PIXELS) {
        set_status_temp("Failed to query framebuffer size", COL_ERR);
        return;
    }

    uint32_t fb_w = (uint32_t)info.fb_width;
    uint32_t fb_h = (uint32_t)info.fb_height;
    size_t out_bytes = (size_t)fb_w * (size_t)fb_h * 4u;
    uint32_t *out = (uint32_t *)malloc(out_bytes);
    if (out == NULL) {
        set_status_temp("Out of memory scaling wallpaper", COL_ERR);
        return;
    }

    cover_scale_rgba_to_xrgb(g_img_rgba, g_img_w, g_img_h, out, fb_w, fb_h, WALL_BG_COLOR);

    struct wallpaper_req req;
    memset(&req, 0, sizeof(req));
    req.mode = WALL_MODE_IMAGE;
    req.color = WALL_BG_COLOR;
    req.width = fb_w;
    req.height = fb_h;
    req.pixels = (uint64_t)(uintptr_t)out;

    if (win_set_wallpaper(&req) != 0) {
        free(out);
        set_status_temp("Failed to apply wallpaper", COL_ERR);
        return;
    }

    int has_disk = disk_available();
    int save_rc = 0;
    if (has_disk) {
        save_rc = save_wallpaper_files(g_cur_path, out, fb_w, fb_h);
    }
    free(out);

    if (!has_disk) {
        set_status_temp("Wallpaper applied (RAM only)", COL_OK);
    } else if (save_rc != 0) {
        set_status_temp("Wallpaper applied (failed to save cache)", COL_ERR);
    } else {
        set_status_temp("Wallpaper updated and saved to /disk", COL_OK);
    }
}

/* -------------------------------------------------------------------------- */
/* Rendering                                                                  */
/* -------------------------------------------------------------------------- */

static void render_viewport_checkerboard(void) {
    uint32_t *fb = (uint32_t *)(uintptr_t)g_win.buffer;
    uint32_t stride = g_win.width;
    for (int32_t vy = 0; vy < VP_H; vy++) {
        uint32_t *row = fb + (size_t)(VP_Y + vy) * (size_t)stride + (size_t)VP_X;
        uint32_t ty = (uint32_t)(vy / CHECK_SZ) & 1u;
        for (int32_t vx = 0; vx < VP_W; vx++) {
            uint32_t tx = (uint32_t)(vx / CHECK_SZ) & 1u;
            row[vx] = (tx ^ ty) ? COL_CHECK_B : COL_CHECK_A;
        }
    }
}

static void render_viewport_image(uint32_t dw, uint32_t dh) {
    uint32_t *fb = (uint32_t *)(uintptr_t)g_win.buffer;
    uint32_t stride = g_win.width;

    int32_t draw_w = (dw < (uint32_t)VP_W) ? (int32_t)dw : VP_W;
    int32_t draw_h = (dh < (uint32_t)VP_H) ? (int32_t)dh : VP_H;
    int32_t dst_x0 = (dw < (uint32_t)VP_W) ? ((VP_W - (int32_t)dw) / 2) : 0;
    int32_t dst_y0 = (dh < (uint32_t)VP_H) ? ((VP_H - (int32_t)dh) / 2) : 0;
    int32_t src_off_x = (dw > (uint32_t)VP_W) ? g_pan_x : 0;
    int32_t src_off_y = (dh > (uint32_t)VP_H) ? g_pan_y : 0;

    uint32_t iw = g_img_w;
    uint32_t ih = g_img_h;
    const uint8_t *rgba = g_img_rgba;

    if (dw == iw && dh == ih) {
        /* Exact 1:1 pixel blit with alpha blend over checkerboard. */
        for (int32_t dy = 0; dy < draw_h; dy++) {
            int32_t vy = dst_y0 + dy;
            uint32_t sy = (uint32_t)(src_off_y + dy);
            uint32_t *dst_row = fb + (size_t)(VP_Y + vy) * (size_t)stride + (size_t)VP_X;
            const uint8_t *src_row = rgba + (size_t)sy * (size_t)iw * 4u + (size_t)src_off_x * 4u;
            for (int32_t dx = 0; dx < draw_w; dx++) {
                const uint8_t *p = src_row + (size_t)dx * 4u;
                int32_t vx = dst_x0 + dx;
                uint32_t bg = dst_row[vx];
                dst_row[vx] = blend_rgba_over_rgb(p[0], p[1], p[2], p[3], bg);
            }
        }
        return;
    }

    if (iw > dw && ih > dh) {
        /* 2D box-filter downscale (premultiplied RGBA averaged per destination pixel). */
        uint32_t *sx_edges = (uint32_t *)malloc((size_t)(draw_w + 1) * sizeof(uint32_t));
        uint32_t *sy_edges = (uint32_t *)malloc((size_t)(draw_h + 1) * sizeof(uint32_t));
        if (sx_edges != NULL && sy_edges != NULL) {
            for (int32_t dx = 0; dx <= draw_w; dx++) {
                uint32_t ux = (uint32_t)(src_off_x + dx);
                sx_edges[dx] = (uint32_t)(((uint64_t)ux * (uint64_t)iw) / (uint64_t)dw);
            }
            for (int32_t dy = 0; dy <= draw_h; dy++) {
                uint32_t uy = (uint32_t)(src_off_y + dy);
                sy_edges[dy] = (uint32_t)(((uint64_t)uy * (uint64_t)ih) / (uint64_t)dh);
            }
            for (int32_t dy = 0; dy < draw_h; dy++) {
                uint32_t sy0 = sy_edges[dy];
                uint32_t sy1 = sy_edges[dy + 1];
                if (sy0 >= ih) sy0 = ih - 1u;
                if (sy1 <= sy0) sy1 = sy0 + 1u;
                if (sy1 > ih) sy1 = ih;
                int32_t vy = dst_y0 + dy;
                uint32_t *dst_row = fb + (size_t)(VP_Y + vy) * (size_t)stride + (size_t)VP_X;

                for (int32_t dx = 0; dx < draw_w; dx++) {
                    uint32_t sx0 = sx_edges[dx];
                    uint32_t sx1 = sx_edges[dx + 1];
                    if (sx0 >= iw) sx0 = iw - 1u;
                    if (sx1 <= sx0) sx1 = sx0 + 1u;
                    if (sx1 > iw) sx1 = iw;

                    uint32_t sr = 0, sg = 0, sb = 0, sa = 0, cnt = 0;
                    for (uint32_t sy = sy0; sy < sy1; sy++) {
                        const uint8_t *p = rgba + ((size_t)sy * (size_t)iw + (size_t)sx0) * 4u;
                        for (uint32_t sx = sx0; sx < sx1; sx++) {
                            uint32_t a = p[3];
                            sr += p[0] * a;
                            sg += p[1] * a;
                            sb += p[2] * a;
                            sa += a;
                            p += 4;
                        }
                        cnt += (sx1 - sx0);
                    }
                    int32_t vx = dst_x0 + dx;
                    uint32_t avg_a = sa / cnt;
                    if (avg_a == 0u) continue;
                    if (avg_a == 255u) {
                        uint32_t r = (sr / cnt + 127u) / 255u;
                        uint32_t g = (sg / cnt + 127u) / 255u;
                        uint32_t b = (sb / cnt + 127u) / 255u;
                        if (r > 255u) r = 255u;
                        if (g > 255u) g = 255u;
                        if (b > 255u) b = 255u;
                        dst_row[vx] = (r << 16) | (g << 8) | b;
                    } else {
                        uint32_t bg = dst_row[vx];
                        uint32_t br = (bg >> 16) & 0xFFu;
                        uint32_t bg_c = (bg >> 8) & 0xFFu;
                        uint32_t bb = bg & 0xFFu;
                        uint32_t ia = 255u - avg_a;
                        uint32_t r = (sr / cnt + br * ia + 127u) / 255u;
                        uint32_t g = (sg / cnt + bg_c * ia + 127u) / 255u;
                        uint32_t b = (sb / cnt + bb * ia + 127u) / 255u;
                        if (r > 255u) r = 255u;
                        if (g > 255u) g = 255u;
                        if (b > 255u) b = 255u;
                        dst_row[vx] = (r << 16) | (g << 8) | b;
                    }
                }
            }
            free(sx_edges);
            free(sy_edges);
            return;
        }
        if (sx_edges != NULL) free(sx_edges);
        if (sy_edges != NULL) free(sy_edges);
    }

    /* 16.16 fixed-point bilinear interpolation for upscaling or mixed axes. */
    uint64_t x_step = (dw > 1u && iw > 1u)
        ? (((uint64_t)(iw - 1u) << 16) / (uint64_t)(dw - 1u)) : 0u;
    uint64_t y_step = (dh > 1u && ih > 1u)
        ? (((uint64_t)(ih - 1u) << 16) / (uint64_t)(dh - 1u)) : 0u;

    for (int32_t dy = 0; dy < draw_h; dy++) {
        uint64_t fy = (uint64_t)(src_off_y + dy) * y_step;
        uint32_t y0 = (uint32_t)(fy >> 16);
        if (y0 >= ih) y0 = ih - 1u;
        uint32_t y1 = (y0 + 1u < ih) ? (y0 + 1u) : y0;
        uint32_t wy = (uint32_t)((fy >> 8) & 0xFFu);
        uint32_t iwy = 256u - wy;

        const uint8_t *row0 = rgba + (size_t)y0 * (size_t)iw * 4u;
        const uint8_t *row1 = rgba + (size_t)y1 * (size_t)iw * 4u;
        int32_t vy = dst_y0 + dy;
        uint32_t *dst_row = fb + (size_t)(VP_Y + vy) * (size_t)stride + (size_t)VP_X;

        for (int32_t dx = 0; dx < draw_w; dx++) {
            uint64_t fx = (uint64_t)(src_off_x + dx) * x_step;
            uint32_t x0 = (uint32_t)(fx >> 16);
            if (x0 >= iw) x0 = iw - 1u;
            uint32_t x1 = (x0 + 1u < iw) ? (x0 + 1u) : x0;
            uint32_t wx = (uint32_t)((fx >> 8) & 0xFFu);
            uint32_t iwx = 256u - wx;

            const uint8_t *p00 = row0 + (size_t)x0 * 4u;
            const uint8_t *p10 = row0 + (size_t)x1 * 4u;
            const uint8_t *p01 = row1 + (size_t)x0 * 4u;
            const uint8_t *p11 = row1 + (size_t)x1 * 4u;

            uint32_t w00 = iwx * iwy;
            uint32_t w10 = wx * iwy;
            uint32_t w01 = iwx * wy;
            uint32_t w11 = wx * wy;

            uint32_t r = (p00[0] * w00 + p10[0] * w10 + p01[0] * w01 + p11[0] * w11) >> 16;
            uint32_t g = (p00[1] * w00 + p10[1] * w10 + p01[1] * w01 + p11[1] * w11) >> 16;
            uint32_t b = (p00[2] * w00 + p10[2] * w10 + p01[2] * w01 + p11[2] * w11) >> 16;
            uint32_t a = (p00[3] * w00 + p10[3] * w10 + p01[3] * w01 + p11[3] * w11) >> 16;
            int32_t vx = dst_x0 + dx;
            dst_row[vx] = blend_rgba_over_rgb(r, g, b, a, dst_row[vx]);
        }
    }
}

static void render_status_bar(int zoom_pct) {
    gfx_fill_rect(&g_win, 0, SB_Y, WIN_W, SB_H, COL_STATUS_BG);
    gfx_fill_rect(&g_win, 0, SB_Y, WIN_W, 1, COL_BORDER);

    if (g_prompt_active) {
        gfx_draw_text(&g_win, PROMPT_LBL_X, PROMPT_TY, "Open:", COL_TEXT, COL_STATUS_BG);
        gfx_fill_rect(&g_win, PROMPT_BOX_X, PROMPT_BOX_Y, PROMPT_BOX_W, PROMPT_BOX_H, COL_PROMPT_BG);
        gfx_draw_border(&g_win, PROMPT_BOX_X, PROMPT_BOX_Y, PROMPT_BOX_W, PROMPT_BOX_H, COL_ACCENT_HI);

        char vis[PROMPT_VIS + 1];
        int copy_n = g_plen - g_pscroll;
        if (copy_n < 0) copy_n = 0;
        if (copy_n > PROMPT_VIS) copy_n = PROMPT_VIS;
        if (copy_n > 0) {
            memcpy(vis, g_pbuf + g_pscroll, (size_t)copy_n);
        }
        vis[copy_n] = '\0';
        gfx_draw_text(&g_win, PROMPT_TX, PROMPT_TY, vis, COL_TEXT, COL_PROMPT_BG);

        if (g_cursor_vis) {
            int cx_idx = g_pcursor - g_pscroll;
            if (cx_idx >= 0 && cx_idx <= PROMPT_VIS) {
                int32_t cx = PROMPT_TX + cx_idx * FONT_WIDTH;
                gfx_fill_rect(&g_win, cx, PROMPT_TY, 2, FONT_HEIGHT, COL_ACCENT_HI);
            }
        }
        return;
    }

    if (g_status_temp) {
        draw_clipped_text(10, SB_Y + 8, g_status_msg, 82, g_status_col, COL_STATUS_BG);
        return;
    }

    if (g_img_rgba != NULL) {
        char info[128];
        if (g_file_count > 0 && g_cur_idx >= 0) {
            snprintf(info, sizeof(info), "%s  |  %ux%u  |  %d%%  |  %d/%d",
                     path_basename(g_cur_path), g_img_w, g_img_h,
                     zoom_pct, g_cur_idx + 1, g_file_count);
        } else {
            snprintf(info, sizeof(info), "%s  |  %ux%u  |  %d%%",
                     path_basename(g_cur_path), g_img_w, g_img_h, zoom_pct);
        }
        draw_clipped_text(10, SB_Y + 8, info, 82, COL_TEXT, COL_STATUS_BG);
    } else if (g_err_msg[0] != '\0') {
        draw_clipped_text(10, SB_Y + 8, g_err_msg, 82, COL_ERR, COL_STATUS_BG);
    } else if (g_info_msg[0] != '\0') {
        draw_clipped_text(10, SB_Y + 8, g_info_msg, 82, COL_MUTED, COL_STATUS_BG);
    } else {
        gfx_draw_text(&g_win, 10, SB_Y + 8, "Ready", COL_MUTED, COL_STATUS_BG);
    }
}

static void render(void) {
    uint32_t dw = 0, dh = 0;
    int zoom_pct = 100;
    if (g_img_rgba != NULL) {
        compute_display_dims(&dw, &dh, &zoom_pct);
        clamp_pan(dw, dh);
    }

    /* Window background */
    gfx_fill_rect(&g_win, 0, 0, WIN_W, WIN_H, COL_BG);

    /* Toolbar */
    gfx_fill_rect(&g_win, 0, 0, WIN_W, TB_H, COL_TOOLBAR);
    gfx_fill_rect(&g_win, 0, TB_H, WIN_W, 1, COL_BORDER);

    int has_img = (g_img_rgba != NULL);
    int can_nav = (g_file_count > 1);
    int fit_active = (g_zoom_mode == ZOOM_FIT);
    int one_active = (g_zoom_mode == ZOOM_CUSTOM && g_zoom_pct == 100);

    draw_button(BTN_OPEN_X, BTN_Y, BTN_OPEN_W, BTN_H, "Open",
                g_prompt_active ? COL_ACCENT : COL_BTN,
                g_prompt_active ? COL_ACCENT_HI : COL_BORDER, COL_TEXT);
    draw_button(BTN_PREV_X, BTN_Y, BTN_PREV_W, BTN_H, "Prev",
                can_nav ? COL_BTN : COL_BTN_DIS, COL_BORDER,
                can_nav ? COL_TEXT : COL_MUTED);
    draw_button(BTN_NEXT_X, BTN_Y, BTN_NEXT_W, BTN_H, "Next",
                can_nav ? COL_BTN : COL_BTN_DIS, COL_BORDER,
                can_nav ? COL_TEXT : COL_MUTED);

    gfx_fill_rect(&g_win, 184, 8, 1, 22, COL_BORDER);

    draw_button(BTN_FIT_X, BTN_Y, BTN_FIT_W, BTN_H, "Fit",
                fit_active ? COL_ACCENT : COL_BTN,
                fit_active ? COL_ACCENT_HI : COL_BORDER, COL_TEXT);
    draw_button(BTN_1TO1_X, BTN_Y, BTN_1TO1_W, BTN_H, "1:1",
                one_active ? COL_ACCENT : COL_BTN,
                one_active ? COL_ACCENT_HI : COL_BORDER, COL_TEXT);
    draw_button(BTN_ZOUT_X, BTN_Y, BTN_ZOUT_W, BTN_H, "-",
                COL_BTN, COL_BORDER, has_img ? COL_TEXT : COL_MUTED);
    draw_button(BTN_ZIN_X, BTN_Y, BTN_ZIN_W, BTN_H, "+",
                COL_BTN, COL_BORDER, has_img ? COL_TEXT : COL_MUTED);

    if (has_img) {
        char zbuf[16];
        snprintf(zbuf, sizeof(zbuf), "%d%%", zoom_pct);
        gfx_draw_text(&g_win, ZOOM_LBL_X, BTN_Y + 5, zbuf, COL_MUTED, COL_TOOLBAR);
    }

    draw_button(BTN_WALL_X, BTN_Y, BTN_WALL_W, BTN_H, "Set Wall",
                has_img ? COL_ACCENT : COL_BTN_DIS,
                has_img ? COL_ACCENT_HI : COL_BORDER,
                has_img ? COL_TEXT : COL_MUTED);

    /* Viewport */
    gfx_draw_border(&g_win, VP_X - 1, VP_Y - 1, VP_W + 2, VP_H + 2, COL_BORDER);
    render_viewport_checkerboard();

    if (has_img) {
        render_viewport_image(dw, dh);
    } else if (g_err_msg[0] != '\0') {
        gfx_fill_rect(&g_win, VP_X, VP_Y, VP_W, VP_H, COL_PROMPT_BG);
        draw_centered_text(VP_X + VP_W / 2, VP_Y + VP_H / 2,
                           g_err_msg, COL_ERR, COL_PROMPT_BG);
    } else if (g_info_msg[0] != '\0') {
        gfx_fill_rect(&g_win, VP_X, VP_Y, VP_W, VP_H, COL_PROMPT_BG);
        draw_centered_text(VP_X + VP_W / 2, VP_Y + VP_H / 2,
                           g_info_msg, COL_MUTED, COL_PROMPT_BG);
    }

    /* Status bar */
    render_status_bar(zoom_pct);

    (void)win_present(g_win.id, NULL);
}

/* -------------------------------------------------------------------------- */
/* Open prompt helpers                                                        */
/* -------------------------------------------------------------------------- */

static void start_open_prompt(void) {
    g_prompt_active = 1;
    g_dragging = 0;
    if (g_cur_path[0] != '\0') {
        strncpy(g_pbuf, g_cur_path, sizeof(g_pbuf) - 1);
    } else if (disk_available()) {
        strncpy(g_pbuf, PIC_DIR "/", sizeof(g_pbuf) - 1);
    } else {
        g_pbuf[0] = '\0';
    }
    g_pbuf[sizeof(g_pbuf) - 1] = '\0';
    g_plen = (int)strlen(g_pbuf);
    g_pcursor = g_plen;
    g_pscroll = 0;
    ensure_prompt_visible();
    blink_reset();
}

static void cancel_open_prompt(void) {
    g_prompt_active = 0;
    g_cursor_vis = 0;
}

static int handle_prompt_key(const struct win_event *ev) {
    uint32_t kc = ev->keycode;

    if (kc == KEY_ESC) {
        cancel_open_prompt();
        return 1;
    }
    if (kc == KEY_ENTER || kc == KEY_KP_ENTER) {
        char path[VFS_PATH_MAX];
        strncpy(path, g_pbuf, sizeof(path) - 1);
        path[sizeof(path) - 1] = '\0';
        cancel_open_prompt();
        open_path_and_scan(path);
        return 1;
    }
    if (kc == KEY_LEFT) {
        if (g_pcursor > 0) g_pcursor--;
        ensure_prompt_visible();
        blink_reset();
        return 1;
    }
    if (kc == KEY_RIGHT) {
        if (g_pcursor < g_plen) g_pcursor++;
        ensure_prompt_visible();
        blink_reset();
        return 1;
    }
    if (kc == KEY_HOME) {
        g_pcursor = 0;
        ensure_prompt_visible();
        blink_reset();
        return 1;
    }
    if (kc == KEY_END) {
        g_pcursor = g_plen;
        ensure_prompt_visible();
        blink_reset();
        return 1;
    }
    if (kc == KEY_BACKSPACE) {
        if (g_pcursor > 0) {
            memmove(g_pbuf + g_pcursor - 1, g_pbuf + g_pcursor, (size_t)(g_plen - g_pcursor) + 1u);
            g_pcursor--;
            g_plen--;
            ensure_prompt_visible();
        }
        blink_reset();
        return 1;
    }
    if (kc == KEY_DELETE) {
        if (g_pcursor < g_plen) {
            memmove(g_pbuf + g_pcursor, g_pbuf + g_pcursor + 1, (size_t)(g_plen - g_pcursor));
            g_plen--;
            ensure_prompt_visible();
        }
        blink_reset();
        return 1;
    }

    if (!(ev->modifiers & (KEY_MOD_CTRL | KEY_MOD_ALT)) &&
        ev->ch >= 32u && ev->ch < 127u &&
        g_plen < (int)(sizeof(g_pbuf) - 1)) {
        memmove(g_pbuf + g_pcursor + 1, g_pbuf + g_pcursor, (size_t)(g_plen - g_pcursor) + 1u);
        g_pbuf[g_pcursor] = (char)ev->ch;
        g_pcursor++;
        g_plen++;
        ensure_prompt_visible();
        blink_reset();
        return 1;
    }

    return 0;
}

static void prompt_click_cursor(int32_t mx) {
    int rel = (mx - PROMPT_TX + FONT_WIDTH / 2) / FONT_WIDTH;
    if (rel < 0) rel = 0;
    if (rel > PROMPT_VIS) rel = PROMPT_VIS;
    int pos = g_pscroll + rel;
    if (pos < 0) pos = 0;
    if (pos > g_plen) pos = g_plen;
    g_pcursor = pos;
    ensure_prompt_visible();
    blink_reset();
}

/* -------------------------------------------------------------------------- */
/* Entry point                                                                */
/* -------------------------------------------------------------------------- */

int main(int argc, char **argv) {
    if (win_create(WIN_INIT_X, WIN_INIT_Y, WIN_W, WIN_H, "Image Viewer", &g_win) != 0) {
        return 1;
    }

    if (argc >= 2 && argv[1] != NULL && argv[1][0] != '\0') {
        open_path_and_scan(argv[1]);
    } else if (disk_available()) {
        struct vfs_stat st;
        if (sys_stat(PIC_DIR, &st) == 0 && st.type == VFS_TYPE_DIR) {
            scan_dir(PIC_DIR, NULL);
            if (g_file_count > 0) {
                char first[VFS_PATH_MAX];
                build_child_path(first, sizeof(first), g_cur_dir, g_files[0].name);
                g_cur_idx = 0;
                (void)load_image_file(first);
            } else {
                strncpy(g_info_msg, "No images found in /disk/Pictures. Use Open (Ctrl+O).",
                        sizeof(g_info_msg) - 1);
            }
        } else {
            strncpy(g_info_msg, "No /disk/Pictures folder. Use Open (Ctrl+O).",
                    sizeof(g_info_msg) - 1);
        }
    } else {
        strncpy(g_info_msg, "No /disk mounted. Use Open or pass a path.",
                sizeof(g_info_msg) - 1);
    }

    render();

    int running = 1;
    struct win_event ev;
    while (running) {
        int64_t rc = win_wait_event(g_win.id, &ev, 80);
        if (rc < 0) break;

        int dirty = 0;
        if (rc == 0) {
            if (g_prompt_active) {
                int vis = compute_blink_vis();
                if (vis != g_cursor_vis) {
                    g_cursor_vis = vis;
                    render_status_bar(g_zoom_pct);
                    struct win_rect dmg = { 0, SB_Y, WIN_W, SB_H };
                    (void)win_present(g_win.id, &dmg);
                }
            }
            continue;
        }

        if (ev.type == WIN_EV_CLOSE) {
            running = 0;
        } else if (ev.type == WIN_EV_FOCUS_IN) {
            g_focused = 1;
            if (g_prompt_active) {
                blink_reset();
                dirty = 1;
            }
        } else if (ev.type == WIN_EV_FOCUS_OUT) {
            g_focused = 0;
            g_dragging = 0;
            if (g_prompt_active && g_cursor_vis) {
                g_cursor_vis = 0;
                dirty = 1;
            }
        } else if (ev.type == WIN_EV_KEY_DOWN) {
            if (g_prompt_active) {
                dirty = handle_prompt_key(&ev);
            } else if (ev.keycode == KEY_ESC) {
                running = 0;
            } else if (ev.keycode == KEY_O && (ev.modifiers & KEY_MOD_CTRL)) {
                start_open_prompt();
                dirty = 1;
            } else if (ev.keycode == KEY_LEFT) {
                if (g_file_count > 1) {
                    navigate_relative(-1);
                    dirty = 1;
                }
            } else if (ev.keycode == KEY_RIGHT) {
                if (g_file_count > 1) {
                    navigate_relative(1);
                    dirty = 1;
                }
            } else if (ev.keycode == KEY_F) {
                set_zoom_fit();
                dirty = 1;
            } else if (ev.keycode == KEY_1) {
                set_zoom_1to1();
                dirty = 1;
            } else if (ev.keycode == KEY_EQUAL || ev.keycode == KEY_KP_PLUS ||
                       (!(ev.modifiers & (KEY_MOD_CTRL | KEY_MOD_ALT)) &&
                        (ev.ch == '+' || ev.ch == '='))) {
                if (g_img_rgba != NULL) {
                    zoom_in();
                    dirty = 1;
                }
            } else if (ev.keycode == KEY_MINUS || ev.keycode == KEY_KP_MINUS ||
                       (!(ev.modifiers & (KEY_MOD_CTRL | KEY_MOD_ALT)) && ev.ch == '-')) {
                if (g_img_rgba != NULL) {
                    zoom_out();
                    dirty = 1;
                }
            }
        } else if (ev.type == WIN_EV_MOUSE_DOWN && (ev.changed & MOUSE_BTN_LEFT)) {
            int32_t mx = ev.mouse_x;
            int32_t my = ev.mouse_y;

            if (g_prompt_active && pt_in(mx, my, PROMPT_BOX_X, PROMPT_BOX_Y, PROMPT_BOX_W, PROMPT_BOX_H)) {
                prompt_click_cursor(mx);
                dirty = 1;
            } else if (pt_in(mx, my, BTN_OPEN_X, BTN_Y, BTN_OPEN_W, BTN_H)) {
                start_open_prompt();
                dirty = 1;
            } else if (pt_in(mx, my, BTN_PREV_X, BTN_Y, BTN_PREV_W, BTN_H)) {
                if (g_prompt_active) {
                    cancel_open_prompt();
                    dirty = 1;
                }
                if (g_file_count > 1) {
                    navigate_relative(-1);
                    dirty = 1;
                }
            } else if (pt_in(mx, my, BTN_NEXT_X, BTN_Y, BTN_NEXT_W, BTN_H)) {
                if (g_prompt_active) {
                    cancel_open_prompt();
                    dirty = 1;
                }
                if (g_file_count > 1) {
                    navigate_relative(1);
                    dirty = 1;
                }
            } else if (pt_in(mx, my, BTN_FIT_X, BTN_Y, BTN_FIT_W, BTN_H)) {
                if (g_prompt_active) cancel_open_prompt();
                set_zoom_fit();
                dirty = 1;
            } else if (pt_in(mx, my, BTN_1TO1_X, BTN_Y, BTN_1TO1_W, BTN_H)) {
                if (g_prompt_active) cancel_open_prompt();
                set_zoom_1to1();
                dirty = 1;
            } else if (pt_in(mx, my, BTN_ZOUT_X, BTN_Y, BTN_ZOUT_W, BTN_H)) {
                if (g_prompt_active) {
                    cancel_open_prompt();
                    dirty = 1;
                }
                if (g_img_rgba != NULL) {
                    zoom_out();
                    dirty = 1;
                }
            } else if (pt_in(mx, my, BTN_ZIN_X, BTN_Y, BTN_ZIN_W, BTN_H)) {
                if (g_prompt_active) {
                    cancel_open_prompt();
                    dirty = 1;
                }
                if (g_img_rgba != NULL) {
                    zoom_in();
                    dirty = 1;
                }
            } else if (pt_in(mx, my, BTN_WALL_X, BTN_Y, BTN_WALL_W, BTN_H)) {
                if (g_prompt_active) cancel_open_prompt();
                action_set_wallpaper();
                dirty = 1;
            } else if (pt_in(mx, my, VP_X, VP_Y, VP_W, VP_H)) {
                if (g_prompt_active) {
                    cancel_open_prompt();
                    dirty = 1;
                }
                if (g_img_rgba != NULL) {
                    uint32_t dw = 0, dh = 0;
                    int pct = 100;
                    compute_display_dims(&dw, &dh, &pct);
                    if (dw > (uint32_t)VP_W || dh > (uint32_t)VP_H) {
                        g_dragging = 1;
                        g_drag_last_x = mx;
                        g_drag_last_y = my;
                    }
                }
            } else if (g_prompt_active) {
                cancel_open_prompt();
                dirty = 1;
            }
        } else if (ev.type == WIN_EV_MOUSE_UP && (ev.changed & MOUSE_BTN_LEFT)) {
            g_dragging = 0;
        } else if (ev.type == WIN_EV_MOUSE_MOVE && g_dragging) {
            if ((ev.buttons & MOUSE_BTN_LEFT) == 0) {
                g_dragging = 0;
            } else if (g_img_rgba != NULL) {
                uint32_t dw = 0, dh = 0;
                int pct = 100;
                compute_display_dims(&dw, &dh, &pct);
                int32_t dx = ev.mouse_x - g_drag_last_x;
                int32_t dy = ev.mouse_y - g_drag_last_y;
                if (dx != 0 || dy != 0) {
                    int32_t old_px = g_pan_x;
                    int32_t old_py = g_pan_y;
                    g_pan_x -= dx;
                    g_pan_y -= dy;
                    clamp_pan(dw, dh);
                    g_drag_last_x = ev.mouse_x;
                    g_drag_last_y = ev.mouse_y;
                    if (g_pan_x != old_px || g_pan_y != old_py) {
                        dirty = 1;
                    }
                }
            }
        }

        if (dirty) {
            render();
        }
    }

    clear_image();
    (void)win_destroy(g_win.id);
    return 0;
}

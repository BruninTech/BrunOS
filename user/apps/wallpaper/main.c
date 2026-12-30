#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "brunos/fs.h"
#include "brunos/gui.h"
#include "brunos/input.h"
#include "brunos/syscall.h"
#include "brunos/sysinfo.h"
#include "brunos/theme.h"
#include "stb_image.h"

#define WIN_W 600
#define WIN_H 460
#define TASKBAR_H 38

#define MAX_WALL_FILE_SIZE (64ULL * 1024ULL * 1024ULL)
#define MAX_WALL_DIM       8192
#define MAX_WALL_PIXELS    32000000ULL
#define IO_CHUNK_MAX       65536u
#define READ_BUF_SIZE      32768

#define CFG_PATH       "/disk/System/wallpaper.cfg"
#define CACHE_PATH     "/disk/System/wallpaper.cache"
#define THEME_CFG_PATH "/disk/System/theme.cfg"
#define DISK_ROOT      "/disk"
#define PIC_DIR        "/disk/Pictures"

static struct brunos_theme g_theme;       /* Active OS theme (for UI chrome) */
static struct brunos_theme g_draft;       /* Draft theme being edited */
static struct brunos_theme g_custom_save; /* Remembered custom colors */

#define COL_BG         (g_theme.win_bg)
#define COL_PANEL      (g_theme.panel_bg)
#define COL_PANEL_BDR  (g_theme.border_inactive)
#define COL_ACCENT     (g_theme.title_active)
#define COL_ACCENT_HI  (g_theme.border_active)
#define COL_BTN        (g_theme.accent)
#define COL_BTN_ALT    (g_theme.btn_bg)
#define COL_ROW_SEL    (g_theme.accent)
#define COL_TEXT       (g_theme.text_primary)
#define COL_MUTED      (g_theme.text_muted)
#define COL_OK         (theme_luma(g_theme.panel_bg) >= 145u ? 0x0015803Du : 0x004ADE80u)
#define COL_ERR        (theme_luma(g_theme.panel_bg) >= 145u ? 0x00B91C1Cu : 0x00F87171u)
#define COL_DIR        (theme_luma(g_theme.panel_bg) >= 145u ? 0x00B45309u : 0x00FBBF24u)
#define COL_STATUS_BG  (g_theme.panel_bg)

/* Top header tabs */
#define TAB_THEME_X 20
#define TAB_WALL_X  144
#define TAB_Y       50
#define TAB_W       118
#define TAB_H       28

/* Theme tab layout */
#define PRESET_X0   20
#define PRESET_Y    90
#define PRESET_W    134
#define PRESET_H    38
#define PRESET_GAP  8

#define PREV_X      20
#define PREV_Y      138
#define PREV_W      248
#define PREV_H      138

#define APPLY_TH_X  20
#define APPLY_TH_Y  374
#define APPLY_TH_W  176
#define APPLY_TH_H  34

#define RESET_TH_X  204
#define RESET_TH_Y  374
#define RESET_TH_W  90
#define RESET_TH_H  34

#define ROLE_COUNT  10
#define ROLE_X0     282
#define ROLE_Y0     138
#define ROLE_W      146
#define ROLE_H      24
#define ROLE_COL_GAP 6
#define ROLE_ROW_GAP 4

#define SLIDER_X    314
#define SLIDER_W    180
#define SLIDER_H    16
#define SLIDER_Y0   288
#define SLIDER_GAP  26

/* Wallpaper tab layout */
#define SW_COLS   3
#define SW_ROWS   4
#define SW_COUNT  12
#define SW_X0     20
#define SW_Y0     112
#define SW_W      66
#define SW_H      38
#define SW_GAP    10

#define SOLID_BTN_X 20
#define SOLID_BTN_Y 362
#define SOLID_BTN_W 218
#define SOLID_BTN_H 36

#define PATH_X    264
#define PATH_Y    108
#define PATH_W    254
#define PATH_H    26

#define UP_BTN_X  524
#define UP_BTN_Y  108
#define UP_BTN_W  56
#define UP_BTN_H  26

#define LIST_X    264
#define LIST_Y    142
#define LIST_W    316
#define LIST_H    208
#define LIST_ROWS 9
#define ROW_H     22

#define IMG_BTN_X 264
#define IMG_BTN_Y 362
#define IMG_BTN_W 316
#define IMG_BTN_H 36

#define STATUS_Y  422
#define STATUS_H  38

#define MAX_ENTRIES 128

struct swatch {
    uint32_t color;
    const char *name;
};

static const struct swatch g_swatches[SW_COUNT] = {
    { 0x000F2942u, "Dark Blue"    },
    { 0x001E3A5Fu, "Steel Blue"   },
    { 0x000B4F6Cu, "Deep Teal"    },
    { 0x0014532Du, "Forest Green" },
    { 0x003F6212u, "Olive"        },
    { 0x007C2D12u, "Sienna"       },
    { 0x007F1D1Du, "Crimson"      },
    { 0x00581C87u, "Purple"       },
    { 0x00312E81u, "Indigo"       },
    { 0x001E293Bu, "Slate"        },
    { 0x000F172Au, "Midnight"     },
    { 0x0027272Au, "Charcoal"     },
};

static const char *const g_role_labels[ROLE_COUNT] = {
    "Title Act", "Title Inact",
    "Taskbar",   "Start Btn",
    "Menu Bg",   "Window Bg",
    "Text",      "Border",
    "Accent",    "Watermark"
};

struct wall_cache_hdr {
    char magic[4];
    uint32_t width;
    uint32_t height;
    uint32_t reserved;
};

struct file_entry {
    char name[VFS_NAME_MAX];
    uint32_t type;
    uint64_t size;
};

struct vfs_reader {
    int fd;
    uint8_t buf[READ_BUF_SIZE];
    int pos;
    int len;
    int eof;
};

static struct win_info g_win;
static uint32_t g_fb_w = 0;
static uint32_t g_fb_h = 0;

static int g_tab = 0; /* 0 = Theme, 1 = Wallpaper */
static int g_sel_role = 0;
static int g_drag_slider = -1; /* 0=R, 1=G, 2=B */

static int g_sel_swatch = 0;
static uint32_t g_cur_color = 0x000F2942u;
static char g_cur_mode[16] = "solid";
static char g_saved_path[VFS_PATH_MAX];

static int g_disk_ok = 0;
static char g_dir[VFS_PATH_MAX];
static struct file_entry g_entries[MAX_ENTRIES];
static int g_entry_count = 0;
static int g_sel_entry = -1;
static int g_scroll = 0;
static int g_last_click_idx = -1;
static uint64_t g_last_click_ms = 0;

static char g_status[96];
static uint32_t g_status_col = 0x0094A3B8u;

static int pt_in(int32_t px, int32_t py, int32_t x, int32_t y, int32_t w, int32_t h) {
    return px >= x && px < x + w && py >= y && py < y + h;
}

static void set_status(const char *msg, uint32_t col) {
    strncpy(g_status, msg, sizeof(g_status) - 1);
    g_status[sizeof(g_status) - 1] = '\0';
    g_status_col = col;
}

static uint32_t *role_ptr(struct brunos_theme *t, int idx) {
    switch (idx) {
    case 0: return &t->title_active;
    case 1: return &t->title_inactive;
    case 2: return &t->taskbar_bg;
    case 3: return &t->start_bg;
    case 4: return &t->menu_bg;
    case 5: return &t->win_bg;
    case 6: return &t->text_primary;
    case 7: return &t->border_active;
    case 8: return &t->accent;
    case 9: return &t->watermark_text;
    default: return &t->accent;
    }
}

static void draw_clipped_text(int32_t x, int32_t y, const char *s, int max_chars,
                              uint32_t fg, uint32_t bg) {
    char buf[96];
    if (max_chars < 0) return;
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

static int query_fb_dims(void) {
    struct brunos_sysinfo si;
    memset(&si, 0, sizeof(si));
    if (sys_sysinfo(&si) != 0 || si.fb_width == 0 || si.fb_height == 0) {
        return -1;
    }
    g_fb_w = (uint32_t)si.fb_width;
    g_fb_h = (uint32_t)si.fb_height;
    return 0;
}

static void load_config(void) {
    strncpy(g_cur_mode, "solid", sizeof(g_cur_mode));
    g_cur_color = 0x000F2942u;
    g_saved_path[0] = '\0';

    int fd = (int)sys_open(CFG_PATH, VFS_O_RDONLY);
    if (fd < 0) return;

    char buf[384];
    int64_t n = sys_read(fd, buf, sizeof(buf) - 1);
    (void)sys_close(fd);
    if (n <= 0) return;
    buf[n] = '\0';

    char *p = buf;
    while (*p != '\0') {
        char *line = p;
        while (*p != '\0' && *p != '\n' && *p != '\r') p++;
        if (*p != '\0') {
            *p++ = '\0';
            while (*p == '\n' || *p == '\r') p++;
        }
        if (strncmp(line, "mode=", 5) == 0) {
            strncpy(g_cur_mode, line + 5, sizeof(g_cur_mode) - 1);
            g_cur_mode[sizeof(g_cur_mode) - 1] = '\0';
        } else if (strncmp(line, "color=", 6) == 0) {
            g_cur_color = parse_hex_color(line + 6, 0x000F2942u);
        } else if (strncmp(line, "path=", 5) == 0) {
            strncpy(g_saved_path, line + 5, sizeof(g_saved_path) - 1);
            g_saved_path[sizeof(g_saved_path) - 1] = '\0';
        }
    }

    for (int i = 0; i < SW_COUNT; i++) {
        if (g_swatches[i].color == g_cur_color) {
            g_sel_swatch = i;
            break;
        }
    }
}

static int disk_available(void) {
    struct vfs_stat st;
    return (sys_stat(DISK_ROOT, &st) == 0 && st.type == VFS_TYPE_DIR);
}

static int save_theme_config(const struct brunos_theme *t) {
    if (!disk_available()) return 0;
    (void)sys_mkdir("/disk/System");
    int fd = (int)sys_open(THEME_CFG_PATH, VFS_O_WRONLY | VFS_O_CREAT | VFS_O_TRUNC);
    if (fd < 0) return -1;
    char buf[512];
    int len = snprintf(buf, sizeof(buf),
        "id=%u\n"
        "luna_bevel=%u\n"
        "title_active=%06x\n"
        "title_inactive=%06x\n"
        "taskbar_bg=%06x\n"
        "start_bg=%06x\n"
        "menu_bg=%06x\n"
        "win_bg=%06x\n"
        "text_primary=%06x\n"
        "border_active=%06x\n"
        "accent=%06x\n"
        "watermark_text=%06x\n",
        t->id,
        (t->flags & THEME_FLAG_LUNA_BEVEL) ? 1u : 0u,
        t->title_active & 0xFFFFFFu,
        t->title_inactive & 0xFFFFFFu,
        t->taskbar_bg & 0xFFFFFFu,
        t->start_bg & 0xFFFFFFu,
        t->menu_bg & 0xFFFFFFu,
        t->win_bg & 0xFFFFFFu,
        t->text_primary & 0xFFFFFFu,
        t->border_active & 0xFFFFFFu,
        t->accent & 0xFFFFFFu,
        t->watermark_text & 0xFFFFFFu);
    int rc = (len > 0 && write_all(fd, buf, (size_t)len) == len) ? 0 : -1;
    (void)sys_close(fd);
    return rc;
}

static int save_solid_config(uint32_t color) {
    if (!disk_available()) return 0;
    (void)sys_mkdir("/disk/System");
    int fd = (int)sys_open(CFG_PATH, VFS_O_WRONLY | VFS_O_CREAT | VFS_O_TRUNC);
    if (fd < 0) return -1;
    char buf[96];
    int len = snprintf(buf, sizeof(buf), "mode=solid\ncolor=%06x\n",
                       (unsigned)(color & 0x00FFFFFFu));
    int rc = (len > 0 && write_all(fd, buf, (size_t)len) == len) ? 0 : -1;
    (void)sys_close(fd);
    (void)sys_unlink(CACHE_PATH);
    return rc;
}

static int save_image_config_and_cache(uint32_t color, const char *path,
                                       const uint32_t *pixels, uint32_t w, uint32_t h) {
    if (!disk_available()) return 0;
    (void)sys_mkdir("/disk/System");

    int cfd = (int)sys_open(CACHE_PATH, VFS_O_WRONLY | VFS_O_CREAT | VFS_O_TRUNC);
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
        (void)sys_unlink(CACHE_PATH);
        return -1;
    }

    int fd = (int)sys_open(CFG_PATH, VFS_O_WRONLY | VFS_O_CREAT | VFS_O_TRUNC);
    if (fd < 0) return -1;
    char buf[384];
    int len = snprintf(buf, sizeof(buf), "mode=image\ncolor=%06x\npath=%s\n",
                       (unsigned)(color & 0x00FFFFFFu), path);
    if (len <= 0 || write_all(fd, buf, (size_t)len) != len) {
        rc = -1;
    }
    (void)sys_close(fd);
    return rc;
}

static int apply_solid_wallpaper(uint32_t color, int persist) {
    struct wallpaper_req req;
    memset(&req, 0, sizeof(req));
    req.mode = WALL_MODE_SOLID;
    req.color = color & 0x00FFFFFFu;

    if (win_set_wallpaper(&req) != 0) {
        return -1;
    }
    g_cur_color = color & 0x00FFFFFFu;
    strncpy(g_cur_mode, "solid", sizeof(g_cur_mode));
    if (persist) {
        return save_solid_config(g_cur_color);
    }
    return 0;
}

static void cover_scale_rgb_to_xrgb(const uint8_t *rgb, uint32_t iw, uint32_t ih,
                                    uint32_t *out, uint32_t ow, uint32_t oh) {
    uint32_t crop_x = 0, crop_y = 0, crop_w = iw, crop_h = ih;
    if ((uint64_t)iw * oh > (uint64_t)ih * ow) {
        crop_h = ih;
        crop_w = (uint32_t)(((uint64_t)ih * ow + oh / 2u) / oh);
        if (crop_w < 1u) crop_w = 1u;
        if (crop_w > iw) crop_w = iw;
        crop_x = (iw - crop_w) / 2u;
    } else {
        crop_w = iw;
        crop_h = (uint32_t)(((uint64_t)iw * oh + ow / 2u) / ow);
        if (crop_h < 1u) crop_h = 1u;
        if (crop_h > ih) crop_h = ih;
        crop_y = (ih - crop_h) / 2u;
    }

    if (crop_w > ow || crop_h > oh) {
        uint32_t *sx_edges = (uint32_t *)malloc((size_t)(ow + 1u) * sizeof(uint32_t));
        uint32_t *sy_edges = (uint32_t *)malloc((size_t)(oh + 1u) * sizeof(uint32_t));
        if (sx_edges != NULL && sy_edges != NULL) {
            for (uint32_t x = 0; x <= ow; x++) {
                sx_edges[x] = crop_x + (uint32_t)(((uint64_t)x * crop_w) / ow);
            }
            for (uint32_t y = 0; y <= oh; y++) {
                sy_edges[y] = crop_y + (uint32_t)(((uint64_t)y * crop_h) / oh);
            }
            for (uint32_t dy = 0; dy < oh; dy++) {
                uint32_t sy0 = sy_edges[dy];
                uint32_t sy1 = sy_edges[dy + 1u];
                if (sy1 <= sy0) sy1 = sy0 + 1u;
                if (sy1 > ih) sy1 = ih;
                uint32_t *dst_row = out + (size_t)dy * ow;

                for (uint32_t dx = 0; dx < ow; dx++) {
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
                    dst_row[dx] = ((sr / cnt) << 16) | ((sg / cnt) << 8) | (sb / cnt);
                }
            }
            free(sx_edges);
            free(sy_edges);
            return;
        }
        if (sx_edges != NULL) free(sx_edges);
        if (sy_edges != NULL) free(sy_edges);
    }

    uint64_t x_step = (ow > 1u && crop_w > 1u)
        ? (((uint64_t)(crop_w - 1u) << 16) / (ow - 1u)) : 0u;
    uint64_t y_step = (oh > 1u && crop_h > 1u)
        ? (((uint64_t)(crop_h - 1u) << 16) / (oh - 1u)) : 0u;

    for (uint32_t dy = 0; dy < oh; dy++) {
        uint64_t fy = ((uint64_t)crop_y << 16) + (uint64_t)dy * y_step;
        uint32_t y0 = (uint32_t)(fy >> 16);
        uint32_t y1 = (y0 + 1u < ih) ? (y0 + 1u) : y0;
        uint32_t wy = (uint32_t)((fy >> 8) & 0xFFu);
        uint32_t iwy = 256u - wy;

        const uint8_t *row0 = rgb + (size_t)y0 * iw * 3u;
        const uint8_t *row1 = rgb + (size_t)y1 * iw * 3u;
        uint32_t *dst_row = out + (size_t)dy * ow;

        for (uint32_t dx = 0; dx < ow; dx++) {
            uint64_t fx = ((uint64_t)crop_x << 16) + (uint64_t)dx * x_step;
            uint32_t x0 = (uint32_t)(fx >> 16);
            uint32_t x1 = (x0 + 1u < iw) ? (x0 + 1u) : x0;
            uint32_t wx = (uint32_t)((fx >> 8) & 0xFFu);
            uint32_t iwx = 256u - wx;

            const uint8_t *p00 = row0 + (size_t)x0 * 3u;
            const uint8_t *p10 = row0 + (size_t)x1 * 3u;
            const uint8_t *p01 = row1 + (size_t)x0 * 3u;
            const uint8_t *p11 = row1 + (size_t)x1 * 3u;

            uint32_t w00 = iwx * iwy;
            uint32_t w10 = wx * iwy;
            uint32_t w01 = iwx * wy;
            uint32_t w11 = wx * wy;

            uint32_t r = (p00[0] * w00 + p10[0] * w10 + p01[0] * w01 + p11[0] * w11) >> 16;
            uint32_t g = (p00[1] * w00 + p10[1] * w10 + p01[1] * w01 + p11[1] * w11) >> 16;
            uint32_t b = (p00[2] * w00 + p10[2] * w10 + p01[2] * w01 + p11[2] * w11) >> 16;
            dst_row[dx] = (r << 16) | (g << 8) | b;
        }
    }
}

static const char *apply_image_wallpaper(const char *path, int persist) {
    struct vfs_stat st;
    if (sys_stat(path, &st) != 0 || st.type != VFS_TYPE_FILE) {
        return "File not found";
    }
    if (st.size == 0) {
        return "Empty file";
    }
    if (st.size > MAX_WALL_FILE_SIZE) {
        return "File too large (>64 MiB)";
    }

    int fd = (int)sys_open(path, VFS_O_RDONLY);
    if (fd < 0) {
        return "Cannot open file";
    }

    struct vfs_reader *rd = (struct vfs_reader *)malloc(sizeof(struct vfs_reader));
    if (rd == NULL) {
        (void)sys_close(fd);
        return "Out of memory";
    }
    rd->fd = fd;
    rd->pos = 0;
    rd->len = 0;
    rd->eof = 0;

    int iw = 0, ih = 0, icomp = 0;
    if (!stbi_info_from_callbacks(&g_io_cbs, rd, &iw, &ih, &icomp)) {
        free(rd);
        (void)sys_close(fd);
        return "Unsupported or corrupt image";
    }

    if (iw <= 0 || ih <= 0 || iw > MAX_WALL_DIM || ih > MAX_WALL_DIM ||
        (uint64_t)iw * (uint64_t)ih > MAX_WALL_PIXELS) {
        free(rd);
        (void)sys_close(fd);
        return "Image too large (max 8192px / 32MP)";
    }

    if (sys_seek(fd, 0, VFS_SEEK_SET) < 0) {
        free(rd);
        (void)sys_close(fd);
        return "Seek failed";
    }
    rd->pos = 0;
    rd->len = 0;
    rd->eof = 0;

    unsigned char *rgb = stbi_load_from_callbacks(&g_io_cbs, rd, &iw, &ih, &icomp, 3);
    free(rd);
    (void)sys_close(fd);
    if (rgb == NULL) {
        return "Failed to decode image";
    }

    size_t out_bytes = (size_t)g_fb_w * (size_t)g_fb_h * 4u;
    uint32_t *out = (uint32_t *)malloc(out_bytes);
    if (out == NULL) {
        stbi_image_free(rgb);
        return "Out of memory";
    }

    cover_scale_rgb_to_xrgb(rgb, (uint32_t)iw, (uint32_t)ih, out, g_fb_w, g_fb_h);
    stbi_image_free(rgb);

    const char *ret_err = NULL;
    if (persist) {
        if (save_image_config_and_cache(g_cur_color, path, out, g_fb_w, g_fb_h) != 0) {
            ret_err = "Applied (cache save failed)";
        }
    }

    struct wallpaper_req req;
    memset(&req, 0, sizeof(req));
    req.mode = WALL_MODE_IMAGE;
    req.color = g_cur_color;
    req.width = g_fb_w;
    req.height = g_fb_h;
    req.pixels = (uint64_t)(uintptr_t)out;

    if (win_set_wallpaper(&req) != 0) {
        free(out);
        return "Failed to update wallpaper";
    }
    free(out);

    strncpy(g_cur_mode, "image", sizeof(g_cur_mode));
    strncpy(g_saved_path, path, sizeof(g_saved_path) - 1);
    g_saved_path[sizeof(g_saved_path) - 1] = '\0';
    return ret_err;
}

static int cmp_entry(const void *a, const void *b) {
    const struct file_entry *ea = (const struct file_entry *)a;
    const struct file_entry *eb = (const struct file_entry *)b;
    int da = (ea->type == VFS_TYPE_DIR) ? 0 : 1;
    int db = (eb->type == VFS_TYPE_DIR) ? 0 : 1;
    if (da != db) return da - db;
    return strcmp(ea->name, eb->name);
}

static void load_dir(const char *path) {
    strncpy(g_dir, path, sizeof(g_dir) - 1);
    g_dir[sizeof(g_dir) - 1] = '\0';
    g_entry_count = 0;
    g_sel_entry = -1;
    g_scroll = 0;

    int fd = (int)sys_open(path, VFS_O_RDONLY);
    if (fd < 0) return;

    struct vfs_dirent ent;
    while (g_entry_count < MAX_ENTRIES) {
        int64_t rc = sys_readdir(fd, &ent);
        if (rc <= 0) break;
        if (strcmp(ent.name, ".") == 0 || strcmp(ent.name, "..") == 0) continue;
        struct file_entry *fe = &g_entries[g_entry_count++];
        strncpy(fe->name, ent.name, sizeof(fe->name) - 1);
        fe->name[sizeof(fe->name) - 1] = '\0';
        fe->type = ent.type;
        fe->size = ent.size;
    }
    (void)sys_close(fd);

    if (g_entry_count > 1) {
        qsort(g_entries, (size_t)g_entry_count, sizeof(g_entries[0]), cmp_entry);
    }
    if (g_entry_count > 0) g_sel_entry = 0;
}

static void build_child_path(char *dst, size_t dst_sz, const char *dir, const char *name) {
    size_t dlen = strlen(dir);
    if (dlen > 0 && dir[dlen - 1] == '/') {
        snprintf(dst, dst_sz, "%s%s", dir, name);
    } else {
        snprintf(dst, dst_sz, "%s/%s", dir, name);
    }
}

static void go_parent_dir(void) {
    if (strcmp(g_dir, DISK_ROOT) == 0 || strlen(g_dir) <= strlen(DISK_ROOT)) return;
    char parent[VFS_PATH_MAX];
    strncpy(parent, g_dir, sizeof(parent) - 1);
    parent[sizeof(parent) - 1] = '\0';
    char *slash = strrchr(parent, '/');
    if (slash == NULL || slash <= parent + 4) {
        strncpy(parent, DISK_ROOT, sizeof(parent));
    } else {
        *slash = '\0';
    }
    load_dir(parent);
}

static void ensure_visible(void) {
    if (g_sel_entry < 0) return;
    if (g_sel_entry < g_scroll) g_scroll = g_sel_entry;
    if (g_sel_entry >= g_scroll + LIST_ROWS) {
        g_scroll = g_sel_entry - LIST_ROWS + 1;
    }
}

static void render_theme_tab(void) {
    static const char *const preset_names[4] = { "Dark", "Light", "Luna (XP)", "Custom" };
    static const uint32_t preset_dots[4] = { 0x000078D7u, 0x00E2E8F0u, 0x003D9A3Eu, 0x007C3AEDu };

    /* 4 preset buttons */
    for (int i = 0; i < 4; i++) {
        int32_t px = PRESET_X0 + i * (PRESET_W + PRESET_GAP);
        int sel = ((int)g_draft.id == i);
        uint32_t bg = sel ? COL_BTN : COL_BTN_ALT;
        uint32_t fg = theme_contrast_text(bg);
        gfx_fill_rect(&g_win, px, PRESET_Y, PRESET_W, PRESET_H, bg);
        gfx_draw_border(&g_win, px, PRESET_Y, PRESET_W, PRESET_H, sel ? COL_ACCENT_HI : COL_PANEL_BDR);
        uint32_t sw = (i == 3) ? g_draft.title_active : preset_dots[i];
        gfx_fill_rect(&g_win, px + 10, PRESET_Y + 11, 16, 16, sw);
        gfx_draw_border(&g_win, px + 10, PRESET_Y + 11, 16, 16, 0x00000000u);
        gfx_draw_text(&g_win, px + 34, PRESET_Y + 11, preset_names[i], fg, bg);
    }

    /* Live miniature desktop preview */
    uint32_t pv_wall = (g_draft.id == THEME_ID_DARK) ? g_cur_color : g_draft.desktop_default;
    gfx_fill_rect(&g_win, PREV_X, PREV_Y, PREV_W, PREV_H, pv_wall);
    gfx_draw_border(&g_win, PREV_X, PREV_Y, PREV_W, PREV_H, COL_PANEL_BDR);

    /* Mini inactive window */
    gfx_fill_rect(&g_win, PREV_X + 18, PREV_Y + 14, 130, 62, g_draft.win_bg);
    gfx_draw_border(&g_win, PREV_X + 18, PREV_Y + 14, 130, 62, g_draft.border_inactive);
    gfx_fill_rect(&g_win, PREV_X + 19, PREV_Y + 15, 128, 16, g_draft.title_inactive);
    gfx_draw_text(&g_win, PREV_X + 24, PREV_Y + 15, "Notes", g_draft.title_inact_fg, g_draft.title_inactive);

    /* Mini active window */
    int32_t wx = PREV_X + 54, wy = PREV_Y + 34, ww = 162, wh = 68;
    gfx_fill_rect(&g_win, wx, wy, ww, wh, g_draft.win_bg);
    gfx_draw_border(&g_win, wx, wy, ww, wh, g_draft.border_active);
    gfx_fill_rect(&g_win, wx + 1, wy + 1, ww - 2, 18, g_draft.title_active);
    if (g_draft.flags & THEME_FLAG_LUNA_BEVEL) {
        gfx_fill_rect(&g_win, wx + 1, wy + 1, ww - 2, 2, 0x003B8CFFu);
    }
    gfx_draw_text(&g_win, wx + 6, wy + 2, "Preview", g_draft.title_text, g_draft.title_active);
    gfx_fill_rect(&g_win, wx + ww - 18, wy + 1, 17, 18, g_draft.close_bg);
    gfx_draw_text(&g_win, wx + ww - 13, wy + 2, "X", theme_contrast_text(g_draft.close_bg), g_draft.close_bg);
    gfx_draw_text(&g_win, wx + 8, wy + 26, "Sample text", g_draft.text_primary, g_draft.win_bg);
    gfx_fill_rect(&g_win, wx + 8, wy + 46, 54, 14, g_draft.accent);

    /* Mini watermark */
    gfx_draw_text(&g_win, PREV_X + PREV_W - 58, PREV_Y + PREV_H - 38, "BrunOS",
                  g_draft.watermark_text, pv_wall);

    /* Mini taskbar */
    int32_t ty = PREV_Y + PREV_H - 22;
    gfx_fill_rect(&g_win, PREV_X + 1, ty, PREV_W - 2, 21, g_draft.taskbar_bg);
    gfx_fill_rect(&g_win, PREV_X + 1, ty, PREV_W - 2, 1, g_draft.taskbar_line);
    gfx_fill_rect(&g_win, PREV_X + 1, ty + 1, 52, 20, g_draft.start_bg);
    gfx_draw_text(&g_win, PREV_X + 7, ty + 3, "Start", g_draft.start_text, g_draft.start_bg);
    gfx_fill_rect(&g_win, PREV_X + 58, ty + 4, 62, 14, g_draft.tab_active);

    /* Right side: 10 editable color role buttons */
    for (int i = 0; i < ROLE_COUNT; i++) {
        int col = i & 1;
        int row = i >> 1;
        int32_t rx = ROLE_X0 + col * (ROLE_W + ROLE_COL_GAP);
        int32_t ry = ROLE_Y0 + row * (ROLE_H + ROLE_ROW_GAP);
        int sel = (i == g_sel_role);
        uint32_t bg = sel ? COL_BTN : COL_PANEL;
        uint32_t fg = theme_contrast_text(bg);
        gfx_fill_rect(&g_win, rx, ry, ROLE_W, ROLE_H, bg);
        gfx_draw_border(&g_win, rx, ry, ROLE_W, ROLE_H, sel ? COL_ACCENT_HI : COL_PANEL_BDR);
        uint32_t rc = *role_ptr(&g_draft, i);
        gfx_fill_rect(&g_win, rx + 5, ry + 5, 14, 14, rc);
        gfx_draw_border(&g_win, rx + 5, ry + 5, 14, 14, 0x00000000u);
        gfx_draw_text(&g_win, rx + 24, ry + 4, g_role_labels[i], fg, bg);
    }

    /* RGB sliders for selected role */
    uint32_t cur = *role_ptr(&g_draft, g_sel_role);
    uint8_t comps[3] = {
        (uint8_t)((cur >> 16) & 0xFFu),
        (uint8_t)((cur >> 8) & 0xFFu),
        (uint8_t)(cur & 0xFFu)
    };
    static const char *const ch_lbl[3] = { "R", "G", "B" };
    static const uint32_t ch_col[3] = { 0x00EF4444u, 0x0022C55Eu, 0x003B82F6u };

    gfx_fill_rect(&g_win, 20, 286, 248, 76, COL_PANEL);
    gfx_draw_border(&g_win, 20, 286, 248, 76, COL_PANEL_BDR);
    gfx_fill_rect(&g_win, 32, 300, 48, 48, cur);
    gfx_draw_border(&g_win, 32, 300, 48, 48, COL_PANEL_BDR);
    char hex_buf[32];
    snprintf(hex_buf, sizeof(hex_buf), "%s", g_role_labels[g_sel_role]);
    gfx_draw_text(&g_win, 92, 300, hex_buf, COL_TEXT, COL_PANEL);
    snprintf(hex_buf, sizeof(hex_buf), "#%06X", (unsigned)(cur & 0xFFFFFFu));
    gfx_draw_text(&g_win, 92, 322, hex_buf, COL_MUTED, COL_PANEL);
    gfx_draw_text(&g_win, 166, 322,
                  (g_draft.id == THEME_ID_CUSTOM) ? "(Custom)" : "(edits->Custom)",
                  COL_MUTED, COL_PANEL);

    for (int c = 0; c < 3; c++) {
        int32_t sy = SLIDER_Y0 + c * SLIDER_GAP;
        gfx_draw_text(&g_win, 282, sy, ch_lbl[c], COL_TEXT, COL_BG);
        gfx_fill_rect(&g_win, 296, sy, 16, 16, COL_BTN_ALT);
        gfx_draw_text(&g_win, 300, sy, "-", theme_contrast_text(COL_BTN_ALT), COL_BTN_ALT);

        gfx_fill_rect(&g_win, SLIDER_X, sy, SLIDER_W, SLIDER_H, COL_PANEL);
        gfx_draw_border(&g_win, SLIDER_X, sy, SLIDER_W, SLIDER_H, COL_PANEL_BDR);
        int32_t fill_w = ((int32_t)comps[c] * (SLIDER_W - 2)) / 255;
        if (fill_w > 0) {
            gfx_fill_rect(&g_win, SLIDER_X + 1, sy + 1, fill_w, SLIDER_H - 2, ch_col[c]);
        }

        gfx_fill_rect(&g_win, SLIDER_X + SLIDER_W + 4, sy, 16, 16, COL_BTN_ALT);
        gfx_draw_text(&g_win, SLIDER_X + SLIDER_W + 8, sy, "+",
                      theme_contrast_text(COL_BTN_ALT), COL_BTN_ALT);

        char vbuf[8];
        snprintf(vbuf, sizeof(vbuf), "%3u", (unsigned)comps[c]);
        gfx_draw_text(&g_win, SLIDER_X + SLIDER_W + 26, sy, vbuf, COL_TEXT, COL_BG);
    }

    /* Apply & Save / Reset */
    gfx_fill_rect(&g_win, APPLY_TH_X, APPLY_TH_Y, APPLY_TH_W, APPLY_TH_H, COL_BTN);
    gfx_draw_text(&g_win, APPLY_TH_X + 40, APPLY_TH_Y + 9, "Apply & Save",
                  theme_contrast_text(COL_BTN), COL_BTN);

    gfx_fill_rect(&g_win, RESET_TH_X, RESET_TH_Y, RESET_TH_W, RESET_TH_H, COL_BTN_ALT);
    gfx_draw_border(&g_win, RESET_TH_X, RESET_TH_Y, RESET_TH_W, RESET_TH_H, COL_PANEL_BDR);
    gfx_draw_text(&g_win, RESET_TH_X + 25, RESET_TH_Y + 9, "Reset",
                  theme_contrast_text(COL_BTN_ALT), COL_BTN_ALT);
}

static void render_wallpaper_tab(void) {
    gfx_draw_text(&g_win, 20, 88, "Solid Color", COL_TEXT, COL_BG);
    for (int i = 0; i < SW_COUNT; i++) {
        int col = i % SW_COLS;
        int row = i / SW_COLS;
        int32_t sx = SW_X0 + col * (SW_W + SW_GAP);
        int32_t sy = SW_Y0 + row * (SW_H + SW_GAP);
        gfx_fill_rect(&g_win, sx, sy, SW_W, SW_H, g_swatches[i].color);
        if (i == g_sel_swatch) {
            gfx_draw_border(&g_win, sx - 2, sy - 2, SW_W + 4, SW_H + 4, COL_ACCENT_HI);
            gfx_draw_border(&g_win, sx - 1, sy - 1, SW_W + 2, SW_H + 2, COL_ACCENT_HI);
        } else {
            gfx_draw_border(&g_win, sx, sy, SW_W, SW_H, COL_PANEL_BDR);
        }
    }

    char col_info[48];
    uint32_t sc = g_swatches[g_sel_swatch].color;
    gfx_fill_rect(&g_win, 20, 316, 28, 28, sc);
    gfx_draw_border(&g_win, 20, 316, 28, 28, COL_PANEL_BDR);
    gfx_draw_text(&g_win, 58, 313, g_swatches[g_sel_swatch].name, COL_TEXT, COL_BG);
    snprintf(col_info, sizeof(col_info), "#%06X", (unsigned)(sc & 0x00FFFFFFu));
    gfx_draw_text(&g_win, 58, 331, col_info, COL_MUTED, COL_BG);

    gfx_fill_rect(&g_win, SOLID_BTN_X, SOLID_BTN_Y, SOLID_BTN_W, SOLID_BTN_H, COL_BTN);
    gfx_draw_text(&g_win, SOLID_BTN_X + 41, SOLID_BTN_Y + 10,
                  "Apply Solid Color", theme_contrast_text(COL_BTN), COL_BTN);

    gfx_fill_rect(&g_win, 250, 88, 1, 322, COL_PANEL_BDR);

    gfx_draw_text(&g_win, 264, 88, "Image (PNG, JPEG, BMP)", COL_TEXT, COL_BG);

    gfx_fill_rect(&g_win, PATH_X, PATH_Y, PATH_W, PATH_H, COL_PANEL);
    gfx_draw_border(&g_win, PATH_X, PATH_Y, PATH_W, PATH_H, COL_PANEL_BDR);
    draw_clipped_text(PATH_X + 6, PATH_Y + 5, g_disk_ok ? g_dir : "(no disk)",
                      30, COL_TEXT, COL_PANEL);

    gfx_fill_rect(&g_win, UP_BTN_X, UP_BTN_Y, UP_BTN_W, UP_BTN_H, COL_BTN_ALT);
    gfx_draw_border(&g_win, UP_BTN_X, UP_BTN_Y, UP_BTN_W, UP_BTN_H, COL_PANEL_BDR);
    gfx_draw_text(&g_win, UP_BTN_X + 20, UP_BTN_Y + 5, "Up",
                  theme_contrast_text(COL_BTN_ALT), COL_BTN_ALT);

    gfx_fill_rect(&g_win, LIST_X, LIST_Y, LIST_W, LIST_H, COL_PANEL);
    gfx_draw_border(&g_win, LIST_X, LIST_Y, LIST_W, LIST_H, COL_PANEL_BDR);

    if (!g_disk_ok) {
        gfx_draw_text(&g_win, LIST_X + 16, LIST_Y + 90, "No /disk mounted", COL_MUTED, COL_PANEL);
    } else if (g_entry_count == 0) {
        gfx_draw_text(&g_win, LIST_X + 16, LIST_Y + 90, "(empty folder)", COL_MUTED, COL_PANEL);
    } else {
        for (int r = 0; r < LIST_ROWS; r++) {
            int idx = g_scroll + r;
            if (idx >= g_entry_count) break;
            int32_t ry = LIST_Y + 2 + r * ROW_H;
            int sel = (idx == g_sel_entry);
            uint32_t bg = sel ? COL_ROW_SEL : COL_PANEL;
            if (sel) {
                gfx_fill_rect(&g_win, LIST_X + 2, ry, LIST_W - 4, ROW_H, bg);
            }
            const struct file_entry *fe = &g_entries[idx];
            char line[80];
            uint32_t fg = sel ? theme_contrast_text(bg) : COL_TEXT;
            if (fe->type == VFS_TYPE_DIR) {
                snprintf(line, sizeof(line), "[D] %s", fe->name);
                draw_clipped_text(LIST_X + 8, ry + 3, line, 37, sel ? fg : COL_DIR, bg);
            } else {
                draw_clipped_text(LIST_X + 8, ry + 3, fe->name, 37, fg, bg);
            }
        }
    }

    uint32_t img_btn_bg = g_disk_ok ? COL_BTN : COL_BTN_ALT;
    gfx_fill_rect(&g_win, IMG_BTN_X, IMG_BTN_Y, IMG_BTN_W, IMG_BTN_H, img_btn_bg);
    gfx_draw_text(&g_win, IMG_BTN_X + 114, IMG_BTN_Y + 10, "Apply Image",
                  theme_contrast_text(img_btn_bg), img_btn_bg);
}

static void render(void) {
    gfx_fill_rect(&g_win, 0, 0, WIN_W, WIN_H, COL_BG);

    /* Header */
    gfx_fill_rect(&g_win, 0, 0, WIN_W, 42, COL_ACCENT);
    gfx_fill_rect(&g_win, 0, 40, WIN_W, 2, COL_ACCENT_HI);
    gfx_draw_text(&g_win, 20, 12, "Theme Settings", g_theme.title_text, COL_ACCENT);

    char res_buf[40];
    snprintf(res_buf, sizeof(res_buf), "%s | %ux%u", theme_name(g_theme.id), g_fb_w, g_fb_h);
    int32_t rx = WIN_W - 20 - (int32_t)strlen(res_buf) * FONT_WIDTH;
    gfx_draw_text(&g_win, rx, 12, res_buf,
                  theme_blend(COL_ACCENT, g_theme.title_text, 85u), COL_ACCENT);

    /* Tabs */
    uint32_t t0_bg = (g_tab == 0) ? COL_PANEL : COL_BTN_ALT;
    uint32_t t1_bg = (g_tab == 1) ? COL_PANEL : COL_BTN_ALT;
    gfx_fill_rect(&g_win, TAB_THEME_X, TAB_Y, TAB_W, TAB_H, t0_bg);
    gfx_draw_border(&g_win, TAB_THEME_X, TAB_Y, TAB_W, TAB_H,
                    (g_tab == 0) ? COL_ACCENT_HI : COL_PANEL_BDR);
    gfx_draw_text(&g_win, TAB_THEME_X + 39, TAB_Y + 6, "Theme",
                  theme_contrast_text(t0_bg), t0_bg);

    gfx_fill_rect(&g_win, TAB_WALL_X, TAB_Y, TAB_W, TAB_H, t1_bg);
    gfx_draw_border(&g_win, TAB_WALL_X, TAB_Y, TAB_W, TAB_H,
                    (g_tab == 1) ? COL_ACCENT_HI : COL_PANEL_BDR);
    gfx_draw_text(&g_win, TAB_WALL_X + 23, TAB_Y + 6, "Wallpaper",
                  theme_contrast_text(t1_bg), t1_bg);

    gfx_fill_rect(&g_win, 0, TAB_Y + TAB_H, WIN_W, 1, COL_PANEL_BDR);

    if (g_tab == 0) render_theme_tab();
    else render_wallpaper_tab();

    /* Status bar */
    gfx_fill_rect(&g_win, 0, STATUS_Y, WIN_W, STATUS_H, COL_STATUS_BG);
    gfx_fill_rect(&g_win, 0, STATUS_Y, WIN_W, 1, COL_PANEL_BDR);
    draw_clipped_text(16, STATUS_Y + 11, g_status, 70, g_status_col, COL_STATUS_BG);

    (void)win_present(g_win.id, NULL);
}

static void activate_selected_entry(void) {
    if (!g_disk_ok || g_sel_entry < 0 || g_sel_entry >= g_entry_count) {
        set_status("Select an image file first", COL_ERR);
        return;
    }
    const struct file_entry *fe = &g_entries[g_sel_entry];
    char full[VFS_PATH_MAX];
    build_child_path(full, sizeof(full), g_dir, fe->name);

    if (fe->type == VFS_TYPE_DIR) {
        load_dir(full);
        set_status(g_dir, COL_MUTED);
        return;
    }

    set_status("Decoding & scaling...", COL_TEXT);
    render();

    const char *err = apply_image_wallpaper(full, 1);
    if (err != NULL) {
        set_status(err, COL_ERR);
    } else {
        char ok_msg[96];
        snprintf(ok_msg, sizeof(ok_msg), "Applied: %s", fe->name);
        set_status(ok_msg, COL_OK);
    }
}

static void do_apply_solid(void) {
    uint32_t col = g_swatches[g_sel_swatch].color;
    if (apply_solid_wallpaper(col, 1) == 0) {
        char ok_msg[64];
        snprintf(ok_msg, sizeof(ok_msg), "Applied solid color #%06X",
                 (unsigned)(col & 0x00FFFFFFu));
        set_status(ok_msg, COL_OK);
    } else {
        set_status("Failed to apply solid color", COL_ERR);
    }
}

static void do_apply_theme(void) {
    if (theme_set(&g_draft) != 0) {
        set_status("Failed to apply theme", COL_ERR);
        return;
    }
    (void)theme_get(&g_theme);
    g_draft = g_theme;
    if (g_draft.id == THEME_ID_CUSTOM) {
        g_custom_save = g_draft;
    }
    if (!disk_available()) {
        char msg[80];
        snprintf(msg, sizeof(msg), "Applied %s (RAM only - no /disk)", theme_name(g_theme.id));
        set_status(msg, COL_DIR);
        return;
    }
    if (save_theme_config(&g_theme) == 0) {
        char msg[80];
        snprintf(msg, sizeof(msg), "Saved theme: %s (/disk/System/theme.cfg)",
                 theme_name(g_theme.id));
        set_status(msg, COL_OK);
    } else {
        set_status("Applied theme (save failed)", COL_ERR);
    }
}

static void set_slider_component(int comp, uint32_t val) {
    if (val > 255u) val = 255u;
    if (g_draft.id != THEME_ID_CUSTOM) {
        g_draft.id = THEME_ID_CUSTOM;
        g_draft.flags = 0u;
    }
    uint32_t *p = role_ptr(&g_draft, g_sel_role);
    uint32_t c = *p & 0x00FFFFFFu;
    if (comp == 0) c = (c & 0x0000FFFFu) | (val << 16);
    else if (comp == 1) c = (c & 0x00FF00FFu) | (val << 8);
    else c = (c & 0x00FFFF00u) | val;
    *p = c;
    g_custom_save = g_draft;
}

int main(int argc, char **argv) {
    if (query_fb_dims() != 0) {
        return 1;
    }
    load_config();

    if (argc >= 2 && strcmp(argv[1], "--apply") == 0) {
        if (strcmp(g_cur_mode, "image") == 0 && g_saved_path[0] != '\0') {
            const char *err = apply_image_wallpaper(g_saved_path, 1);
            if (err != NULL) {
                (void)apply_solid_wallpaper(g_cur_color, 0);
            }
        } else {
            (void)apply_solid_wallpaper(g_cur_color, 0);
        }
        return 0;
    }

    (void)theme_get(&g_theme);
    g_draft = g_theme;
    theme_fill_preset(THEME_ID_CUSTOM, &g_custom_save);
    if (g_theme.id == THEME_ID_CUSTOM) {
        g_custom_save = g_theme;
    }

    g_disk_ok = disk_available();
    if (g_disk_ok) {
        struct vfs_stat st;
        if (sys_stat(PIC_DIR, &st) == 0 && st.type == VFS_TYPE_DIR) {
            load_dir(PIC_DIR);
        } else {
            load_dir(DISK_ROOT);
        }
    }

    set_status("Select a theme preset or switch to Wallpaper tab", COL_MUTED);

    int32_t wx = ((int32_t)g_fb_w - WIN_W) / 2;
    int32_t wy = ((int32_t)g_fb_h - TASKBAR_H - WIN_H) / 2;
    if (wx < 0) wx = 0;
    if (wy < 0) wy = 0;

    int64_t wc = win_create_flags(wx, wy, WIN_W, WIN_H, WIN_FLAG_SINGLE_INSTANCE,
                                  "Theme Settings", &g_win);
    if (wc == -BRUNOS_EEXIST) {
        return 0;
    }
    if (wc != 0) {
        return 1;
    }

    render();

    int running = 1;
    struct win_event ev;
    while (running) {
        int64_t rc = win_wait_event(g_win.id, &ev, 80);
        if (rc < 0) break;

        int dirty = 0;
        if (rc == 0) {
            struct brunos_theme nt;
            if (theme_get(&nt) == 0 && nt.generation != g_theme.generation) {
                g_theme = nt;
                dirty = 1;
            }
            if (dirty) render();
            continue;
        }

        if (ev.type == WIN_EV_CLOSE) {
            running = 0;
        } else if (ev.type == WIN_EV_KEY_DOWN) {
            if (ev.keycode == KEY_ESC) {
                running = 0;
            } else if (ev.keycode == KEY_TAB) {
                g_tab = 1 - g_tab;
                dirty = 1;
            } else if (g_tab == 1 && ev.keycode == KEY_UP && g_disk_ok && g_entry_count > 0) {
                if (g_sel_entry > 0) g_sel_entry--;
                ensure_visible();
                dirty = 1;
            } else if (g_tab == 1 && ev.keycode == KEY_DOWN && g_disk_ok && g_entry_count > 0) {
                if (g_sel_entry + 1 < g_entry_count) g_sel_entry++;
                ensure_visible();
                dirty = 1;
            } else if (g_tab == 1 && ev.keycode == KEY_ENTER && g_disk_ok && g_sel_entry >= 0) {
                activate_selected_entry();
                dirty = 1;
            } else if (g_tab == 0 && ev.keycode == KEY_ENTER) {
                do_apply_theme();
                dirty = 1;
            }
        } else if (ev.type == WIN_EV_MOUSE_UP && (ev.changed & MOUSE_BTN_LEFT)) {
            g_drag_slider = -1;
        } else if (ev.type == WIN_EV_MOUSE_MOVE && g_drag_slider >= 0 && g_tab == 0) {
            int32_t rel = ev.mouse_x - SLIDER_X;
            if (rel < 0) rel = 0;
            if (rel > SLIDER_W) rel = SLIDER_W;
            set_slider_component(g_drag_slider, (uint32_t)((rel * 255) / SLIDER_W));
            dirty = 1;
        } else if (ev.type == WIN_EV_MOUSE_DOWN && (ev.changed & MOUSE_BTN_LEFT)) {
            int32_t mx = ev.mouse_x;
            int32_t my = ev.mouse_y;

            if (pt_in(mx, my, TAB_THEME_X, TAB_Y, TAB_W, TAB_H)) {
                g_tab = 0;
                dirty = 1;
            } else if (pt_in(mx, my, TAB_WALL_X, TAB_Y, TAB_W, TAB_H)) {
                g_tab = 1;
                dirty = 1;
            } else if (g_tab == 0) {
                /* Preset buttons */
                for (int i = 0; i < 4; i++) {
                    int32_t px = PRESET_X0 + i * (PRESET_W + PRESET_GAP);
                    if (pt_in(mx, my, px, PRESET_Y, PRESET_W, PRESET_H)) {
                        if (i == (int)THEME_ID_CUSTOM) {
                            g_draft = g_custom_save;
                            g_draft.id = THEME_ID_CUSTOM;
                        } else {
                            theme_fill_preset((uint32_t)i, &g_draft);
                        }
                        dirty = 1;
                        break;
                    }
                }
                /* Role buttons */
                for (int i = 0; i < ROLE_COUNT; i++) {
                    int col = i & 1;
                    int row = i >> 1;
                    int32_t rx = ROLE_X0 + col * (ROLE_W + ROLE_COL_GAP);
                    int32_t ry = ROLE_Y0 + row * (ROLE_H + ROLE_ROW_GAP);
                    if (pt_in(mx, my, rx, ry, ROLE_W, ROLE_H)) {
                        g_sel_role = i;
                        dirty = 1;
                        break;
                    }
                }
                /* RGB sliders & -/+ */
                for (int c = 0; c < 3; c++) {
                    int32_t sy = SLIDER_Y0 + c * SLIDER_GAP;
                    uint32_t cur = *role_ptr(&g_draft, g_sel_role);
                    int32_t val = (int32_t)((c == 0) ? ((cur >> 16) & 0xFFu)
                                          : (c == 1) ? ((cur >> 8) & 0xFFu)
                                          : (cur & 0xFFu));
                    if (pt_in(mx, my, 296, sy, 16, 16)) {
                        val -= 8; if (val < 0) val = 0;
                        set_slider_component(c, (uint32_t)val);
                        dirty = 1;
                    } else if (pt_in(mx, my, SLIDER_X + SLIDER_W + 4, sy, 16, 16)) {
                        val += 8; if (val > 255) val = 255;
                        set_slider_component(c, (uint32_t)val);
                        dirty = 1;
                    } else if (pt_in(mx, my, SLIDER_X, sy, SLIDER_W, SLIDER_H)) {
                        g_drag_slider = c;
                        int32_t rel = mx - SLIDER_X;
                        set_slider_component(c, (uint32_t)((rel * 255) / SLIDER_W));
                        dirty = 1;
                    }
                }
                if (pt_in(mx, my, APPLY_TH_X, APPLY_TH_Y, APPLY_TH_W, APPLY_TH_H)) {
                    do_apply_theme();
                    dirty = 1;
                } else if (pt_in(mx, my, RESET_TH_X, RESET_TH_Y, RESET_TH_W, RESET_TH_H)) {
                    theme_fill_preset(g_draft.id, &g_draft);
                    if (g_draft.id == THEME_ID_CUSTOM) g_custom_save = g_draft;
                    set_status("Reset to preset defaults", COL_MUTED);
                    dirty = 1;
                }
            } else {
                /* Wallpaper tab */
                for (int i = 0; i < SW_COUNT; i++) {
                    int col = i % SW_COLS;
                    int row = i / SW_COLS;
                    int32_t sx = SW_X0 + col * (SW_W + SW_GAP);
                    int32_t sy = SW_Y0 + row * (SW_H + SW_GAP);
                    if (pt_in(mx, my, sx, sy, SW_W, SW_H)) {
                        g_sel_swatch = i;
                        dirty = 1;
                        break;
                    }
                }
                if (pt_in(mx, my, SOLID_BTN_X, SOLID_BTN_Y, SOLID_BTN_W, SOLID_BTN_H)) {
                    do_apply_solid();
                    dirty = 1;
                } else if (g_disk_ok && pt_in(mx, my, UP_BTN_X, UP_BTN_Y, UP_BTN_W, UP_BTN_H)) {
                    go_parent_dir();
                    set_status(g_dir, COL_MUTED);
                    dirty = 1;
                } else if (g_disk_ok && pt_in(mx, my, LIST_X, LIST_Y + 2, LIST_W, LIST_H - 4)) {
                    int r = (my - (LIST_Y + 2)) / ROW_H;
                    int idx = g_scroll + r;
                    if (r >= 0 && r < LIST_ROWS && idx < g_entry_count) {
                        uint64_t now = sys_uptime_ms();
                        int dbl = (g_last_click_idx == idx && (now - g_last_click_ms) < 500ULL);
                        g_last_click_idx = idx;
                        g_last_click_ms = now;
                        g_sel_entry = idx;
                        if (g_entries[idx].type == VFS_TYPE_DIR || dbl) {
                            activate_selected_entry();
                            g_last_click_idx = -1;
                        }
                        dirty = 1;
                    }
                } else if (g_disk_ok && pt_in(mx, my, IMG_BTN_X, IMG_BTN_Y, IMG_BTN_W, IMG_BTN_H)) {
                    activate_selected_entry();
                    dirty = 1;
                }
            }
        }

        if (dirty) {
            render();
        }
    }

    (void)win_destroy(g_win.id);
    return 0;
}

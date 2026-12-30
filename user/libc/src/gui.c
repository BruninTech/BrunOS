#include "brunos/gui.h"

#include "brunos/syscall.h"
#include "string.h"

int64_t win_create_flags(int32_t x, int32_t y, uint32_t w, uint32_t h,
                         uint32_t flags, const char *title, struct win_info *out) {
    struct win_create_req req;
    memset(&req, 0, sizeof(req));
    req.x = x;
    req.y = y;
    req.width = w;
    req.height = h;
    req.flags = flags;
    if (title != NULL) {
        strncpy(req.title, title, GUI_TITLE_MAX - 1);
    }
    return sys_win_create(&req, out);
}

int64_t win_create(int32_t x, int32_t y, uint32_t w, uint32_t h,
                   const char *title, struct win_info *out) {
    return win_create_flags(x, y, w, h, WIN_FLAG_NONE, title, out);
}

int64_t win_destroy(uint32_t win_id) {
    return sys_win_destroy(win_id);
}

int64_t win_present(uint32_t win_id, const struct win_rect *damage) {
    return sys_win_present(win_id, damage);
}

int64_t win_poll_event(uint32_t win_id, struct win_event *out) {
    return sys_win_event(win_id, out, 0);
}

int64_t win_wait_event(uint32_t win_id, struct win_event *out, uint32_t wait_ms) {
    return sys_win_event(win_id, out, wait_ms);
}

int64_t win_set_wallpaper(const struct wallpaper_req *req) {
    return sys_wallpaper(req);
}

void gfx_fill_rect(const struct win_info *win, int32_t x, int32_t y,
                   int32_t w, int32_t h, uint32_t color) {
    if (win == NULL || win->buffer == 0 || w <= 0 || h <= 0) {
        return;
    }
    int32_t x0 = (x < 0) ? 0 : x;
    int32_t y0 = (y < 0) ? 0 : y;
    int32_t x1 = (x + w > (int32_t)win->width) ? (int32_t)win->width : (x + w);
    int32_t y1 = (y + h > (int32_t)win->height) ? (int32_t)win->height : (y + h);
    uint32_t *fb = (uint32_t *)(uintptr_t)win->buffer;
    uint32_t stride = win->width;
    for (int32_t r = y0; r < y1; r++) {
        uint32_t *row = fb + (int64_t)r * stride;
        for (int32_t c = x0; c < x1; c++) {
            row[c] = color;
        }
    }
}

void gfx_draw_border(const struct win_info *win, int32_t x, int32_t y,
                     int32_t w, int32_t h, uint32_t color) {
    gfx_fill_rect(win, x, y, w, 1, color);
    gfx_fill_rect(win, x, y + h - 1, w, 1, color);
    gfx_fill_rect(win, x, y, 1, h, color);
    gfx_fill_rect(win, x + w - 1, y, 1, h, color);
}

void gfx_draw_char(const struct win_info *win, int32_t x, int32_t y,
                   char c, uint32_t fg, uint32_t bg) {
    if (win == NULL || win->buffer == 0) {
        return;
    }
    const uint8_t *glyph = font8x16_glyph(c);
    uint32_t *fb = (uint32_t *)(uintptr_t)win->buffer;
    uint32_t stride = win->width;
    for (int32_t row = 0; row < FONT_HEIGHT; row++) {
        int32_t py = y + row;
        if (py < 0 || py >= (int32_t)win->height) continue;
        uint8_t bits = glyph[row];
        uint32_t *line = fb + (int64_t)py * stride;
        for (int32_t col = 0; col < FONT_WIDTH; col++) {
            int32_t px = x + col;
            if (px < 0 || px >= (int32_t)win->width) continue;
            line[px] = (bits & (0x80u >> col)) ? fg : bg;
        }
    }
}

void gfx_draw_text(const struct win_info *win, int32_t x, int32_t y,
                   const char *s, uint32_t fg, uint32_t bg) {
    int32_t cx = x;
    while (*s != '\0') {
        gfx_draw_char(win, cx, y, *s++, fg, bg);
        cx += FONT_WIDTH;
    }
}

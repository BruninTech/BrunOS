#ifndef BRUNOS_USER_GUI_H
#define BRUNOS_USER_GUI_H

#include <stdint.h>
#include "brunos/input.h"

#define GUI_TITLE_MAX 48u

#define WIN_FLAG_NONE            0u
#define WIN_FLAG_SINGLE_INSTANCE (1u << 0)

#define WIN_EV_NONE       0u
#define WIN_EV_KEY_DOWN   1u
#define WIN_EV_KEY_UP     2u
#define WIN_EV_MOUSE_MOVE 3u
#define WIN_EV_MOUSE_DOWN 4u
#define WIN_EV_MOUSE_UP   5u
#define WIN_EV_FOCUS_IN   6u
#define WIN_EV_FOCUS_OUT  7u
#define WIN_EV_CLOSE      8u

#define FONT_WIDTH  8
#define FONT_HEIGHT 16

struct win_create_req {
    int32_t x;
    int32_t y;
    uint32_t width;
    uint32_t height;
    uint32_t flags;
    char title[GUI_TITLE_MAX];
};

struct win_info {
    uint32_t id;
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint32_t reserved;
    uint64_t buffer;
};

struct win_rect {
    int32_t x;
    int32_t y;
    int32_t w;
    int32_t h;
};

struct win_event {
    uint32_t type;
    uint32_t keycode;
    uint8_t  scancode;
    uint8_t  extended;
    uint8_t  modifiers;
    uint8_t  ch;
    int32_t  mouse_x;
    int32_t  mouse_y;
    uint8_t  buttons;
    uint8_t  changed;
    uint16_t reserved;
};

int64_t win_create(int32_t x, int32_t y, uint32_t w, uint32_t h,
                   const char *title, struct win_info *out);
int64_t win_create_flags(int32_t x, int32_t y, uint32_t w, uint32_t h,
                         uint32_t flags, const char *title, struct win_info *out);
int64_t win_destroy(uint32_t win_id);
int64_t win_present(uint32_t win_id, const struct win_rect *damage);
int64_t win_poll_event(uint32_t win_id, struct win_event *out);
int64_t win_wait_event(uint32_t win_id, struct win_event *out, uint32_t wait_ms);

#define WALL_MODE_SOLID 0u
#define WALL_MODE_IMAGE 1u

struct wallpaper_req {
    uint32_t mode;
    uint32_t color;
    uint32_t width;
    uint32_t height;
    uint64_t pixels;
};

int64_t win_set_wallpaper(const struct wallpaper_req *req);

const uint8_t *font8x16_glyph(char c);
void gfx_fill_rect(const struct win_info *win, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color);
void gfx_draw_border(const struct win_info *win, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color);
void gfx_draw_char(const struct win_info *win, int32_t x, int32_t y, char c, uint32_t fg, uint32_t bg);
void gfx_draw_text(const struct win_info *win, int32_t x, int32_t y, const char *s, uint32_t fg, uint32_t bg);

#endif

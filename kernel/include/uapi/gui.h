#ifndef BRUNOS_UAPI_GUI_H
#define BRUNOS_UAPI_GUI_H

#include <stdint.h>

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

struct win_create_req {
    int32_t x;       /* -1 for automatic cascade */
    int32_t y;       /* -1 for automatic cascade */
    uint32_t width;  /* client area width in pixels */
    uint32_t height; /* client area height in pixels */
    uint32_t flags;
    char title[GUI_TITLE_MAX];
};

struct win_info {
    uint32_t id;
    uint32_t width;
    uint32_t height;
    uint32_t pitch;  /* bytes per row (width * 4, XRGB8888) */
    uint32_t reserved;
    uint64_t buffer; /* user virtual address of shared pixel buffer */
};

struct win_rect {
    int32_t x;
    int32_t y;
    int32_t w;
    int32_t h;
};

struct win_event {
    uint32_t type;      /* WIN_EV_* */
    uint32_t keycode;   /* enum keycode for KEY_DOWN / KEY_UP */
    uint8_t  scancode;  /* raw set-1 scancode (without 0x80) */
    uint8_t  extended;  /* 1 if 0xE0 prefixed */
    uint8_t  modifiers; /* KEY_MOD_* */
    uint8_t  ch;        /* translated ASCII / Latin-1 char on press */
    int32_t  mouse_x;   /* client-relative X */
    int32_t  mouse_y;   /* client-relative Y */
    uint8_t  buttons;   /* current MOUSE_BTN_* bitmask */
    uint8_t  changed;   /* changed MOUSE_BTN_* bitmask */
    uint16_t reserved;
};

#define WALL_MODE_SOLID 0u
#define WALL_MODE_IMAGE 1u

struct wallpaper_req {
    uint32_t mode;
    uint32_t color;
    uint32_t width;
    uint32_t height;
    uint64_t pixels; /* user virtual address of width*height XRGB8888 pixels */
};

#endif

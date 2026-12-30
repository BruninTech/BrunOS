#ifndef BRUNOS_UAPI_THEME_H
#define BRUNOS_UAPI_THEME_H

#include <stdint.h>

#define THEME_OP_GET 0u
#define THEME_OP_SET 1u

#define THEME_ID_DARK   0u
#define THEME_ID_LIGHT  1u
#define THEME_ID_LUNA   2u
#define THEME_ID_CUSTOM 3u
#define THEME_ID_COUNT  4u

#define THEME_FLAG_LUNA_BEVEL (1u << 0)

struct brunos_theme {
    uint32_t id;
    uint32_t flags;
    uint32_t generation;

    uint32_t title_active;
    uint32_t title_inactive;
    uint32_t title_text;
    uint32_t title_inact_fg;
    uint32_t border_active;
    uint32_t border_inactive;
    uint32_t close_bg;

    uint32_t taskbar_bg;
    uint32_t taskbar_line;
    uint32_t start_bg;
    uint32_t start_open;
    uint32_t start_text;
    uint32_t tab_active;
    uint32_t tab_inactive;
    uint32_t tab_minimized;

    uint32_t menu_bg;
    uint32_t menu_hover;
    uint32_t menu_text;
    uint32_t menu_muted;

    uint32_t win_bg;
    uint32_t panel_bg;
    uint32_t btn_bg;
    uint32_t btn_text;
    uint32_t text_primary;
    uint32_t text_muted;
    uint32_t accent;

    uint32_t watermark_text;
    uint32_t desktop_default;
};

#endif

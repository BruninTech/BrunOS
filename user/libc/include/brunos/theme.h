#ifndef BRUNOS_USER_THEME_H
#define BRUNOS_USER_THEME_H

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

int64_t theme_get(struct brunos_theme *out);
int64_t theme_set(const struct brunos_theme *theme);
void theme_fill_preset(uint32_t id, struct brunos_theme *out);
uint32_t theme_contrast_text(uint32_t bg);
uint32_t theme_luma(uint32_t color);
uint32_t theme_blend(uint32_t a, uint32_t b, uint32_t pct_b);
const char *theme_name(uint32_t id);

#endif

#include "brunos/theme.h"

#include "brunos/syscall.h"
#include "string.h"

uint32_t theme_luma(uint32_t color) {
    uint32_t r = (color >> 16) & 0xFFu;
    uint32_t g = (color >> 8) & 0xFFu;
    uint32_t b = color & 0xFFu;
    return (r * 299u + g * 587u + b * 114u) / 1000u;
}

uint32_t theme_contrast_text(uint32_t bg) {
    return (theme_luma(bg) >= 145u) ? 0x000F172Au : 0x00FFFFFFu;
}

uint32_t theme_blend(uint32_t a, uint32_t b, uint32_t pct_b) {
    if (pct_b > 100u) pct_b = 100u;
    uint32_t pct_a = 100u - pct_b;
    uint32_t ar = (a >> 16) & 0xFFu, ag = (a >> 8) & 0xFFu, ab = a & 0xFFu;
    uint32_t br = (b >> 16) & 0xFFu, bg = (b >> 8) & 0xFFu, bb = b & 0xFFu;
    uint32_t r = (ar * pct_a + br * pct_b) / 100u;
    uint32_t g = (ag * pct_a + bg * pct_b) / 100u;
    uint32_t bl = (ab * pct_a + bb * pct_b) / 100u;
    return (r << 16) | (g << 8) | bl;
}

const char *theme_name(uint32_t id) {
    switch (id) {
    case THEME_ID_DARK:   return "Dark";
    case THEME_ID_LIGHT:  return "Light";
    case THEME_ID_LUNA:   return "Luna (XP)";
    case THEME_ID_CUSTOM: return "Custom";
    default:              return "Dark";
    }
}

void theme_fill_preset(uint32_t id, struct brunos_theme *out) {
    if (out == NULL) return;
    memset(out, 0, sizeof(*out));
    out->id = id;
    out->flags = 0u;
    out->generation = 0u;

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

    /* THEME_ID_DARK (default BrunOS Metro dark style) */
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

int64_t theme_get(struct brunos_theme *out) {
    if (out == NULL) return -BRUNOS_EINVAL;
    int64_t r = sys_theme_ctl(THEME_OP_GET, out);
    if (r < 0) {
        theme_fill_preset(THEME_ID_DARK, out);
    }
    return r;
}

int64_t theme_set(const struct brunos_theme *theme) {
    if (theme == NULL) return -BRUNOS_EINVAL;
    struct brunos_theme copy = *theme;
    return sys_theme_ctl(THEME_OP_SET, &copy);
}

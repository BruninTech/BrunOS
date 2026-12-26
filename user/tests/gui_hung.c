#include <brunos/gui.h>
#include <stddef.h>

int main(void) {
    struct win_info win;
    if (win_create(520, 260, 240, 140, "Hung App", &win) < 0) {
        return 1;
    }

    gfx_fill_rect(&win, 0, 0, 240, 140, 0x00451A03u);
    gfx_draw_text(&win, 24, 48, "Unresponsive App", 0x00FBBF24u, 0x00451A03u);
    gfx_draw_text(&win, 24, 72, "Click X to kill", 0x00FFFFFFu, 0x00451A03u);
    (void)win_present(win.id, NULL);

    /* Intentionally never polls events or handles WIN_EV_CLOSE. */
    for (;;) {
        __asm__ volatile("pause");
    }
    return 0;
}

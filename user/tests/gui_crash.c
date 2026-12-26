#include <brunos/gui.h>
#include <unistd.h>

int main(void) {
    struct win_info win;
    if (win_create(520, 90, 240, 140, "Crash Test", &win) < 0) {
        return 1;
    }

    gfx_fill_rect(&win, 0, 0, 240, 140, 0x007F1D1Du);
    gfx_draw_text(&win, 24, 52, "Crashing in 250ms...", 0x00FFFFFFu, 0x007F1D1Du);
    (void)win_present(win.id, NULL);

    sleep_ms(250);

    volatile int one = 1;
    volatile int zero = 0;
    volatile int boom = one / zero;
    (void)boom;
    return 2;
}

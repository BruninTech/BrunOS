#ifndef BRUNOS_DRIVERS_MOUSE_H
#define BRUNOS_DRIVERS_MOUSE_H

#include <stdbool.h>
#include <stdint.h>

#define MOUSE_BTN_LEFT   (1u << 0)
#define MOUSE_BTN_RIGHT  (1u << 1)
#define MOUSE_BTN_MIDDLE (1u << 2)

struct mouse_event {
    int32_t x;
    int32_t y;
    int16_t dx;
    int16_t dy;
    uint8_t buttons;
    uint8_t changed;
};

void mouse_init(int32_t max_w, int32_t max_h);
void mouse_handle_byte(uint8_t byte);
bool mouse_pop_event(struct mouse_event *out);

int32_t mouse_x(void);
int32_t mouse_y(void);
uint8_t mouse_buttons(void);
uint64_t mouse_dropped_events(void);

#endif

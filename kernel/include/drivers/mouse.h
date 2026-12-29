#ifndef BRUNOS_DRIVERS_MOUSE_H
#define BRUNOS_DRIVERS_MOUSE_H

#include <stdbool.h>
#include <stdint.h>
#include "uapi/input.h"
#include "uapi/input_diag.h"

struct mouse_event {
    int32_t x;
    int32_t y;
    int16_t dx;
    int16_t dy;
    uint8_t buttons;
    uint8_t changed;
};

void mouse_init(int32_t max_w, int32_t max_h);
void mouse_set_packet_size(uint8_t pkt_size, uint8_t mouse_id);
void mouse_set_touchpad_info(uint8_t type, const uint8_t info[3], const char *name);
void mouse_handle_byte(uint8_t byte);
void mouse_inject_relative(int32_t dx, int32_t dy, uint8_t buttons);
void mouse_inject_absolute(uint16_t abs_x, uint16_t abs_y, uint8_t buttons);
bool mouse_pop_event(struct mouse_event *out);

void mouse_record_status_error(uint8_t status, uint8_t data);
void mouse_record_non_aux(void);
bool mouse_consume_needs_reenable(void);
void mouse_reset_parser(void);
void mouse_reset_diag(void);
void mouse_get_diag(struct brunos_input_diag *out);

void mouse_set_usb_counts(uint32_t usb_kbd, uint32_t usb_mouse);

int32_t mouse_x(void);
int32_t mouse_y(void);
uint8_t mouse_buttons(void);
uint64_t mouse_dropped_events(void);

#endif

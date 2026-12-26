#ifndef BRUNOS_DRIVERS_KEYBOARD_H
#define BRUNOS_DRIVERS_KEYBOARD_H

#include <stdbool.h>
#include <stdint.h>
#include "uapi/input.h"

enum kbd_layout {
    KBD_LAYOUT_ABNT2 = 0,
    KBD_LAYOUT_US    = 1
};

struct key_event {
    uint16_t keycode;
    uint8_t  scancode;
    uint8_t  pressed;   /* 1 = press (make), 0 = release (break) */
    uint8_t  extended;  /* 1 if 0xE0-prefixed */
    uint8_t  modifiers;
    uint8_t  ch;        /* Translated ASCII / Latin-1 char on press (0 if none) */
};

void kbd_init(void);
void kbd_handle_scancode(uint8_t raw);
void kbd_inject_key(uint16_t key, bool pressed, uint8_t raw_code);
bool kbd_pop_event(struct key_event *out);

void kbd_set_layout(enum kbd_layout layout);
enum kbd_layout kbd_get_layout(void);
void kbd_toggle_layout(void);
const char *kbd_layout_name(enum kbd_layout layout);
const char *kbd_keycode_name(uint16_t keycode);

uint8_t kbd_modifiers(void);
uint64_t kbd_dropped_events(void);

#endif

#ifndef BRUNOS_DRIVERS_KEYBOARD_H
#define BRUNOS_DRIVERS_KEYBOARD_H

#include <stdbool.h>
#include <stdint.h>

#define KEY_MOD_LSHIFT (1u << 0)
#define KEY_MOD_RSHIFT (1u << 1)
#define KEY_MOD_LCTRL  (1u << 2)
#define KEY_MOD_RCTRL  (1u << 3)
#define KEY_MOD_LALT   (1u << 4)
#define KEY_MOD_RALT   (1u << 5) /* AltGr on ABNT2 */
#define KEY_MOD_CAPS   (1u << 6)

#define KEY_MOD_SHIFT  (KEY_MOD_LSHIFT | KEY_MOD_RSHIFT)
#define KEY_MOD_CTRL   (KEY_MOD_LCTRL  | KEY_MOD_RCTRL)
#define KEY_MOD_ALT    (KEY_MOD_LALT   | KEY_MOD_RALT)

enum kbd_layout {
    KBD_LAYOUT_ABNT2 = 0,
    KBD_LAYOUT_US    = 1
};

enum keycode {
    KEY_NONE = 0,

    KEY_ESC,
    KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9, KEY_0,
    KEY_MINUS, KEY_EQUAL, KEY_BACKSPACE, KEY_TAB,
    KEY_Q, KEY_W, KEY_E, KEY_R, KEY_T, KEY_Y, KEY_U, KEY_I, KEY_O, KEY_P,
    KEY_LBRACKET, KEY_RBRACKET, KEY_ENTER, KEY_LCTRL,
    KEY_A, KEY_S, KEY_D, KEY_F, KEY_G, KEY_H, KEY_J, KEY_K, KEY_L,
    KEY_SEMICOLON, KEY_APOSTROPHE, KEY_GRAVE, KEY_LSHIFT, KEY_BACKSLASH,
    KEY_Z, KEY_X, KEY_C, KEY_V, KEY_B, KEY_N, KEY_M,
    KEY_COMMA, KEY_DOT, KEY_SLASH, KEY_RSHIFT, KEY_KP_STAR,
    KEY_LALT, KEY_SPACE, KEY_CAPS_LOCK,

    KEY_F1, KEY_F2, KEY_F3, KEY_F4, KEY_F5, KEY_F6,
    KEY_F7, KEY_F8, KEY_F9, KEY_F10, KEY_F11, KEY_F12,

    KEY_NUM_LOCK, KEY_SCROLL_LOCK,
    KEY_KP_7, KEY_KP_8, KEY_KP_9, KEY_KP_MINUS,
    KEY_KP_4, KEY_KP_5, KEY_KP_6, KEY_KP_PLUS,
    KEY_KP_1, KEY_KP_2, KEY_KP_3, KEY_KP_0, KEY_KP_DOT,

    KEY_INTL_BACKSLASH, /* Set 1 0x56 (ABNT2 \| next to Left Shift) */
    KEY_ABNT_SLASH,     /* Set 1 0x73 (ABNT2 /? next to Right Shift) */
    KEY_ABNT_KP_DOT,    /* Set 1 0x7E (ABNT2 keypad .) */

    /* Extended (0xE0) keys */
    KEY_RCTRL,
    KEY_RALT,
    KEY_UP,
    KEY_DOWN,
    KEY_LEFT,
    KEY_RIGHT,
    KEY_HOME,
    KEY_END,
    KEY_PGUP,
    KEY_PGDN,
    KEY_INSERT,
    KEY_DELETE,
    KEY_KP_ENTER,
    KEY_KP_SLASH,
    KEY_SUPER_L,
    KEY_SUPER_R,
    KEY_MENU,

    KEY_COUNT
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
bool kbd_pop_event(struct key_event *out);

void kbd_set_layout(enum kbd_layout layout);
enum kbd_layout kbd_get_layout(void);
void kbd_toggle_layout(void);
const char *kbd_layout_name(enum kbd_layout layout);
const char *kbd_keycode_name(uint16_t keycode);

uint8_t kbd_modifiers(void);
uint64_t kbd_dropped_events(void);

#endif

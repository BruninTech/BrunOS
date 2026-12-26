#include <brunos/input.h>
#include <stdint.h>

/* Matches vendor/doomgeneric/doomkeys.h without macro name collisions with brunos/input.h. */
enum doom_key_const {
    DK_RIGHTARROW = 0xae,
    DK_LEFTARROW  = 0xac,
    DK_UPARROW    = 0xad,
    DK_DOWNARROW  = 0xaf,
    DK_USE        = 0xa2,
    DK_FIRE       = 0xa3,
    DK_ESCAPE     = 27,
    DK_ENTER      = 13,
    DK_TAB        = 9,
    DK_BACKSPACE  = 0x7f,
    DK_EQUALS     = 0x3d,
    DK_MINUS      = 0x2d,
    DK_RSHIFT     = 0x80 + 0x36,
    DK_RALT       = 0x80 + 0x38,
    DK_F1         = 0x80 + 0x3b,
    DK_F2         = 0x80 + 0x3c,
    DK_F3         = 0x80 + 0x3d,
    DK_F4         = 0x80 + 0x3e,
    DK_F5         = 0x80 + 0x3f,
    DK_F6         = 0x80 + 0x40,
    DK_F7         = 0x80 + 0x41,
    DK_F8         = 0x80 + 0x42,
    DK_F9         = 0x80 + 0x43,
    DK_F10        = 0x80 + 0x44,
    DK_F11        = 0x80 + 0x57,
    DK_F12        = 0x80 + 0x58,
    DK_HOME       = 0x80 + 0x47,
    DK_END        = 0x80 + 0x4f,
    DK_PGUP       = 0x80 + 0x49,
    DK_PGDN       = 0x80 + 0x51,
    DK_INS        = 0x80 + 0x52,
    DK_DEL        = 0x80 + 0x53
};

unsigned char brunos_to_doom_key(uint32_t keycode, uint8_t ch) {
    switch (keycode) {
    case KEY_RIGHT:      return DK_RIGHTARROW;
    case KEY_LEFT:       return DK_LEFTARROW;
    case KEY_UP:         return DK_UPARROW;
    case KEY_DOWN:       return DK_DOWNARROW;
    case KEY_LCTRL:
    case KEY_RCTRL:      return DK_FIRE;
    case KEY_SPACE:      return DK_USE;
    case KEY_LSHIFT:
    case KEY_RSHIFT:     return DK_RSHIFT;
    case KEY_LALT:
    case KEY_RALT:       return DK_RALT;
    case KEY_ESC:        return DK_ESCAPE;
    case KEY_ENTER:
    case KEY_KP_ENTER:   return DK_ENTER;
    case KEY_TAB:        return DK_TAB;
    case KEY_BACKSPACE:  return DK_BACKSPACE;
    case KEY_MINUS:      return DK_MINUS;
    case KEY_EQUAL:      return DK_EQUALS;
    case KEY_DELETE:     return DK_DEL;
    case KEY_HOME:       return DK_HOME;
    case KEY_END:        return DK_END;
    case KEY_PGUP:       return DK_PGUP;
    case KEY_PGDN:       return DK_PGDN;
    case KEY_INSERT:     return DK_INS;
    case KEY_F1:         return DK_F1;
    case KEY_F2:         return DK_F2;
    case KEY_F3:         return DK_F3;
    case KEY_F4:         return DK_F4;
    case KEY_F5:         return DK_F5;
    case KEY_F6:         return DK_F6;
    case KEY_F7:         return DK_F7;
    case KEY_F8:         return DK_F8;
    case KEY_F9:         return DK_F9;
    case KEY_F10:        return DK_F10;
    case KEY_F11:        return DK_F11;
    case KEY_F12:        return DK_F12;
    case KEY_1:          return '1';
    case KEY_2:          return '2';
    case KEY_3:          return '3';
    case KEY_4:          return '4';
    case KEY_5:          return '5';
    case KEY_6:          return '6';
    case KEY_7:          return '7';
    case KEY_8:          return '8';
    case KEY_9:          return '9';
    case KEY_0:          return '0';
    case KEY_A:          return 'a';
    case KEY_B:          return 'b';
    case KEY_C:          return 'c';
    case KEY_D:          return 'd';
    case KEY_E:          return 'e';
    case KEY_F:          return 'f';
    case KEY_G:          return 'g';
    case KEY_H:          return 'h';
    case KEY_I:          return 'i';
    case KEY_J:          return 'j';
    case KEY_K:          return 'k';
    case KEY_L:          return 'l';
    case KEY_M:          return 'm';
    case KEY_N:          return 'n';
    case KEY_O:          return 'o';
    case KEY_P:          return 'p';
    case KEY_Q:          return 'q';
    case KEY_R:          return 'r';
    case KEY_S:          return 's';
    case KEY_T:          return 't';
    case KEY_U:          return 'u';
    case KEY_V:          return 'v';
    case KEY_W:          return 'w';
    case KEY_X:          return 'x';
    case KEY_Y:          return 'y';
    case KEY_Z:          return 'z';
    case KEY_COMMA:      return ',';
    case KEY_DOT:        return '.';
    case KEY_SLASH:
    case KEY_ABNT_SLASH: return '/';
    default:
        break;
    }
    if (ch >= 0x20 && ch <= 0x7E) {
        return ch;
    }
    return 0;
}

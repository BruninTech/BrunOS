#include "drivers/keyboard.h"

#define KBD_QUEUE_SIZE 256u
#define KBD_QUEUE_MASK (KBD_QUEUE_SIZE - 1u)

static struct key_event g_queue[KBD_QUEUE_SIZE];
static volatile uint32_t g_head = 0;
static volatile uint32_t g_tail = 0;
static volatile uint64_t g_dropped = 0;

static volatile uint8_t g_modifiers = 0;
static volatile uint8_t g_e0_prefix = 0;
static volatile uint8_t g_e1_skip = 0;
static volatile enum kbd_layout g_layout = KBD_LAYOUT_ABNT2;

static uint16_t translate_set1(uint8_t sc, uint8_t extended) {
    if (extended) {
        switch (sc) {
        case 0x1C: return KEY_KP_ENTER;
        case 0x1D: return KEY_RCTRL;
        case 0x35: return KEY_KP_SLASH;
        case 0x38: return KEY_RALT;
        case 0x47: return KEY_HOME;
        case 0x48: return KEY_UP;
        case 0x49: return KEY_PGUP;
        case 0x4B: return KEY_LEFT;
        case 0x4D: return KEY_RIGHT;
        case 0x4F: return KEY_END;
        case 0x50: return KEY_DOWN;
        case 0x51: return KEY_PGDN;
        case 0x52: return KEY_INSERT;
        case 0x53: return KEY_DELETE;
        case 0x5B: return KEY_SUPER_L;
        case 0x5C: return KEY_SUPER_R;
        case 0x5D: return KEY_MENU;
        default:   return KEY_NONE;
        }
    }

    switch (sc) {
    case 0x01: return KEY_ESC;
    case 0x02: return KEY_1;
    case 0x03: return KEY_2;
    case 0x04: return KEY_3;
    case 0x05: return KEY_4;
    case 0x06: return KEY_5;
    case 0x07: return KEY_6;
    case 0x08: return KEY_7;
    case 0x09: return KEY_8;
    case 0x0A: return KEY_9;
    case 0x0B: return KEY_0;
    case 0x0C: return KEY_MINUS;
    case 0x0D: return KEY_EQUAL;
    case 0x0E: return KEY_BACKSPACE;
    case 0x0F: return KEY_TAB;
    case 0x10: return KEY_Q;
    case 0x11: return KEY_W;
    case 0x12: return KEY_E;
    case 0x13: return KEY_R;
    case 0x14: return KEY_T;
    case 0x15: return KEY_Y;
    case 0x16: return KEY_U;
    case 0x17: return KEY_I;
    case 0x18: return KEY_O;
    case 0x19: return KEY_P;
    case 0x1A: return KEY_LBRACKET;
    case 0x1B: return KEY_RBRACKET;
    case 0x1C: return KEY_ENTER;
    case 0x1D: return KEY_LCTRL;
    case 0x1E: return KEY_A;
    case 0x1F: return KEY_S;
    case 0x20: return KEY_D;
    case 0x21: return KEY_F;
    case 0x22: return KEY_G;
    case 0x23: return KEY_H;
    case 0x24: return KEY_J;
    case 0x25: return KEY_K;
    case 0x26: return KEY_L;
    case 0x27: return KEY_SEMICOLON;
    case 0x28: return KEY_APOSTROPHE;
    case 0x29: return KEY_GRAVE;
    case 0x2A: return KEY_LSHIFT;
    case 0x2B: return KEY_BACKSLASH;
    case 0x2C: return KEY_Z;
    case 0x2D: return KEY_X;
    case 0x2E: return KEY_C;
    case 0x2F: return KEY_V;
    case 0x30: return KEY_B;
    case 0x31: return KEY_N;
    case 0x32: return KEY_M;
    case 0x33: return KEY_COMMA;
    case 0x34: return KEY_DOT;
    case 0x35: return KEY_SLASH;
    case 0x36: return KEY_RSHIFT;
    case 0x37: return KEY_KP_STAR;
    case 0x38: return KEY_LALT;
    case 0x39: return KEY_SPACE;
    case 0x3A: return KEY_CAPS_LOCK;
    case 0x3B: return KEY_F1;
    case 0x3C: return KEY_F2;
    case 0x3D: return KEY_F3;
    case 0x3E: return KEY_F4;
    case 0x3F: return KEY_F5;
    case 0x40: return KEY_F6;
    case 0x41: return KEY_F7;
    case 0x42: return KEY_F8;
    case 0x43: return KEY_F9;
    case 0x44: return KEY_F10;
    case 0x45: return KEY_NUM_LOCK;
    case 0x46: return KEY_SCROLL_LOCK;
    case 0x47: return KEY_KP_7;
    case 0x48: return KEY_KP_8;
    case 0x49: return KEY_KP_9;
    case 0x4A: return KEY_KP_MINUS;
    case 0x4B: return KEY_KP_4;
    case 0x4C: return KEY_KP_5;
    case 0x4D: return KEY_KP_6;
    case 0x4E: return KEY_KP_PLUS;
    case 0x4F: return KEY_KP_1;
    case 0x50: return KEY_KP_2;
    case 0x51: return KEY_KP_3;
    case 0x52: return KEY_KP_0;
    case 0x53: return KEY_KP_DOT;
    case 0x56: return KEY_INTL_BACKSLASH;
    case 0x57: return KEY_F11;
    case 0x58: return KEY_F12;
    case 0x73: return KEY_ABNT_SLASH;
    case 0x7E: return KEY_ABNT_KP_DOT;
    default:   return KEY_NONE;
    }
}

static uint8_t translate_char(uint16_t key, uint8_t mods, enum kbd_layout layout) {
    bool shift = (mods & KEY_MOD_SHIFT) != 0;
    bool caps  = (mods & KEY_MOD_CAPS) != 0;
    bool altgr = (mods & KEY_MOD_RALT) != 0;
    bool upper = shift ^ caps;

    if (altgr && layout == KBD_LAYOUT_ABNT2) {
        switch (key) {
        case KEY_Q: return '/';
        case KEY_W: return '?';
        case KEY_E: return 0;
        case KEY_RBRACKET: return 0;
        default: break;
        }
    }

    switch (key) {
    case KEY_A: return (uint8_t)(upper ? 'A' : 'a');
    case KEY_B: return (uint8_t)(upper ? 'B' : 'b');
    case KEY_C: return (uint8_t)(upper ? 'C' : 'c');
    case KEY_D: return (uint8_t)(upper ? 'D' : 'd');
    case KEY_E: return (uint8_t)(upper ? 'E' : 'e');
    case KEY_F: return (uint8_t)(upper ? 'F' : 'f');
    case KEY_G: return (uint8_t)(upper ? 'G' : 'g');
    case KEY_H: return (uint8_t)(upper ? 'H' : 'h');
    case KEY_I: return (uint8_t)(upper ? 'I' : 'i');
    case KEY_J: return (uint8_t)(upper ? 'J' : 'j');
    case KEY_K: return (uint8_t)(upper ? 'K' : 'k');
    case KEY_L: return (uint8_t)(upper ? 'L' : 'l');
    case KEY_M: return (uint8_t)(upper ? 'M' : 'm');
    case KEY_N: return (uint8_t)(upper ? 'N' : 'n');
    case KEY_O: return (uint8_t)(upper ? 'O' : 'o');
    case KEY_P: return (uint8_t)(upper ? 'P' : 'p');
    case KEY_Q: return (uint8_t)(upper ? 'Q' : 'q');
    case KEY_R: return (uint8_t)(upper ? 'R' : 'r');
    case KEY_S: return (uint8_t)(upper ? 'S' : 's');
    case KEY_T: return (uint8_t)(upper ? 'T' : 't');
    case KEY_U: return (uint8_t)(upper ? 'U' : 'u');
    case KEY_V: return (uint8_t)(upper ? 'V' : 'v');
    case KEY_W: return (uint8_t)(upper ? 'W' : 'w');
    case KEY_X: return (uint8_t)(upper ? 'X' : 'x');
    case KEY_Y: return (uint8_t)(upper ? 'Y' : 'y');
    case KEY_Z: return (uint8_t)(upper ? 'Z' : 'z');

    case KEY_1: return (uint8_t)(shift ? '!' : '1');
    case KEY_2: return (uint8_t)(shift ? '@' : '2');
    case KEY_3: return (uint8_t)(shift ? '#' : '3');
    case KEY_4: return (uint8_t)(shift ? '$' : '4');
    case KEY_5: return (uint8_t)(shift ? '%' : '5');
    case KEY_6: return (uint8_t)(shift ? (layout == KBD_LAYOUT_ABNT2 ? '"' : '^') : '6');
    case KEY_7: return (uint8_t)(shift ? '&' : '7');
    case KEY_8: return (uint8_t)(shift ? '*' : '8');
    case KEY_9: return (uint8_t)(shift ? '(' : '9');
    case KEY_0: return (uint8_t)(shift ? ')' : '0');

    case KEY_MINUS:     return (uint8_t)(shift ? '_' : '-');
    case KEY_EQUAL:     return (uint8_t)(shift ? '+' : '=');
    case KEY_COMMA:     return (uint8_t)(shift ? '<' : ',');
    case KEY_DOT:       return (uint8_t)(shift ? '>' : '.');
    case KEY_SPACE:     return ' ';
    case KEY_TAB:       return '\t';
    case KEY_ENTER:
    case KEY_KP_ENTER:  return '\n';
    case KEY_BACKSPACE: return '\b';
    case KEY_KP_SLASH:  return '/';
    case KEY_KP_STAR:   return '*';
    case KEY_KP_MINUS:  return '-';
    case KEY_KP_PLUS:   return '+';
    case KEY_KP_DOT:
    case KEY_ABNT_KP_DOT: return '.';

    default:
        break;
    }

    if (layout == KBD_LAYOUT_ABNT2) {
        switch (key) {
        case KEY_SEMICOLON:      return (uint8_t)(upper ? 0xC7 : 0xE7); /* Ç / ç */
        case KEY_SLASH:          return (uint8_t)(shift ? ':' : ';');
        case KEY_ABNT_SLASH:     return (uint8_t)(shift ? '?' : '/');
        case KEY_INTL_BACKSLASH: return (uint8_t)(shift ? '|' : '\\');
        case KEY_GRAVE:          return (uint8_t)(shift ? '"' : '\'');
        case KEY_LBRACKET:       return (uint8_t)(shift ? '`' : '\'');
        case KEY_RBRACKET:       return (uint8_t)(shift ? '{' : '[');
        case KEY_APOSTROPHE:     return (uint8_t)(shift ? '^' : '~');
        case KEY_BACKSLASH:      return (uint8_t)(shift ? '}' : ']');
        default:                 return 0;
        }
    }

    /* US QWERTY layout */
    switch (key) {
    case KEY_SEMICOLON:      return (uint8_t)(shift ? ':' : ';');
    case KEY_SLASH:          return (uint8_t)(shift ? '?' : '/');
    case KEY_GRAVE:          return (uint8_t)(shift ? '~' : '`');
    case KEY_LBRACKET:       return (uint8_t)(shift ? '{' : '[');
    case KEY_RBRACKET:       return (uint8_t)(shift ? '}' : ']');
    case KEY_APOSTROPHE:     return (uint8_t)(shift ? '"' : '\'');
    case KEY_BACKSLASH:      return (uint8_t)(shift ? '|' : '\\');
    case KEY_INTL_BACKSLASH: return (uint8_t)(shift ? '|' : '\\');
    default:                 return 0;
    }
}

void kbd_init(void) {
    g_head = 0;
    g_tail = 0;
    g_dropped = 0;
    g_modifiers = 0;
    g_e0_prefix = 0;
    g_e1_skip = 0;
    g_layout = KBD_LAYOUT_ABNT2;
}

static void kbd_update_modifier(uint16_t key, bool pressed) {
    uint8_t bit = 0;
    switch (key) {
    case KEY_LSHIFT: bit = KEY_MOD_LSHIFT; break;
    case KEY_RSHIFT: bit = KEY_MOD_RSHIFT; break;
    case KEY_LCTRL:  bit = KEY_MOD_LCTRL;  break;
    case KEY_RCTRL:  bit = KEY_MOD_RCTRL;  break;
    case KEY_LALT:   bit = KEY_MOD_LALT;   break;
    case KEY_RALT:   bit = KEY_MOD_RALT;   break;
    case KEY_CAPS_LOCK:
        if (pressed) {
            g_modifiers ^= KEY_MOD_CAPS;
        }
        return;
    default:
        return;
    }
    if (pressed) {
        g_modifiers |= bit;
    } else {
        g_modifiers &= (uint8_t)~bit;
    }
}

/* Called from IRQ1: no heap allocation, no drawing, no serial I/O. */
void kbd_handle_scancode(uint8_t raw) {
    if (g_e1_skip > 0) {
        g_e1_skip--;
        return;
    }
    if (raw == 0xE1) {
        /* Pause/Break sends a 6-byte E1 sequence; skip remaining 5 bytes. */
        g_e1_skip = 5;
        return;
    }
    if (raw == 0xE0) {
        g_e0_prefix = 1;
        return;
    }

    uint8_t ext = g_e0_prefix;
    g_e0_prefix = 0;

    uint8_t pressed = (raw & 0x80u) ? 0u : 1u;
    uint8_t sc = (uint8_t)(raw & 0x7Fu);

    uint16_t key = translate_set1(sc, ext);
    if (key != KEY_NONE) {
        kbd_update_modifier(key, pressed != 0);
    }

    uint8_t mods = g_modifiers;
    uint8_t ch = (pressed && key != KEY_NONE) ? translate_char(key, mods, g_layout) : 0;

    uint32_t next_head = (g_head + 1u) & KBD_QUEUE_MASK;
    if (next_head == g_tail) {
        g_dropped++;
        return;
    }

    g_queue[g_head].keycode   = key;
    g_queue[g_head].scancode  = sc;
    g_queue[g_head].pressed   = pressed;
    g_queue[g_head].extended  = ext;
    g_queue[g_head].modifiers = mods;
    g_queue[g_head].ch        = ch;
    g_head = next_head;
}

bool kbd_pop_event(struct key_event *out) {
    if (g_tail == g_head) {
        return false;
    }
    *out = g_queue[g_tail];
    g_tail = (g_tail + 1u) & KBD_QUEUE_MASK;
    return true;
}

void kbd_set_layout(enum kbd_layout layout) {
    g_layout = layout;
}

enum kbd_layout kbd_get_layout(void) {
    return g_layout;
}

void kbd_toggle_layout(void) {
    g_layout = (g_layout == KBD_LAYOUT_ABNT2) ? KBD_LAYOUT_US : KBD_LAYOUT_ABNT2;
}

const char *kbd_layout_name(enum kbd_layout layout) {
    return (layout == KBD_LAYOUT_ABNT2) ? "ABNT2" : "US";
}

uint8_t kbd_modifiers(void) {
    return g_modifiers;
}

uint64_t kbd_dropped_events(void) {
    return g_dropped;
}

const char *kbd_keycode_name(uint16_t keycode) {
    switch (keycode) {
    case KEY_ESC: return "ESC";
    case KEY_1: return "1"; case KEY_2: return "2"; case KEY_3: return "3";
    case KEY_4: return "4"; case KEY_5: return "5"; case KEY_6: return "6";
    case KEY_7: return "7"; case KEY_8: return "8"; case KEY_9: return "9";
    case KEY_0: return "0";
    case KEY_MINUS: return "MINUS";
    case KEY_EQUAL: return "EQUAL";
    case KEY_BACKSPACE: return "BKSP";
    case KEY_TAB: return "TAB";
    case KEY_Q: return "Q"; case KEY_W: return "W"; case KEY_E: return "E";
    case KEY_R: return "R"; case KEY_T: return "T"; case KEY_Y: return "Y";
    case KEY_U: return "U"; case KEY_I: return "I"; case KEY_O: return "O";
    case KEY_P: return "P";
    case KEY_LBRACKET: return "LBRKT";
    case KEY_RBRACKET: return "RBRKT";
    case KEY_ENTER: return "ENTER";
    case KEY_LCTRL: return "LCTRL";
    case KEY_A: return "A"; case KEY_S: return "S"; case KEY_D: return "D";
    case KEY_F: return "F"; case KEY_G: return "G"; case KEY_H: return "H";
    case KEY_J: return "J"; case KEY_K: return "K"; case KEY_L: return "L";
    case KEY_SEMICOLON: return "SEMI";
    case KEY_APOSTROPHE: return "APOST";
    case KEY_GRAVE: return "GRAVE";
    case KEY_LSHIFT: return "LSHIFT";
    case KEY_BACKSLASH: return "BSLASH";
    case KEY_Z: return "Z"; case KEY_X: return "X"; case KEY_C: return "C";
    case KEY_V: return "V"; case KEY_B: return "B"; case KEY_N: return "N";
    case KEY_M: return "M";
    case KEY_COMMA: return "COMMA";
    case KEY_DOT: return "DOT";
    case KEY_SLASH: return "SLASH";
    case KEY_RSHIFT: return "RSHIFT";
    case KEY_KP_STAR: return "KP_*";
    case KEY_LALT: return "LALT";
    case KEY_SPACE: return "SPACE";
    case KEY_CAPS_LOCK: return "CAPS";
    case KEY_F1: return "F1"; case KEY_F2: return "F2"; case KEY_F3: return "F3";
    case KEY_F4: return "F4"; case KEY_F5: return "F5"; case KEY_F6: return "F6";
    case KEY_F7: return "F7"; case KEY_F8: return "F8"; case KEY_F9: return "F9";
    case KEY_F10: return "F10"; case KEY_F11: return "F11"; case KEY_F12: return "F12";
    case KEY_NUM_LOCK: return "NUMLK";
    case KEY_SCROLL_LOCK: return "SCRLK";
    case KEY_KP_7: return "KP_7"; case KEY_KP_8: return "KP_8"; case KEY_KP_9: return "KP_9";
    case KEY_KP_MINUS: return "KP_-";
    case KEY_KP_4: return "KP_4"; case KEY_KP_5: return "KP_5"; case KEY_KP_6: return "KP_6";
    case KEY_KP_PLUS: return "KP_+";
    case KEY_KP_1: return "KP_1"; case KEY_KP_2: return "KP_2"; case KEY_KP_3: return "KP_3";
    case KEY_KP_0: return "KP_0"; case KEY_KP_DOT: return "KP_.";
    case KEY_INTL_BACKSLASH: return "INTL_BS";
    case KEY_ABNT_SLASH: return "ABNT_/";
    case KEY_ABNT_KP_DOT: return "ABNT_.";
    case KEY_RCTRL: return "RCTRL";
    case KEY_RALT: return "ALTGR";
    case KEY_UP: return "UP";
    case KEY_DOWN: return "DOWN";
    case KEY_LEFT: return "LEFT";
    case KEY_RIGHT: return "RIGHT";
    case KEY_HOME: return "HOME";
    case KEY_END: return "END";
    case KEY_PGUP: return "PGUP";
    case KEY_PGDN: return "PGDN";
    case KEY_INSERT: return "INS";
    case KEY_DELETE: return "DEL";
    case KEY_KP_ENTER: return "KP_ENT";
    case KEY_KP_SLASH: return "KP_/";
    case KEY_SUPER_L: return "LSUPER";
    case KEY_SUPER_R: return "RSUPER";
    case KEY_MENU: return "MENU";
    default: return "UNKNOWN";
    }
}

#include "lib/kprintf.h"

#include <stdint.h>
#include "drivers/console.h"
#include "drivers/serial.h"

static void emit_char(char c) {
    serial_putc(c);
    if (console_ready()) {
        console_putc(c);
    }
}

static void emit_padding(char pad, int count) {
    while (count-- > 0) {
        emit_char(pad);
    }
}

static void emit_uint(uint64_t val, uint32_t base, int uppercase, int width, char pad) {
    static const char digits_lower[] = "0123456789abcdef";
    static const char digits_upper[] = "0123456789ABCDEF";
    const char *digits = uppercase ? digits_upper : digits_lower;

    char buf[65];
    int len = 0;

    if (val == 0) {
        buf[len++] = '0';
    } else {
        while (val > 0) {
            buf[len++] = digits[val % base];
            val /= base;
        }
    }

    if (width > len) {
        emit_padding(pad, width - len);
    }
    while (len > 0) {
        emit_char(buf[--len]);
    }
}

static void emit_int(int64_t val, int width, char pad) {
    if (val < 0) {
        uint64_t mag = (uint64_t)(-(val + 1)) + 1u;
        if (pad == '0') {
            emit_char('-');
            emit_uint(mag, 10, 0, (width > 0) ? width - 1 : 0, '0');
        } else {
            char tmp[24];
            int len = 0;
            uint64_t v = mag;
            while (v > 0) {
                tmp[len++] = (char)('0' + (v % 10));
                v /= 10;
            }
            if (width > len + 1) {
                emit_padding(' ', width - (len + 1));
            }
            emit_char('-');
            while (len > 0) {
                emit_char(tmp[--len]);
            }
        }
    } else {
        emit_uint((uint64_t)val, 10, 0, width, pad);
    }
}

static void emit_string(const char *s, int width) {
    if (s == (const char *)0) {
        s = "(null)";
    }
    int len = 0;
    while (s[len] != '\0') {
        len++;
    }
    while (*s != '\0') {
        emit_char(*s++);
    }
    if (width > len) {
        emit_padding(' ', width - len);
    }
}

void kvprintf(const char *fmt, va_list ap) {
    while (*fmt != '\0') {
        if (*fmt != '%') {
            emit_char(*fmt++);
            continue;
        }
        fmt++;

        char pad = ' ';
        if (*fmt == '0') {
            pad = '0';
            fmt++;
        }

        int width = 0;
        while (*fmt >= '0' && *fmt <= '9') {
            width = width * 10 + (*fmt - '0');
            fmt++;
        }

        int is_long = 0;
        if (*fmt == 'l') {
            is_long = 1;
            fmt++;
            if (*fmt == 'l') {
                fmt++;
            }
        }

        switch (*fmt) {
        case '%':
            emit_char('%');
            break;
        case 'c':
            emit_char((char)va_arg(ap, int));
            break;
        case 's':
            emit_string(va_arg(ap, const char *), width);
            break;
        case 'd':
        case 'i': {
            int64_t val = is_long ? va_arg(ap, int64_t) : (int64_t)va_arg(ap, int);
            emit_int(val, width, pad);
            break;
        }
        case 'u': {
            uint64_t val = is_long ? va_arg(ap, uint64_t) : (uint64_t)va_arg(ap, unsigned int);
            emit_uint(val, 10, 0, width, pad);
            break;
        }
        case 'x': {
            uint64_t val = is_long ? va_arg(ap, uint64_t) : (uint64_t)va_arg(ap, unsigned int);
            emit_uint(val, 16, 0, width, pad);
            break;
        }
        case 'X': {
            uint64_t val = is_long ? va_arg(ap, uint64_t) : (uint64_t)va_arg(ap, unsigned int);
            emit_uint(val, 16, 1, width, pad);
            break;
        }
        case 'p': {
            uint64_t ptr = (uint64_t)(uintptr_t)va_arg(ap, void *);
            emit_char('0');
            emit_char('x');
            emit_uint(ptr, 16, 0, 16, '0');
            break;
        }
        case '\0':
            return;
        default:
            emit_char('%');
            emit_char(*fmt);
            break;
        }
        fmt++;
    }
}

void kprintf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    kvprintf(fmt, ap);
    va_end(ap);
}

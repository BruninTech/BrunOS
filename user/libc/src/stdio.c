#include "stdio.h"

#include <stdint.h>
#include "brunos/syscall.h"
#include "string.h"

struct buf_ctx {
    char *buf;
    size_t size;
    size_t pos;
};

static void buf_putc(struct buf_ctx *b, char c) {
    if (b->size > 0 && b->pos + 1 < b->size) {
        b->buf[b->pos] = c;
    }
    b->pos++;
}

static void emit_uint(struct buf_ctx *b, uint64_t val, uint32_t base,
                      int upper, int width, char pad) {
    static const char lo[] = "0123456789abcdef";
    static const char hi[] = "0123456789ABCDEF";
    const char *digits = upper ? hi : lo;
    char tmp[65];
    int len = 0;

    if (val == 0) {
        tmp[len++] = '0';
    } else {
        while (val > 0) {
            tmp[len++] = digits[val % base];
            val /= base;
        }
    }
    while (width > len) {
        buf_putc(b, pad);
        width--;
    }
    while (len > 0) {
        buf_putc(b, tmp[--len]);
    }
}

static void emit_int(struct buf_ctx *b, int64_t val, int width, char pad) {
    if (val < 0) {
        uint64_t mag = (uint64_t)(-(val + 1)) + 1u;
        buf_putc(b, '-');
        emit_uint(b, mag, 10, 0, (width > 0) ? width - 1 : 0, pad);
    } else {
        emit_uint(b, (uint64_t)val, 10, 0, width, pad);
    }
}

static void emit_double(struct buf_ctx *b, double val, int prec) {
    if (prec < 0) prec = 6;
    if (prec > 9) prec = 9;
    if (val < 0.0) {
        buf_putc(b, '-');
        val = -val;
    }
    uint64_t int_part = (uint64_t)val;
    double frac = val - (double)int_part;
    emit_uint(b, int_part, 10, 0, 0, ' ');
    buf_putc(b, '.');
    for (int i = 0; i < prec; i++) {
        frac *= 10.0;
        int digit = (int)frac;
        if (digit < 0) digit = 0;
        if (digit > 9) digit = 9;
        buf_putc(b, (char)('0' + digit));
        frac -= (double)digit;
    }
}

int vsnprintf(char *buf, size_t size, const char *fmt, va_list ap) {
    struct buf_ctx ctx = { .buf = buf, .size = size, .pos = 0 };
    while (*fmt != '\0') {
        if (*fmt != '%') {
            buf_putc(&ctx, *fmt++);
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

        int prec = -1;
        if (*fmt == '.') {
            fmt++;
            prec = 0;
            while (*fmt >= '0' && *fmt <= '9') {
                prec = prec * 10 + (*fmt - '0');
                fmt++;
            }
        }

        int is_long = 0;
        if (*fmt == 'l') {
            is_long = 1;
            fmt++;
            if (*fmt == 'l') fmt++;
        }

        switch (*fmt) {
        case '%':
            buf_putc(&ctx, '%');
            break;
        case 'c':
            buf_putc(&ctx, (char)va_arg(ap, int));
            break;
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            while (*s) buf_putc(&ctx, *s++);
            break;
        }
        case 'd':
        case 'i': {
            int64_t v = is_long ? va_arg(ap, int64_t) : (int64_t)va_arg(ap, int);
            emit_int(&ctx, v, width, pad);
            break;
        }
        case 'u': {
            uint64_t v = is_long ? va_arg(ap, uint64_t) : (uint64_t)va_arg(ap, unsigned int);
            emit_uint(&ctx, v, 10, 0, width, pad);
            break;
        }
        case 'x': {
            uint64_t v = is_long ? va_arg(ap, uint64_t) : (uint64_t)va_arg(ap, unsigned int);
            emit_uint(&ctx, v, 16, 0, width, pad);
            break;
        }
        case 'p': {
            uint64_t p = (uint64_t)(uintptr_t)va_arg(ap, void *);
            buf_putc(&ctx, '0');
            buf_putc(&ctx, 'x');
            emit_uint(&ctx, p, 16, 0, 16, '0');
            break;
        }
        case 'f':
            emit_double(&ctx, va_arg(ap, double), prec);
            break;
        case '\0':
            goto done;
        default:
            buf_putc(&ctx, '%');
            buf_putc(&ctx, *fmt);
            break;
        }
        fmt++;
    }
done:
    if (size > 0) {
        size_t term = (ctx.pos < size) ? ctx.pos : (size - 1);
        buf[term] = '\0';
    }
    return (int)ctx.pos;
}

int snprintf(char *buf, size_t size, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return r;
}

int putchar(int c) {
    char ch = (char)c;
    return (sys_write(1, &ch, 1) == 1) ? c : -1;
}

int puts(const char *s) {
    size_t len = strlen(s);
    if (sys_write(1, s, len) < 0) return -1;
    if (sys_write(1, "\n", 1) < 0) return -1;
    return (int)(len + 1);
}

int printf(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    size_t out_len = (n >= 0 && (size_t)n < sizeof(buf)) ? (size_t)n : (sizeof(buf) - 1);
    return (int)sys_write(1, buf, out_len);
}

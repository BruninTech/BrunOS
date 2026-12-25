#include "lib/kprintf.h"

#include <stdint.h>
#include "arch/spinlock.h"
#include "drivers/console.h"
#include "drivers/serial.h"

static spinlock_t g_kprintf_lock = SPINLOCK_INIT;

struct print_sink {
    void (*putc)(char c, void *ctx);
    void *ctx;
};

static void kout_putc(char c, void *ctx) {
    (void)ctx;
    serial_putc(c);
    if (console_ready()) {
        console_putc(c);
    }
}

struct buf_ctx {
    char *buf;
    size_t size;
    size_t pos;
};

static void buf_putc(char c, void *ctx) {
    struct buf_ctx *b = (struct buf_ctx *)ctx;
    if (b->size > 0 && b->pos + 1 < b->size) {
        b->buf[b->pos] = c;
    }
    b->pos++;
}

static void emit_padding(const struct print_sink *sink, char pad, int count) {
    while (count-- > 0) {
        sink->putc(pad, sink->ctx);
    }
}

static void emit_uint(const struct print_sink *sink, uint64_t val, uint32_t base,
                      int uppercase, int width, char pad) {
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
        emit_padding(sink, pad, width - len);
    }
    while (len > 0) {
        sink->putc(buf[--len], sink->ctx);
    }
}

static void emit_int(const struct print_sink *sink, int64_t val, int width, char pad) {
    if (val < 0) {
        uint64_t mag = (uint64_t)(-(val + 1)) + 1u;
        if (pad == '0') {
            sink->putc('-', sink->ctx);
            emit_uint(sink, mag, 10, 0, (width > 0) ? width - 1 : 0, '0');
        } else {
            char tmp[24];
            int len = 0;
            uint64_t v = mag;
            while (v > 0) {
                tmp[len++] = (char)('0' + (v % 10));
                v /= 10;
            }
            if (width > len + 1) {
                emit_padding(sink, ' ', width - (len + 1));
            }
            sink->putc('-', sink->ctx);
            while (len > 0) {
                sink->putc(tmp[--len], sink->ctx);
            }
        }
    } else {
        emit_uint(sink, (uint64_t)val, 10, 0, width, pad);
    }
}

static void emit_string(const struct print_sink *sink, const char *s, int width) {
    if (s == (const char *)0) {
        s = "(null)";
    }
    int len = 0;
    while (s[len] != '\0') {
        len++;
    }
    while (*s != '\0') {
        sink->putc(*s++, sink->ctx);
    }
    if (width > len) {
        emit_padding(sink, ' ', width - len);
    }
}

static void format_with_sink(const struct print_sink *sink, const char *fmt, va_list ap) {
    while (*fmt != '\0') {
        if (*fmt != '%') {
            sink->putc(*fmt++, sink->ctx);
            continue;
        }
        fmt++;

        int left_align = 0;
        if (*fmt == '-') {
            left_align = 1;
            fmt++;
        }
        (void)left_align;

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
            sink->putc('%', sink->ctx);
            break;
        case 'c':
            sink->putc((char)va_arg(ap, int), sink->ctx);
            break;
        case 's':
            emit_string(sink, va_arg(ap, const char *), width);
            break;
        case 'd':
        case 'i': {
            int64_t val = is_long ? va_arg(ap, int64_t) : (int64_t)va_arg(ap, int);
            emit_int(sink, val, width, pad);
            break;
        }
        case 'u': {
            uint64_t val = is_long ? va_arg(ap, uint64_t) : (uint64_t)va_arg(ap, unsigned int);
            emit_uint(sink, val, 10, 0, width, pad);
            break;
        }
        case 'x': {
            uint64_t val = is_long ? va_arg(ap, uint64_t) : (uint64_t)va_arg(ap, unsigned int);
            emit_uint(sink, val, 16, 0, width, pad);
            break;
        }
        case 'X': {
            uint64_t val = is_long ? va_arg(ap, uint64_t) : (uint64_t)va_arg(ap, unsigned int);
            emit_uint(sink, val, 16, 1, width, pad);
            break;
        }
        case 'p': {
            uint64_t ptr = (uint64_t)(uintptr_t)va_arg(ap, void *);
            sink->putc('0', sink->ctx);
            sink->putc('x', sink->ctx);
            emit_uint(sink, ptr, 16, 0, 16, '0');
            break;
        }
        case '\0':
            return;
        default:
            sink->putc('%', sink->ctx);
            sink->putc(*fmt, sink->ctx);
            break;
        }
        fmt++;
    }
}

void kvprintf(const char *fmt, va_list ap) {
    uint64_t flags = spin_lock_irqsave(&g_kprintf_lock);
    struct print_sink sink = { .putc = kout_putc, .ctx = NULL };
    format_with_sink(&sink, fmt, ap);
    spin_unlock_irqrestore(&g_kprintf_lock, flags);
}

void kprintf_force_unlock(void) {
    spin_force_unlock(&g_kprintf_lock);
}

void kprintf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    kvprintf(fmt, ap);
    va_end(ap);
}

int kvsnprintf(char *buf, size_t size, const char *fmt, va_list ap) {
    struct buf_ctx ctx = { .buf = buf, .size = size, .pos = 0 };
    struct print_sink sink = { .putc = buf_putc, .ctx = &ctx };
    format_with_sink(&sink, fmt, ap);
    if (size > 0) {
        size_t term = (ctx.pos < size) ? ctx.pos : (size - 1);
        buf[term] = '\0';
    }
    return (int)ctx.pos;
}

int ksnprintf(char *buf, size_t size, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int ret = kvsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return ret;
}

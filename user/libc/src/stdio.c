#include "stdio.h"

#include <ctype.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include "brunos/fs.h"
#include "brunos/syscall.h"
#include "string.h"
#include "unistd.h"

#define MAX_OPEN_FILES 32

struct brunos_file {
    int used;
    int fd;
    int eof;
    int err;
    int has_unget;
    unsigned char unget_ch;
    int writable;
    int readable;
    /* 4 KiB read-ahead buffer (invalidated on seek/write) */
    unsigned char rbuf[BUFSIZ];
    size_t rpos;
    size_t rlen;
};

static FILE g_stdin_file  = { .used = 1, .fd = 0, .readable = 1, .writable = 0 };
static FILE g_stdout_file = { .used = 1, .fd = 1, .readable = 0, .writable = 1 };
static FILE g_stderr_file = { .used = 1, .fd = 2, .readable = 0, .writable = 1 };

FILE *stdin  = &g_stdin_file;
FILE *stdout = &g_stdout_file;
FILE *stderr = &g_stderr_file;

static FILE g_file_pool[MAX_OPEN_FILES];

static void set_errno_from_rc(int64_t rc) {
    if (rc < 0) {
        errno = (int)(-rc);
    }
}

/* =========================================================================
 * Formatted output (vsnprintf / fprintf / printf / sprintf)
 * ========================================================================= */
struct buf_ctx {
    char *buf;
    size_t size;
    size_t pos;
};

static void buf_putc(struct buf_ctx *b, char c) {
    if (b->buf != NULL && b->size > 0 && b->pos + 1 < b->size) {
        b->buf[b->pos] = c;
    }
    b->pos++;
}

static void emit_pad(struct buf_ctx *b, char ch, int count) {
    while (count-- > 0) buf_putc(b, ch);
}

static void emit_number(struct buf_ctx *b, uint64_t mag, int is_neg,
                        uint32_t base, int upper, int flag_left,
                        int flag_plus, int flag_space, int flag_zero,
                        int flag_alt, int width, int prec) {
    static const char lo[] = "0123456789abcdef";
    static const char hi[] = "0123456789ABCDEF";
    const char *digits = upper ? hi : lo;
    char tmp[68];
    int len = 0;

    if (mag == 0) {
        if (prec != 0) tmp[len++] = '0';
    } else {
        while (mag > 0) {
            tmp[len++] = digits[mag % base];
            mag /= base;
        }
    }

    char prefix[4];
    int plen = 0;
    if (is_neg) prefix[plen++] = '-';
    else if (flag_plus) prefix[plen++] = '+';
    else if (flag_space) prefix[plen++] = ' ';

    if (flag_alt && base == 16 && (len > 0 || prec > 0) && (len != 1 || tmp[0] != '0')) {
        prefix[plen++] = '0';
        prefix[plen++] = upper ? 'X' : 'x';
    } else if (flag_alt && base == 8 && (len == 0 || tmp[len - 1] != '0')) {
        tmp[len++] = '0';
    }

    int zpad = 0;
    if (prec > len) {
        zpad = prec - len;
    }
    int total = plen + zpad + len;
    int sp_pad = (width > total) ? (width - total) : 0;

    if (!flag_left && !(flag_zero && prec < 0)) {
        emit_pad(b, ' ', sp_pad);
    }
    for (int i = 0; i < plen; i++) buf_putc(b, prefix[i]);
    if (!flag_left && flag_zero && prec < 0) {
        emit_pad(b, '0', sp_pad);
    }
    emit_pad(b, '0', zpad);
    while (len > 0) buf_putc(b, tmp[--len]);
    if (flag_left) {
        emit_pad(b, ' ', sp_pad);
    }
}

static void emit_double(struct buf_ctx *b, double val, int prec, int width,
                        int flag_left, int flag_zero) {
    if (prec < 0) prec = 6;
    if (prec > 9) prec = 9;
    char tmp[96];
    struct buf_ctx tc = { .buf = tmp, .size = sizeof(tmp), .pos = 0 };
    if (val < 0.0) {
        buf_putc(&tc, '-');
        val = -val;
    }
    uint64_t ip = (uint64_t)val;
    double frac = val - (double)ip;
    char rev[32];
    int rl = 0;
    if (ip == 0) rev[rl++] = '0';
    while (ip > 0) { rev[rl++] = (char)('0' + (ip % 10)); ip /= 10; }
    while (rl > 0) buf_putc(&tc, rev[--rl]);
    if (prec > 0) {
        buf_putc(&tc, '.');
        for (int i = 0; i < prec; i++) {
            frac *= 10.0;
            int d = (int)frac;
            if (d < 0) d = 0;
            if (d > 9) d = 9;
            buf_putc(&tc, (char)('0' + d));
            frac -= (double)d;
        }
    }
    size_t len = (tc.pos < sizeof(tmp)) ? tc.pos : (sizeof(tmp) - 1);
    int pad = (width > (int)len) ? (width - (int)len) : 0;
    if (!flag_left) emit_pad(b, flag_zero ? '0' : ' ', pad);
    for (size_t i = 0; i < len; i++) buf_putc(b, tmp[i]);
    if (flag_left) emit_pad(b, ' ', pad);
}

int vsnprintf(char *buf, size_t size, const char *fmt, va_list ap) {
    struct buf_ctx ctx = { .buf = buf, .size = size, .pos = 0 };
    while (*fmt != '\0') {
        if (*fmt != '%') {
            buf_putc(&ctx, *fmt++);
            continue;
        }
        fmt++;

        int flag_left = 0, flag_plus = 0, flag_space = 0, flag_alt = 0, flag_zero = 0;
        for (;;) {
            if (*fmt == '-') flag_left = 1;
            else if (*fmt == '+') flag_plus = 1;
            else if (*fmt == ' ') flag_space = 1;
            else if (*fmt == '#') flag_alt = 1;
            else if (*fmt == '0') flag_zero = 1;
            else break;
            fmt++;
        }

        int width = 0;
        if (*fmt == '*') {
            width = va_arg(ap, int);
            if (width < 0) { flag_left = 1; width = -width; }
            fmt++;
        } else {
            while (*fmt >= '0' && *fmt <= '9') {
                width = width * 10 + (*fmt - '0');
                fmt++;
            }
        }

        int prec = -1;
        if (*fmt == '.') {
            fmt++;
            if (*fmt == '*') {
                prec = va_arg(ap, int);
                if (prec < 0) prec = -1;
                fmt++;
            } else {
                prec = 0;
                while (*fmt >= '0' && *fmt <= '9') {
                    prec = prec * 10 + (*fmt - '0');
                    fmt++;
                }
            }
        }

        /* Length modifier: 0=default, 1=hh, 2=h, 3=l/z, 4=ll */
        int lenmod = 0;
        if (*fmt == 'h') {
            fmt++;
            if (*fmt == 'h') { lenmod = 1; fmt++; }
            else lenmod = 2;
        } else if (*fmt == 'l') {
            fmt++;
            if (*fmt == 'l') { lenmod = 4; fmt++; }
            else lenmod = 3;
        } else if (*fmt == 'z' || *fmt == 'j' || *fmt == 't') {
            lenmod = 3;
            fmt++;
        }

        switch (*fmt) {
        case '%':
            buf_putc(&ctx, '%');
            break;
        case 'c': {
            char ch = (char)va_arg(ap, int);
            int pad = (width > 1) ? (width - 1) : 0;
            if (!flag_left) emit_pad(&ctx, ' ', pad);
            buf_putc(&ctx, ch);
            if (flag_left) emit_pad(&ctx, ' ', pad);
            break;
        }
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            size_t slen = (prec >= 0) ? strnlen(s, (size_t)prec) : strlen(s);
            int pad = (width > (int)slen) ? (width - (int)slen) : 0;
            if (!flag_left) emit_pad(&ctx, ' ', pad);
            for (size_t i = 0; i < slen; i++) buf_putc(&ctx, s[i]);
            if (flag_left) emit_pad(&ctx, ' ', pad);
            break;
        }
        case 'd':
        case 'i': {
            int64_t v;
            if (lenmod >= 3) v = va_arg(ap, int64_t);
            else if (lenmod == 1) v = (signed char)va_arg(ap, int);
            else if (lenmod == 2) v = (short)va_arg(ap, int);
            else v = (int64_t)va_arg(ap, int);
            int is_neg = (v < 0);
            uint64_t mag = is_neg ? ((uint64_t)(-(v + 1)) + 1u) : (uint64_t)v;
            emit_number(&ctx, mag, is_neg, 10, 0, flag_left, flag_plus,
                        flag_space, flag_zero, flag_alt, width, prec);
            break;
        }
        case 'u':
        case 'o':
        case 'x':
        case 'X': {
            uint64_t v;
            if (lenmod >= 3) v = va_arg(ap, uint64_t);
            else if (lenmod == 1) v = (unsigned char)va_arg(ap, unsigned int);
            else if (lenmod == 2) v = (unsigned short)va_arg(ap, unsigned int);
            else v = (uint64_t)va_arg(ap, unsigned int);
            uint32_t base = (*fmt == 'u') ? 10u : ((*fmt == 'o') ? 8u : 16u);
            emit_number(&ctx, v, 0, base, (*fmt == 'X'), flag_left, flag_plus,
                        flag_space, flag_zero, flag_alt, width, prec);
            break;
        }
        case 'p': {
            uint64_t p = (uint64_t)(uintptr_t)va_arg(ap, void *);
            emit_number(&ctx, p, 0, 16u, 0, flag_left, 0, 0, 1, 1, width, -1);
            break;
        }
        case 'f':
        case 'F':
        case 'g':
        case 'G':
            emit_double(&ctx, va_arg(ap, double), prec, width, flag_left, flag_zero);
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
    if (buf != NULL && size > 0) {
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

int vsprintf(char *buf, const char *fmt, va_list ap) {
    return vsnprintf(buf, (size_t)0x7FFFFFFF, fmt, ap);
}

int sprintf(char *buf, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vsprintf(buf, fmt, ap);
    va_end(ap);
    return r;
}

int vfprintf(FILE *stream, const char *fmt, va_list ap) {
    if (stream == NULL) return -1;
    char stack_buf[512];
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(stack_buf, sizeof(stack_buf), fmt, ap);
    if (n < 0) {
        va_end(ap2);
        return -1;
    }
    if ((size_t)n < sizeof(stack_buf)) {
        va_end(ap2);
        return (int)fwrite(stack_buf, 1, (size_t)n, stream);
    }
    char *dyn = (char *)malloc((size_t)n + 1);
    if (dyn == NULL) {
        va_end(ap2);
        return (int)fwrite(stack_buf, 1, sizeof(stack_buf) - 1, stream);
    }
    vsnprintf(dyn, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    size_t w = fwrite(dyn, 1, (size_t)n, stream);
    free(dyn);
    return (int)w;
}

int fprintf(FILE *stream, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vfprintf(stream, fmt, ap);
    va_end(ap);
    return r;
}

int vprintf(const char *fmt, va_list ap) {
    return vfprintf(stdout, fmt, ap);
}

int printf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vfprintf(stdout, fmt, ap);
    va_end(ap);
    return r;
}

int putchar(int c) {
    return fputc(c, stdout);
}

int puts(const char *s) {
    if (fputs(s, stdout) < 0) return EOF;
    if (fputc('\n', stdout) == EOF) return EOF;
    return 1;
}

/* =========================================================================
 * Formatted input (sscanf / fscanf)
 * ========================================================================= */
static int hex_val(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int vsscanf_impl(const char *str, const char *fmt, va_list ap) {
    const char *s = str;
    int assigned = 0;

    while (*fmt != '\0') {
        if (isspace((unsigned char)*fmt)) {
            while (isspace((unsigned char)*fmt)) fmt++;
            while (isspace((unsigned char)*s)) s++;
            continue;
        }
        if (*fmt != '%') {
            if (*s != *fmt) return assigned;
            s++;
            fmt++;
            continue;
        }
        fmt++;
        int suppress = 0;
        if (*fmt == '*') { suppress = 1; fmt++; }

        int width = 0;
        while (isdigit((unsigned char)*fmt)) {
            width = width * 10 + (*fmt - '0');
            fmt++;
        }

        int is_long = 0;
        if (*fmt == 'l') { is_long = 1; fmt++; if (*fmt == 'l') fmt++; }

        char spec = *fmt++;
        if (spec == '\0') break;

        if (spec == '%') {
            if (*s != '%') return assigned;
            s++;
            continue;
        }

        if (spec != 'c' && spec != '[') {
            while (isspace((unsigned char)*s)) s++;
        }
        if (*s == '\0') {
            return (assigned > 0) ? assigned : EOF;
        }

        if (spec == 's') {
            char *dst = suppress ? NULL : va_arg(ap, char *);
            int count = 0;
            while (*s != '\0' && !isspace((unsigned char)*s) && (width == 0 || count < width)) {
                if (dst) dst[count] = *s;
                s++;
                count++;
            }
            if (count == 0) return assigned;
            if (dst) { dst[count] = '\0'; assigned++; }
        } else if (spec == 'c') {
            char *dst = suppress ? NULL : va_arg(ap, char *);
            int take = (width == 0) ? 1 : width;
            for (int i = 0; i < take; i++) {
                if (*s == '\0') return assigned;
                if (dst) dst[i] = *s;
                s++;
            }
            if (dst) assigned++;
        } else if (spec == '[') {
            int invert = 0;
            if (*fmt == '^') { invert = 1; fmt++; }
            char set[256];
            memset(set, 0, sizeof(set));
            if (*fmt == ']') { set[(unsigned char)']'] = 1; fmt++; }
            while (*fmt != '\0' && *fmt != ']') {
                set[(unsigned char)*fmt] = 1;
                fmt++;
            }
            if (*fmt == ']') fmt++;

            char *dst = suppress ? NULL : va_arg(ap, char *);
            int count = 0;
            while (*s != '\0' && (width == 0 || count < width)) {
                int in_set = set[(unsigned char)*s];
                if (invert ? in_set : !in_set) break;
                if (dst) dst[count] = *s;
                s++;
                count++;
            }
            if (count == 0) return assigned;
            if (dst) { dst[count] = '\0'; assigned++; }
        } else if (spec == 'd' || spec == 'i' || spec == 'u' || spec == 'x' || spec == 'X' || spec == 'o') {
            int neg = 0;
            const char *start = s;
            int rem = (width == 0) ? 0x7FFFFFFF : width;
            if (rem > 0 && (*s == '+' || *s == '-')) {
                neg = (*s == '-');
                s++;
                rem--;
            }
            int base = (spec == 'x' || spec == 'X') ? 16 : (spec == 'o' ? 8 : (spec == 'd' || spec == 'u' ? 10 : 0));
            if (base == 0) {
                if (rem >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
                    base = 16; s += 2; rem -= 2;
                } else if (rem >= 1 && s[0] == '0') {
                    base = 8;
                } else {
                    base = 10;
                }
            } else if (base == 16 && rem >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
                s += 2; rem -= 2;
            }
            uint64_t val = 0;
            int digits = 0;
            while (rem > 0) {
                int d = hex_val((unsigned char)*s);
                if (d < 0 || d >= base) break;
                val = val * (uint64_t)base + (uint64_t)d;
                s++; rem--; digits++;
            }
            if (digits == 0) { s = start; return assigned; }
            if (!suppress) {
                if (spec == 'u' || spec == 'x' || spec == 'X' || spec == 'o') {
                    uint64_t out = neg ? (uint64_t)(-(int64_t)val) : val;
                    if (is_long) *va_arg(ap, unsigned long *) = (unsigned long)out;
                    else *va_arg(ap, unsigned int *) = (unsigned int)out;
                } else {
                    int64_t out = neg ? -(int64_t)val : (int64_t)val;
                    if (is_long) *va_arg(ap, long *) = (long)out;
                    else *va_arg(ap, int *) = (int)out;
                }
                assigned++;
            }
        } else {
            return assigned;
        }
    }
    return assigned;
}

int sscanf(const char *str, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vsscanf_impl(str, fmt, ap);
    va_end(ap);
    return r;
}

int fscanf(FILE *stream, const char *fmt, ...) {
    char line[512];
    if (fgets(line, (int)sizeof(line), stream) == NULL) {
        return EOF;
    }
    va_list ap;
    va_start(ap, fmt);
    int r = vsscanf_impl(line, fmt, ap);
    va_end(ap);
    return r;
}

/* =========================================================================
 * Buffered FILE I/O
 * ========================================================================= */
FILE *fopen(const char *path, const char *mode) {
    if (path == NULL || mode == NULL) {
        errno = EINVAL;
        return NULL;
    }

    uint32_t flags = 0;
    int readable = 0;
    int writable = 0;
    char m = mode[0];
    int plus = (strchr(mode, '+') != NULL);

    if (m == 'r') {
        flags = plus ? O_RDWR : O_RDONLY;
        readable = 1;
        writable = plus;
    } else if (m == 'w') {
        flags = (plus ? O_RDWR : O_WRONLY) | O_CREAT | O_TRUNC;
        readable = plus;
        writable = 1;
    } else if (m == 'a') {
        flags = (plus ? O_RDWR : O_WRONLY) | O_CREAT | O_APPEND;
        readable = plus;
        writable = 1;
    } else {
        errno = EINVAL;
        return NULL;
    }

    int slot = -1;
    for (int i = 0; i < MAX_OPEN_FILES; i++) {
        if (!g_file_pool[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        errno = EMFILE;
        return NULL;
    }

    int64_t fd = open(path, flags);
    if (fd < 0) {
        set_errno_from_rc(fd);
        return NULL;
    }

    FILE *f = &g_file_pool[slot];
    memset(f, 0, sizeof(*f));
    f->used = 1;
    f->fd = (int)fd;
    f->readable = readable;
    f->writable = writable;
    return f;
}

int fclose(FILE *stream) {
    if (stream == NULL || !stream->used) return EOF;
    if (stream == stdin || stream == stdout || stream == stderr) {
        return 0;
    }
    int64_t rc = close(stream->fd);
    stream->used = 0;
    stream->fd = -1;
    if (rc < 0) {
        set_errno_from_rc(rc);
        return EOF;
    }
    return 0;
}

static void drop_read_buf(FILE *f) {
    f->rpos = 0;
    f->rlen = 0;
    f->has_unget = 0;
}

size_t fread(void *ptr, size_t size, size_t nmemb, FILE *stream) {
    if (stream == NULL || !stream->used || !stream->readable || size == 0 || nmemb == 0) {
        return 0;
    }
    size_t want = size * nmemb;
    unsigned char *dst = (unsigned char *)ptr;
    size_t done = 0;

    if (stream->has_unget && done < want) {
        dst[done++] = stream->unget_ch;
        stream->has_unget = 0;
    }

    while (done < want) {
        if (stream->rpos < stream->rlen) {
            size_t avail = stream->rlen - stream->rpos;
            size_t take = (want - done < avail) ? (want - done) : avail;
            memcpy(dst + done, stream->rbuf + stream->rpos, take);
            stream->rpos += take;
            done += take;
            continue;
        }
        if (want - done >= BUFSIZ) {
            int64_t n = read(stream->fd, dst + done, want - done);
            if (n < 0) {
                stream->err = 1;
                set_errno_from_rc(n);
                break;
            }
            if (n == 0) {
                stream->eof = 1;
                break;
            }
            done += (size_t)n;
        } else {
            int64_t n = read(stream->fd, stream->rbuf, BUFSIZ);
            if (n < 0) {
                stream->err = 1;
                set_errno_from_rc(n);
                break;
            }
            if (n == 0) {
                stream->eof = 1;
                break;
            }
            stream->rpos = 0;
            stream->rlen = (size_t)n;
        }
    }
    return done / size;
}

size_t fwrite(const void *ptr, size_t size, size_t nmemb, FILE *stream) {
    if (stream == NULL || !stream->used || !stream->writable || size == 0 || nmemb == 0) {
        return 0;
    }
    drop_read_buf(stream);
    size_t total = size * nmemb;
    int64_t n = write(stream->fd, ptr, total);
    if (n < 0) {
        stream->err = 1;
        set_errno_from_rc(n);
        return 0;
    }
    return (size_t)n / size;
}

int fseek(FILE *stream, long offset, int whence) {
    if (stream == NULL || !stream->used) return -1;
    int64_t adj = (int64_t)offset;
    if (whence == SEEK_CUR) {
        int64_t buffered = (int64_t)(stream->rlen - stream->rpos) + (stream->has_unget ? 1 : 0);
        adj -= buffered;
    }
    drop_read_buf(stream);
    int64_t rc = lseek(stream->fd, adj, whence);
    if (rc < 0) {
        stream->err = 1;
        set_errno_from_rc(rc);
        return -1;
    }
    stream->eof = 0;
    return 0;
}

long ftell(FILE *stream) {
    if (stream == NULL || !stream->used) return -1L;
    int64_t pos = lseek(stream->fd, 0, SEEK_CUR);
    if (pos < 0) {
        set_errno_from_rc(pos);
        return -1L;
    }
    int64_t buffered = (int64_t)(stream->rlen - stream->rpos) + (stream->has_unget ? 1 : 0);
    return (long)(pos - buffered);
}

void rewind(FILE *stream) {
    if (stream != NULL) {
        (void)fseek(stream, 0, SEEK_SET);
        clearerr(stream);
    }
}

int fflush(FILE *stream) {
    (void)stream;
    return 0;
}

int feof(FILE *stream) {
    return (stream != NULL) ? stream->eof : 1;
}

int ferror(FILE *stream) {
    return (stream != NULL) ? stream->err : 1;
}

void clearerr(FILE *stream) {
    if (stream != NULL) {
        stream->eof = 0;
        stream->err = 0;
    }
}

int fgetc(FILE *stream) {
    unsigned char ch;
    if (fread(&ch, 1, 1, stream) != 1) {
        return EOF;
    }
    return (int)ch;
}

int getc(FILE *stream) {
    return fgetc(stream);
}

int ungetc(int c, FILE *stream) {
    if (stream == NULL || c == EOF) return EOF;
    stream->unget_ch = (unsigned char)c;
    stream->has_unget = 1;
    stream->eof = 0;
    return (int)(unsigned char)c;
}

char *fgets(char *s, int size, FILE *stream) {
    if (s == NULL || size <= 0 || stream == NULL) return NULL;
    int i = 0;
    while (i < size - 1) {
        int c = fgetc(stream);
        if (c == EOF) {
            if (i == 0) return NULL;
            break;
        }
        s[i++] = (char)c;
        if (c == '\n') break;
    }
    s[i] = '\0';
    return s;
}

int fputc(int c, FILE *stream) {
    unsigned char ch = (unsigned char)c;
    if (fwrite(&ch, 1, 1, stream) != 1) return EOF;
    return (int)ch;
}

int putc(int c, FILE *stream) {
    return fputc(c, stream);
}

int fputs(const char *s, FILE *stream) {
    if (s == NULL) return EOF;
    size_t len = strlen(s);
    if (len == 0) return 0;
    return (fwrite(s, 1, len, stream) == len) ? (int)len : EOF;
}

int remove(const char *path) {
    int64_t rc = unlink(path);
    if (rc < 0) {
        set_errno_from_rc(rc);
        return -1;
    }
    return 0;
}

int rename(const char *old_path, const char *new_path) {
    int64_t rc = sys_rename(old_path, new_path);
    if (rc < 0) {
        set_errno_from_rc(rc);
        return -1;
    }
    return 0;
}

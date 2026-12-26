#include "lib/string.h"

#include <stdint.h>

void *memcpy(void *dest, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dest;
    const uint8_t *s = (const uint8_t *)src;
    size_t q = n >> 3;
    size_t r = n & 7u;
    if (q > 0) {
        __asm__ volatile("rep movsq"
                         : "+D"(d), "+S"(s), "+c"(q)
                         :
                         : "memory");
    }
    if (r > 0) {
        __asm__ volatile("rep movsb"
                         : "+D"(d), "+S"(s), "+c"(r)
                         :
                         : "memory");
    }
    return dest;
}

void *memset(void *s, int c, size_t n) {
    uint8_t *d = (uint8_t *)s;
    uint8_t val = (uint8_t)c;
    size_t q = n >> 3;
    size_t r = n & 7u;
    if (q > 0) {
        uint64_t pat = (uint64_t)val * 0x0101010101010101ULL;
        __asm__ volatile("rep stosq"
                         : "+D"(d), "+c"(q)
                         : "a"(pat)
                         : "memory");
    }
    if (r > 0) {
        __asm__ volatile("rep stosb"
                         : "+D"(d), "+c"(r)
                         : "a"(val)
                         : "memory");
    }
    return s;
}

void *memmove(void *dest, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dest;
    const uint8_t *s = (const uint8_t *)src;
    if (d == s || n == 0) {
        return dest;
    }
    if (d < s || d >= s + n) {
        return memcpy(dest, src, n);
    }
    /* Overlapping backward copy in 8-byte chunks without changing DF. */
    size_t rem = n;
    while (rem >= 8) {
        rem -= 8;
        uint64_t v;
        memcpy(&v, s + rem, 8);
        memcpy(d + rem, &v, 8);
    }
    while (rem > 0) {
        rem--;
        d[rem] = s[rem];
    }
    return dest;
}

int memcmp(const void *s1, const void *s2, size_t n) {
    const uint8_t *a = (const uint8_t *)s1;
    const uint8_t *b = (const uint8_t *)s2;
    for (size_t i = 0; i < n; i++) {
        if (a[i] != b[i]) {
            return (int)a[i] - (int)b[i];
        }
    }
    return 0;
}

size_t strlen(const char *s) {
    size_t len = 0;
    while (s[len] != '\0') {
        len++;
    }
    return len;
}

int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

int strncmp(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (a[i] != b[i]) {
            return (int)(unsigned char)a[i] - (int)(unsigned char)b[i];
        }
        if (a[i] == '\0') {
            return 0;
        }
    }
    return 0;
}

char *strcpy(char *dst, const char *src) {
    char *ret = dst;
    while ((*dst++ = *src++) != '\0') {
    }
    return ret;
}

char *strncpy(char *dst, const char *src, size_t n) {
    size_t i = 0;
    for (; i < n && src[i] != '\0'; i++) {
        dst[i] = src[i];
    }
    for (; i < n; i++) {
        dst[i] = '\0';
    }
    return dst;
}

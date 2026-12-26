#include "string.h"
#include "strings.h"

#include <ctype.h>
#include <stdint.h>
#include <stdlib.h>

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
    if (d == s || n == 0) return dest;
    if (d < s || d >= s + n) return memcpy(dest, src, n);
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
        if (a[i] != b[i]) return (int)a[i] - (int)b[i];
    }
    return 0;
}

size_t strlen(const char *s) {
    size_t len = 0;
    while (s[len] != '\0') len++;
    return len;
}

size_t strnlen(const char *s, size_t maxlen) {
    size_t len = 0;
    while (len < maxlen && s[len] != '\0') len++;
    return len;
}

int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

int strncmp(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (a[i] != b[i] || a[i] == '\0') {
            return (unsigned char)a[i] - (unsigned char)b[i];
        }
    }
    return 0;
}

int strcasecmp(const char *a, const char *b) {
    while (*a && tolower((unsigned char)*a) == tolower((unsigned char)*b)) {
        a++;
        b++;
    }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

int strncasecmp(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        int ca = tolower((unsigned char)a[i]);
        int cb = tolower((unsigned char)b[i]);
        if (ca != cb || a[i] == '\0') {
            return ca - cb;
        }
    }
    return 0;
}

char *strcpy(char *dst, const char *src) {
    char *orig = dst;
    while ((*dst++ = *src++) != '\0') {}
    return orig;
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

char *strcat(char *dst, const char *src) {
    char *d = dst;
    while (*d != '\0') d++;
    while ((*d++ = *src++) != '\0') {}
    return dst;
}

char *strncat(char *dst, const char *src, size_t n) {
    char *d = dst;
    while (*d != '\0') d++;
    size_t i = 0;
    while (i < n && src[i] != '\0') {
        *d++ = src[i++];
    }
    *d = '\0';
    return dst;
}

char *strchr(const char *s, int c) {
    char target = (char)c;
    for (; *s != '\0'; s++) {
        if (*s == target) return (char *)s;
    }
    return (target == '\0') ? (char *)s : NULL;
}

char *strrchr(const char *s, int c) {
    char target = (char)c;
    const char *last = NULL;
    for (; *s != '\0'; s++) {
        if (*s == target) last = s;
    }
    if (target == '\0') return (char *)s;
    return (char *)last;
}

char *strstr(const char *haystack, const char *needle) {
    if (*needle == '\0') return (char *)haystack;
    size_t nlen = strlen(needle);
    for (; *haystack != '\0'; haystack++) {
        if (*haystack == *needle && strncmp(haystack, needle, nlen) == 0) {
            return (char *)haystack;
        }
    }
    return NULL;
}

char *strdup(const char *s) {
    if (s == NULL) return NULL;
    size_t len = strlen(s) + 1;
    char *copy = (char *)malloc(len);
    if (copy != NULL) {
        memcpy(copy, s, len);
    }
    return copy;
}

char *strerror(int errnum) {
    switch (errnum) {
    case 0:  return "Success";
    case 2:  return "No such file or directory";
    case 5:  return "I/O error";
    case 9:  return "Bad file descriptor";
    case 11: return "Resource temporarily unavailable";
    case 12: return "Out of memory";
    case 13: return "Permission denied";
    case 14: return "Bad address";
    case 16: return "Device or resource busy";
    case 17: return "File exists";
    case 20: return "Not a directory";
    case 21: return "Is a directory";
    case 22: return "Invalid argument";
    case 24: return "Too many open files";
    case 30: return "Read-only file system";
    case 32: return "Broken pipe";
    case 34: return "Result too large";
    case 36: return "File name too long";
    case 38: return "Function not implemented";
    case 39: return "Directory not empty";
    default: return "Unknown error";
    }
}

size_t strspn(const char *s, const char *accept) {
    size_t n = 0;
    while (s[n] != '\0' && strchr(accept, s[n]) != NULL) n++;
    return n;
}

size_t strcspn(const char *s, const char *reject) {
    size_t n = 0;
    while (s[n] != '\0' && strchr(reject, s[n]) == NULL) n++;
    return n;
}

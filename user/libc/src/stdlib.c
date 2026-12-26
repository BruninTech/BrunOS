#include "stdlib.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include "brunos/syscall.h"
#include "string.h"

#define MAX_ATEXIT 32

struct block_hdr {
    size_t size;
    int    free;
    struct block_hdr *next;
};

static struct block_hdr *g_head = NULL;
static void (*g_atexit_funcs[MAX_ATEXIT])(void);
static int g_atexit_count = 0;
static uint32_t g_rand_state = 1u;

static size_t align16(size_t n) {
    return (n + 15u) & ~15u;
}

int atexit(void (*func)(void)) {
    if (func == NULL || g_atexit_count >= MAX_ATEXIT) {
        return -1;
    }
    g_atexit_funcs[g_atexit_count++] = func;
    return 0;
}

void exit(int status) {
    while (g_atexit_count > 0) {
        void (*fn)(void) = g_atexit_funcs[--g_atexit_count];
        if (fn != NULL) {
            fn();
        }
    }
    (void)syscall1(SYS_EXIT, (uint64_t)(int64_t)status);
    for (;;) {}
}

void abort(void) {
    exit(134);
}

void *malloc(size_t size) {
    if (size == 0) return NULL;
    size = align16(size);

    struct block_hdr *cur = g_head;
    struct block_hdr *prev = NULL;
    while (cur != NULL) {
        if (cur->free && cur->size >= size) {
            if (cur->size >= size + sizeof(struct block_hdr) + 16u) {
                struct block_hdr *rem = (struct block_hdr *)((uint8_t *)(cur + 1) + size);
                rem->size = cur->size - size - sizeof(struct block_hdr);
                rem->free = 1;
                rem->next = cur->next;
                cur->next = rem;
                cur->size = size;
            }
            cur->free = 0;
            return (void *)(cur + 1);
        }
        prev = cur;
        cur = cur->next;
    }

    size_t alloc_total = size + sizeof(struct block_hdr);
    if (alloc_total < 4096u) alloc_total = 4096u;
    int64_t raw = sys_sbrk((intptr_t)alloc_total);
    if (raw < 0) return NULL;

    struct block_hdr *blk = (struct block_hdr *)(uintptr_t)raw;
    blk->size = alloc_total - sizeof(struct block_hdr);
    blk->free = 0;
    blk->next = NULL;

    if (blk->size >= size + sizeof(struct block_hdr) + 16u) {
        struct block_hdr *rem = (struct block_hdr *)((uint8_t *)(blk + 1) + size);
        rem->size = blk->size - size - sizeof(struct block_hdr);
        rem->free = 1;
        rem->next = NULL;
        blk->next = rem;
        blk->size = size;
    }

    if (prev != NULL) {
        prev->next = blk;
    } else {
        g_head = blk;
    }
    return (void *)(blk + 1);
}

void *calloc(size_t nmemb, size_t size) {
    if (nmemb == 0 || size == 0 || nmemb > (SIZE_MAX / size)) return NULL;
    size_t total = nmemb * size;
    void *p = malloc(total);
    if (p) memset(p, 0, total);
    return p;
}

void *realloc(void *ptr, size_t new_size) {
    if (!ptr) return malloc(new_size);
    if (new_size == 0) {
        free(ptr);
        return NULL;
    }
    size_t need_sz = align16(new_size);
    struct block_hdr *hdr = ((struct block_hdr *)ptr) - 1;
    if (need_sz <= hdr->size) return ptr;

    /* Try merging with an adjacent free next block in-place. */
    if (hdr->next != NULL && hdr->next->free &&
        (uint8_t *)(hdr + 1) + hdr->size == (uint8_t *)hdr->next) {
        size_t combined = hdr->size + sizeof(struct block_hdr) + hdr->next->size;
        if (combined >= need_sz) {
            hdr->next = hdr->next->next;
            hdr->size = combined;
            if (hdr->size >= need_sz + sizeof(struct block_hdr) + 16u) {
                struct block_hdr *rem = (struct block_hdr *)((uint8_t *)(hdr + 1) + need_sz);
                rem->size = hdr->size - need_sz - sizeof(struct block_hdr);
                rem->free = 1;
                rem->next = hdr->next;
                hdr->next = rem;
                hdr->size = need_sz;
            }
            return ptr;
        }
    }

    /* Try extending the tail block via sys_sbrk in-place. */
    if (hdr->next == NULL) {
        size_t needed = need_sz - hdr->size;
        if (needed < 4096u) needed = 4096u;
        int64_t raw = sys_sbrk((intptr_t)needed);
        if (raw >= 0 && (uint8_t *)(hdr + 1) + hdr->size == (uint8_t *)(uintptr_t)raw) {
            hdr->size += needed;
            return ptr;
        }
        /* If sbrk succeeded at a non-contiguous address, fall through to copy. */
        if (raw >= 0) {
            struct block_hdr *blk = (struct block_hdr *)(uintptr_t)raw;
            blk->size = needed - sizeof(struct block_hdr);
            blk->free = 1;
            blk->next = NULL;
            hdr->next = blk;
        }
    }

    void *np = malloc(new_size);
    if (!np) return NULL;
    memcpy(np, ptr, hdr->size);
    free(ptr);
    return np;
}

void free(void *ptr) {
    if (!ptr) return;
    struct block_hdr *hdr = ((struct block_hdr *)ptr) - 1;
    hdr->free = 1;

    struct block_hdr *cur = g_head;
    while (cur != NULL && cur->next != NULL) {
        if (cur->free && cur->next->free &&
            (uint8_t *)(cur + 1) + cur->size == (uint8_t *)cur->next) {
            cur->size += sizeof(struct block_hdr) + cur->next->size;
            cur->next = cur->next->next;
        } else {
            cur = cur->next;
        }
    }
}

static int digit_val(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'z') return c - 'a' + 10;
    if (c >= 'A' && c <= 'Z') return c - 'A' + 10;
    return -1;
}

unsigned long strtoul(const char *nptr, char **endptr, int base) {
    const char *p = nptr;
    while (isspace((unsigned char)*p)) p++;

    int neg = 0;
    if (*p == '+') p++;
    else if (*p == '-') { neg = 1; p++; }

    if (base == 0) {
        if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
            base = 16;
            p += 2;
        } else if (p[0] == '0') {
            base = 8;
        } else {
            base = 10;
        }
    } else if (base == 16 && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        p += 2;
    }

    unsigned long val = 0;
    int any = 0;
    for (;;) {
        int d = digit_val((unsigned char)*p);
        if (d < 0 || d >= base) break;
        val = val * (unsigned long)base + (unsigned long)d;
        any = 1;
        p++;
    }

    if (endptr != NULL) {
        *endptr = (char *)(any ? p : nptr);
    }
    return neg ? (unsigned long)(-(long)val) : val;
}

long strtol(const char *nptr, char **endptr, int base) {
    const char *p = nptr;
    while (isspace((unsigned char)*p)) p++;

    int neg = 0;
    if (*p == '+') p++;
    else if (*p == '-') { neg = 1; p++; }

    char *end = NULL;
    unsigned long mag = strtoul(p, &end, base);
    if (end == p) {
        if (endptr != NULL) *endptr = (char *)nptr;
        return 0;
    }
    if (endptr != NULL) *endptr = end;
    return neg ? -(long)mag : (long)mag;
}

double strtod(const char *nptr, char **endptr) {
    const char *p = nptr;
    while (isspace((unsigned char)*p)) p++;

    double sign = 1.0;
    if (*p == '+') p++;
    else if (*p == '-') { sign = -1.0; p++; }

    double val = 0.0;
    int any = 0;
    while (isdigit((unsigned char)*p)) {
        val = val * 10.0 + (double)(*p - '0');
        any = 1;
        p++;
    }
    if (*p == '.') {
        p++;
        double frac = 0.1;
        while (isdigit((unsigned char)*p)) {
            val += (double)(*p - '0') * frac;
            frac *= 0.1;
            any = 1;
            p++;
        }
    }
    if (any && (*p == 'e' || *p == 'E')) {
        p++;
        int esign = 1;
        if (*p == '+') p++;
        else if (*p == '-') { esign = -1; p++; }
        int exp = 0;
        while (isdigit((unsigned char)*p)) {
            exp = exp * 10 + (*p - '0');
            p++;
        }
        double scale = 1.0;
        for (int i = 0; i < exp; i++) scale *= 10.0;
        if (esign > 0) val *= scale;
        else val /= scale;
    }
    if (endptr != NULL) {
        *endptr = (char *)(any ? p : nptr);
    }
    return sign * val;
}

int atoi(const char *s) {
    return (int)strtol(s, NULL, 10);
}

long atol(const char *s) {
    return strtol(s, NULL, 10);
}

double atof(const char *s) {
    return strtod(s, NULL);
}

int abs(int x) {
    return (x < 0) ? -x : x;
}

long labs(long x) {
    return (x < 0) ? -x : x;
}

static void swap_bytes(uint8_t *a, uint8_t *b, size_t size) {
    for (size_t i = 0; i < size; i++) {
        uint8_t tmp = a[i];
        a[i] = b[i];
        b[i] = tmp;
    }
}

void qsort(void *base, size_t nmemb, size_t size,
           int (*compar)(const void *, const void *)) {
    if (nmemb < 2 || size == 0) return;
    uint8_t *arr = (uint8_t *)base;
    /* Simple recursive quicksort (median-free middle pivot, safe for small-medium arrays). */
    size_t lo = 0;
    size_t hi = nmemb - 1;
    uint8_t *pivot_tmp = (uint8_t *)malloc(size);
    if (pivot_tmp == NULL) return;

    struct range { size_t l, r; };
    struct range stack[64];
    int sp = 0;
    stack[sp++] = (struct range){ lo, hi };

    while (sp > 0) {
        struct range cur = stack[--sp];
        if (cur.l >= cur.r) continue;
        size_t i = cur.l;
        size_t j = cur.r;
        size_t mid = cur.l + (cur.r - cur.l) / 2;
        memcpy(pivot_tmp, arr + mid * size, size);

        while (i <= j) {
            while (compar(arr + i * size, pivot_tmp) < 0) i++;
            while (compar(arr + j * size, pivot_tmp) > 0) j--;
            if (i <= j) {
                if (i != j) swap_bytes(arr + i * size, arr + j * size, size);
                i++;
                if (j == 0) break;
                j--;
            }
        }
        if (cur.l < j && sp < 64) stack[sp++] = (struct range){ cur.l, j };
        if (i < cur.r && sp < 64) stack[sp++] = (struct range){ i, cur.r };
    }
    free(pivot_tmp);
}

void *bsearch(const void *key, const void *base, size_t nmemb, size_t size,
              int (*compar)(const void *, const void *)) {
    const uint8_t *arr = (const uint8_t *)base;
    size_t lo = 0, hi = nmemb;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const void *elem = arr + mid * size;
        int c = compar(key, elem);
        if (c == 0) return (void *)elem;
        if (c < 0) hi = mid;
        else lo = mid + 1;
    }
    return NULL;
}

int rand(void) {
    g_rand_state = g_rand_state * 1103515245u + 12345u;
    return (int)((g_rand_state >> 16) & 0x7FFFu);
}

void srand(unsigned int seed) {
    g_rand_state = seed;
}

static int g_doom_use_disk = 0;

void brunos_set_doom_dir_disk(int use_disk) {
    g_doom_use_disk = use_disk;
}

char *getenv(const char *name) {
    if (name == NULL) return NULL;
    if (strcmp(name, "HOME") == 0) return g_doom_use_disk ? "/disk/doom" : "/doom";
    if (strcmp(name, "DOOMCONFIGDIR") == 0) return g_doom_use_disk ? "/disk/doom/" : "/doom/";
    return NULL;
}

int system(const char *command) {
    (void)command;
    return -1;
}

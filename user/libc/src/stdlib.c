#include "stdlib.h"

#include <stdint.h>
#include "brunos/syscall.h"
#include "string.h"

struct block_hdr {
    size_t size;
    int    free;
    struct block_hdr *next;
};

static struct block_hdr *g_head = NULL;

static size_t align16(size_t n) {
    return (n + 15u) & ~15u;
}

void exit(int status) {
    (void)syscall1(SYS_EXIT, (uint64_t)(int64_t)status);
    for (;;) {}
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
    struct block_hdr *hdr = ((struct block_hdr *)ptr) - 1;
    if (align16(new_size) <= hdr->size) return ptr;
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

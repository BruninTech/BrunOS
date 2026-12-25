#ifndef BRUNOS_MM_HEAP_H
#define BRUNOS_MM_HEAP_H

#include <stddef.h>

void heap_init(size_t initial_bytes);
void *kmalloc(size_t size);
void *kcalloc(size_t nmemb, size_t size);
void *krealloc(void *ptr, size_t new_size);
void kfree(void *ptr);

size_t heap_total_bytes(void);
size_t heap_used_bytes(void);
size_t heap_free_bytes(void);
size_t heap_alloc_count(void);

#endif

#ifndef BRUNOS_USER_STDLIB_H
#define BRUNOS_USER_STDLIB_H

#include <stddef.h>

void exit(int status) __attribute__((noreturn));
void *malloc(size_t size);
void *calloc(size_t nmemb, size_t size);
void *realloc(void *ptr, size_t new_size);
void free(void *ptr);

#endif

#ifndef BRUNOS_USER_UNISTD_H
#define BRUNOS_USER_UNISTD_H

#include <stddef.h>
#include <stdint.h>

int64_t write(int fd, const void *buf, size_t len);
uint64_t getpid(void);
void sleep_ms(uint64_t ms);
void yield(void);

#endif

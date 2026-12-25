#include "unistd.h"

#include "brunos/syscall.h"

int64_t write(int fd, const void *buf, size_t len) {
    return sys_write(fd, buf, len);
}

uint64_t getpid(void) {
    return sys_getpid();
}

void sleep_ms(uint64_t ms) {
    sys_sleep_ms(ms);
}

void yield(void) {
    sys_yield();
}

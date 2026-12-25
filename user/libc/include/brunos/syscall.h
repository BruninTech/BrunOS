#ifndef BRUNOS_USER_SYSCALL_H
#define BRUNOS_USER_SYSCALL_H

#include <stddef.h>
#include <stdint.h>

#define SYS_EXIT      0
#define SYS_WRITE     1
#define SYS_YIELD     2
#define SYS_SLEEP_MS  3
#define SYS_UPTIME_MS 4
#define SYS_GETPID    5
#define SYS_SBRK      6

#define BRUNOS_EBADF  9
#define BRUNOS_ENOMEM 12
#define BRUNOS_EFAULT 14
#define BRUNOS_EINVAL 22
#define BRUNOS_ENOSYS 38

static inline int64_t syscall0(uint64_t nr) {
    int64_t ret;
    __asm__ volatile("syscall"
                     : "=a"(ret)
                     : "a"(nr)
                     : "rcx", "r11", "memory");
    return ret;
}

static inline int64_t syscall1(uint64_t nr, uint64_t a1) {
    int64_t ret;
    __asm__ volatile("syscall"
                     : "=a"(ret)
                     : "a"(nr), "D"(a1)
                     : "rcx", "r11", "memory");
    return ret;
}

static inline int64_t syscall3(uint64_t nr, uint64_t a1, uint64_t a2, uint64_t a3) {
    int64_t ret;
    __asm__ volatile("syscall"
                     : "=a"(ret)
                     : "a"(nr), "D"(a1), "S"(a2), "d"(a3)
                     : "rcx", "r11", "memory");
    return ret;
}

static inline int64_t sys_write(int fd, const void *buf, size_t len) {
    return syscall3(SYS_WRITE, (uint64_t)fd, (uint64_t)(uintptr_t)buf, (uint64_t)len);
}

static inline void sys_yield(void) {
    (void)syscall0(SYS_YIELD);
}

static inline void sys_sleep_ms(uint64_t ms) {
    (void)syscall1(SYS_SLEEP_MS, ms);
}

static inline uint64_t sys_uptime_ms(void) {
    return (uint64_t)syscall0(SYS_UPTIME_MS);
}

static inline uint64_t sys_getpid(void) {
    return (uint64_t)syscall0(SYS_GETPID);
}

static inline int64_t sys_sbrk(intptr_t inc) {
    return syscall1(SYS_SBRK, (uint64_t)inc);
}

#endif

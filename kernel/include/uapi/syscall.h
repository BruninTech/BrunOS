#ifndef BRUNOS_UAPI_SYSCALL_H
#define BRUNOS_UAPI_SYSCALL_H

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

#endif

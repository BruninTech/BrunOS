#ifndef BRUNOS_USER_SYS_STAT_H
#define BRUNOS_USER_SYS_STAT_H

#include <sys/types.h>
#include "brunos/syscall.h"

static inline int __brunos_mkdir2(const char *path, mode_t mode) {
    (void)mode;
    return (int)sys_mkdir(path);
}

/* Note: unistd.h exposes BrunOS's 1-arg mkdir(path); sys/stat.h is included
 * by POSIX code (such as doomgeneric) expecting 2-arg mkdir(path, mode). */
#define mkdir(path, mode) __brunos_mkdir2((path), (mode))

#endif

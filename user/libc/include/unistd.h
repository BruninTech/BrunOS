#ifndef BRUNOS_USER_UNISTD_H
#define BRUNOS_USER_UNISTD_H

#include <stddef.h>
#include <stdint.h>
#include "brunos/fs.h"
#include "brunos/sysinfo.h"

int64_t open(const char *path, uint32_t flags);
int64_t read(int fd, void *buf, size_t len);
int64_t write(int fd, const void *buf, size_t len);
int64_t lseek(int fd, int64_t offset, int whence);
int64_t close(int fd);
int64_t stat(const char *path, struct vfs_stat *st);
int64_t readdir(int fd, struct vfs_dirent *ent);
int64_t mkdir(const char *path);
int64_t unlink(const char *path);
/* Note: 2-arg rename(old, new) is also declared in stdio.h with identical ABI. */
int64_t spawn(const char *path, const char *const *argv);
int64_t spawn_stdio(const char *path, const char *const *argv, const int stdio_fds[3]);
int64_t pipe(int fds[2], uint32_t flags);
int64_t waitpid(uint64_t pid, int *status_out);
int64_t sysinfo(struct brunos_sysinfo *info);
int64_t reboot(void);
int64_t kill(uint64_t pid, int status);

uint64_t getpid(void);
void sleep_ms(uint64_t ms);
void yield(void);

#endif

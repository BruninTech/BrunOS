#include "unistd.h"

#include "brunos/syscall.h"

int64_t open(const char *path, uint32_t flags) {
    return sys_open(path, flags);
}

int64_t read(int fd, void *buf, size_t len) {
    return sys_read(fd, buf, len);
}

int64_t write(int fd, const void *buf, size_t len) {
    return sys_write(fd, buf, len);
}

int64_t lseek(int fd, int64_t offset, int whence) {
    return sys_seek(fd, offset, whence);
}

int64_t close(int fd) {
    return sys_close(fd);
}

int64_t stat(const char *path, struct vfs_stat *st) {
    return sys_stat(path, st);
}

int64_t readdir(int fd, struct vfs_dirent *ent) {
    return sys_readdir(fd, ent);
}

int64_t mkdir(const char *path) {
    return sys_mkdir(path);
}

int64_t unlink(const char *path) {
    return sys_unlink(path);
}

int64_t rename(const char *old_path, const char *new_path) {
    return sys_rename(old_path, new_path);
}

int64_t spawn(const char *path, const char *const *argv) {
    return sys_spawn(path, argv);
}

int64_t spawn_stdio(const char *path, const char *const *argv, const int stdio_fds[3]) {
    return sys_spawn_stdio(path, argv, stdio_fds);
}

int64_t pipe(int fds[2], uint32_t flags) {
    return sys_pipe(fds, flags);
}

int64_t waitpid(uint64_t pid, int *status_out) {
    return sys_wait(pid, status_out);
}

int64_t sysinfo(struct brunos_sysinfo *info) {
    return sys_sysinfo(info);
}

int64_t reboot(void) {
    return sys_reboot();
}

int64_t kill(uint64_t pid, int status) {
    return sys_kill(pid, status);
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

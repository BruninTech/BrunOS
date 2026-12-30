#ifndef BRUNOS_USER_SYSCALL_H
#define BRUNOS_USER_SYSCALL_H

#include <stddef.h>
#include <stdint.h>
#include "brunos/audio.h"
#include "brunos/fs.h"
#include "brunos/gui.h"
#include "brunos/hwinfo.h"
#include "brunos/input_diag.h"
#include "brunos/proc.h"
#include "brunos/sysinfo.h"
#include "brunos/theme.h"
#include "brunos/time.h"

#define SYS_EXIT      0
#define SYS_WRITE     1
#define SYS_YIELD     2
#define SYS_SLEEP_MS  3
#define SYS_UPTIME_MS 4
#define SYS_GETPID    5
#define SYS_SBRK      6
#define SYS_OPEN      7
#define SYS_READ      8
#define SYS_SEEK      9
#define SYS_CLOSE     10
#define SYS_STAT      11
#define SYS_READDIR   12
#define SYS_MKDIR     13
#define SYS_UNLINK    14
#define SYS_RENAME    15
#define SYS_SPAWN     16
#define SYS_WAIT      17
#define SYS_SYSINFO     18
#define SYS_REBOOT      19
#define SYS_KILL        20
#define SYS_WIN_CREATE  21
#define SYS_WIN_DESTROY 22
#define SYS_WIN_PRESENT 23
#define SYS_WIN_EVENT   24
#define SYS_PIPE        25
#define SYS_SPAWN_STDIO 26
#define SYS_DESKTOP       27
#define SYS_WALLPAPER     28
#define SYS_SIGINT_IGNORE 29
#define SYS_AUDIO_OPEN    30
#define SYS_AUDIO_WRITE   31
#define SYS_AUDIO_CTL     32
#define SYS_AUDIO_CLOSE   33
#define SYS_TIME_CTL      34
#define SYS_HWINFO        35
#define SYS_INPUT_DIAG    36
#define SYS_PROC_LIST     37
#define SYS_THEME_CTL     38

#define BRUNOS_ENOENT       2
#define BRUNOS_ENOEXEC      8
#define BRUNOS_EBADF        9
#define BRUNOS_ECHILD       10
#define BRUNOS_EAGAIN       11
#define BRUNOS_ENOMEM       12
#define BRUNOS_EACCES       13
#define BRUNOS_EFAULT       14
#define BRUNOS_EBUSY        16
#define BRUNOS_EEXIST       17
#define BRUNOS_EXDEV        18
#define BRUNOS_ENOTDIR      20
#define BRUNOS_EISDIR       21
#define BRUNOS_EINVAL       22
#define BRUNOS_EMFILE       24
#define BRUNOS_EROFS        30
#define BRUNOS_EPIPE        32
#define BRUNOS_ENAMETOOLONG 36
#define BRUNOS_ENOSYS       38
#define BRUNOS_ENOTEMPTY    39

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

static inline int64_t syscall2(uint64_t nr, uint64_t a1, uint64_t a2) {
    int64_t ret;
    __asm__ volatile("syscall"
                     : "=a"(ret)
                     : "a"(nr), "D"(a1), "S"(a2)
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

static inline int64_t sys_open(const char *path, uint32_t flags) {
    return syscall2(SYS_OPEN, (uint64_t)(uintptr_t)path, (uint64_t)flags);
}

static inline int64_t sys_read(int fd, void *buf, size_t len) {
    return syscall3(SYS_READ, (uint64_t)fd, (uint64_t)(uintptr_t)buf, (uint64_t)len);
}

static inline int64_t sys_seek(int fd, int64_t offset, int whence) {
    return syscall3(SYS_SEEK, (uint64_t)fd, (uint64_t)offset, (uint64_t)whence);
}

static inline int64_t sys_close(int fd) {
    return syscall1(SYS_CLOSE, (uint64_t)fd);
}

static inline int64_t sys_stat(const char *path, struct vfs_stat *st) {
    return syscall2(SYS_STAT, (uint64_t)(uintptr_t)path, (uint64_t)(uintptr_t)st);
}

static inline int64_t sys_readdir(int fd, struct vfs_dirent *ent) {
    return syscall2(SYS_READDIR, (uint64_t)fd, (uint64_t)(uintptr_t)ent);
}

static inline int64_t sys_mkdir(const char *path) {
    return syscall1(SYS_MKDIR, (uint64_t)(uintptr_t)path);
}

static inline int64_t sys_unlink(const char *path) {
    return syscall1(SYS_UNLINK, (uint64_t)(uintptr_t)path);
}

static inline int64_t sys_rename(const char *old_path, const char *new_path) {
    return syscall2(SYS_RENAME, (uint64_t)(uintptr_t)old_path, (uint64_t)(uintptr_t)new_path);
}

static inline int64_t sys_spawn(const char *path, const char *const *argv) {
    return syscall2(SYS_SPAWN, (uint64_t)(uintptr_t)path, (uint64_t)(uintptr_t)argv);
}

static inline int64_t sys_wait(uint64_t pid, int *status_out) {
    return syscall2(SYS_WAIT, pid, (uint64_t)(uintptr_t)status_out);
}

static inline int64_t sys_sysinfo(struct brunos_sysinfo *info) {
    return syscall1(SYS_SYSINFO, (uint64_t)(uintptr_t)info);
}

static inline int64_t sys_reboot(void) {
    return syscall0(SYS_REBOOT);
}

static inline int64_t sys_kill(uint64_t pid, int status) {
    return syscall2(SYS_KILL, pid, (uint64_t)status);
}

static inline int64_t sys_win_create(const struct win_create_req *req, struct win_info *out) {
    return syscall2(SYS_WIN_CREATE, (uint64_t)(uintptr_t)req, (uint64_t)(uintptr_t)out);
}

static inline int64_t sys_win_destroy(uint32_t win_id) {
    return syscall1(SYS_WIN_DESTROY, (uint64_t)win_id);
}

static inline int64_t sys_win_present(uint32_t win_id, const struct win_rect *damage) {
    return syscall2(SYS_WIN_PRESENT, (uint64_t)win_id, (uint64_t)(uintptr_t)damage);
}

static inline int64_t sys_win_event(uint32_t win_id, struct win_event *out, uint32_t wait_ms) {
    return syscall3(SYS_WIN_EVENT, (uint64_t)win_id, (uint64_t)(uintptr_t)out, (uint64_t)wait_ms);
}

static inline int64_t sys_pipe(int fds[2], uint32_t flags) {
    return syscall2(SYS_PIPE, (uint64_t)(uintptr_t)fds, (uint64_t)flags);
}

static inline int64_t sys_spawn_stdio(const char *path, const char *const *argv,
                                      const int stdio_fds[3]) {
    return syscall3(SYS_SPAWN_STDIO, (uint64_t)(uintptr_t)path,
                    (uint64_t)(uintptr_t)argv, (uint64_t)(uintptr_t)stdio_fds);
}

static inline int64_t sys_desktop(void) {
    return syscall0(SYS_DESKTOP);
}

static inline int64_t sys_wallpaper(const struct wallpaper_req *req) {
    return syscall1(SYS_WALLPAPER, (uint64_t)(uintptr_t)req);
}

static inline int64_t sys_sigint_ignore(int ignore) {
    return syscall1(SYS_SIGINT_IGNORE, (uint64_t)(ignore != 0));
}

static inline int64_t sys_audio_open(const struct audio_params *params) {
    return syscall1(SYS_AUDIO_OPEN, (uint64_t)(uintptr_t)params);
}

static inline int64_t sys_audio_write(int handle, const void *buf, size_t len) {
    return syscall3(SYS_AUDIO_WRITE, (uint64_t)(int64_t)handle,
                    (uint64_t)(uintptr_t)buf, (uint64_t)len);
}

static inline int64_t sys_audio_ctl(int handle, uint32_t cmd, uint64_t arg) {
    return syscall3(SYS_AUDIO_CTL, (uint64_t)(int64_t)handle, (uint64_t)cmd, arg);
}

static inline int64_t sys_audio_close(int handle) {
    return syscall1(SYS_AUDIO_CLOSE, (uint64_t)(int64_t)handle);
}

static inline int64_t sys_time_ctl(uint32_t op, struct brunos_time_info *info) {
    return syscall2(SYS_TIME_CTL, (uint64_t)op, (uint64_t)(uintptr_t)info);
}

static inline int64_t sys_hwinfo(struct brunos_hwinfo *info) {
    return syscall1(SYS_HWINFO, (uint64_t)(uintptr_t)info);
}

static inline int64_t sys_input_diag(struct brunos_input_diag *out, int reset) {
    return syscall2(SYS_INPUT_DIAG, (uint64_t)(uintptr_t)out, (uint64_t)(reset != 0));
}

static inline int64_t sys_proc_list(struct brunos_proc_snapshot *out) {
    return syscall1(SYS_PROC_LIST, (uint64_t)(uintptr_t)out);
}

static inline int64_t sys_theme_ctl(uint32_t op, struct brunos_theme *theme) {
    return syscall2(SYS_THEME_CTL, (uint64_t)op, (uint64_t)(uintptr_t)theme);
}

#endif

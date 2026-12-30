#ifndef BRUNOS_UAPI_SYSCALL_H
#define BRUNOS_UAPI_SYSCALL_H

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

#endif

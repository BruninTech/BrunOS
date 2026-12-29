#ifndef BRUNOS_USER_PROC_H
#define BRUNOS_USER_PROC_H

#include <stdint.h>

#define BRUNOS_PROC_MAX   64u

#define PROC_FLAG_USER    (1u << 0)
#define PROC_FLAG_KERNEL  (1u << 1)
#define PROC_FLAG_IDLE    (1u << 2)

#define PROC_STATE_READY    0u
#define PROC_STATE_RUNNING  1u
#define PROC_STATE_SLEEPING 2u
#define PROC_STATE_DEAD     3u

struct brunos_proc_entry {
    uint64_t pid;
    char     name[24];
    uint32_t state;
    uint32_t flags;
    uint64_t cpu_ticks;
    uint64_t mem_bytes;
    uint32_t open_files;
    uint32_t window_count;
};

struct brunos_proc_snapshot {
    uint64_t uptime_ms;
    uint64_t total_ticks;
    uint64_t idle_ticks;
    uint64_t total_mem_bytes;
    uint64_t free_mem_bytes;
    uint32_t total_windows;
    uint32_t count;
    struct brunos_proc_entry procs[BRUNOS_PROC_MAX];
};

int64_t proc_list(struct brunos_proc_snapshot *out);

#endif

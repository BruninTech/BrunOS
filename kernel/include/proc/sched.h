#ifndef BRUNOS_PROC_SCHED_H
#define BRUNOS_PROC_SCHED_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "fs/vfs.h"
#include "mm/vmm.h"
#include "uapi/proc.h"

typedef void (*thread_fn_t)(void *arg);

enum thread_state {
    THREAD_READY    = 0,
    THREAD_RUNNING  = 1,
    THREAD_SLEEPING = 2,
    THREAD_DEAD     = 3
};

void sched_init(void);
uint64_t thread_create(const char *name, thread_fn_t entry, void *arg);
uint64_t thread_create_user(const char *name,
                            struct vmm_space *space,
                            uint64_t entry,
                            uint64_t user_rsp,
                            uint64_t brk_base,
                            uint64_t user_argc,
                            uint64_t user_argv,
                            struct vfs_file *const stdio[3]);
void sched_start(void) __attribute__((noreturn));

void thread_yield(void);
void thread_sleep_ms(uint64_t ms);
void thread_exit(void) __attribute__((noreturn));
void thread_exit_with_status(int status) __attribute__((noreturn));
bool thread_join(uint64_t tid);
bool thread_join_status(uint64_t tid, int *out_status);
bool thread_try_join_status(uint64_t tid, int *out_status);
bool thread_kill(uint64_t tid, int status);
void thread_set_ignore_sigint(bool ignore);
bool thread_ignores_sigint(uint64_t tid);
bool thread_current_killed(void);
void thread_exit_if_killed(void);

struct vmm_space *thread_current_space(void);
struct vfs_file **thread_current_fds(void);
uint64_t thread_sbrk(intptr_t increment);

void sched_reap_zombies(void);
void sched_tick(bool from_user);

uint64_t thread_current_id(void);
const char *thread_current_name(void);
uint64_t sched_context_switches(void);
uint64_t sched_preempt_count(void);
uint64_t sched_active_thread_count(void);
uint64_t sched_reaped_count(void);
uint64_t sched_stack_slot_count(void);
void sched_snapshot_procs(struct brunos_proc_snapshot *out);
bool thread_is_user(uint64_t tid, bool *out_found);

#endif

#ifndef BRUNOS_PROC_SCHED_H
#define BRUNOS_PROC_SCHED_H

#include <stdbool.h>
#include <stdint.h>

typedef void (*thread_fn_t)(void *arg);

enum thread_state {
    THREAD_READY    = 0,
    THREAD_RUNNING  = 1,
    THREAD_SLEEPING = 2,
    THREAD_DEAD     = 3
};

void sched_init(void);
uint64_t thread_create(const char *name, thread_fn_t entry, void *arg);
void sched_start(void) __attribute__((noreturn));

void thread_yield(void);
void thread_sleep_ms(uint64_t ms);
void thread_exit(void) __attribute__((noreturn));
bool thread_join(uint64_t tid);

void sched_reap_zombies(void);
void sched_tick(void);

uint64_t thread_current_id(void);
const char *thread_current_name(void);
uint64_t sched_context_switches(void);
uint64_t sched_preempt_count(void);
uint64_t sched_active_thread_count(void);
uint64_t sched_reaped_count(void);
uint64_t sched_stack_slot_count(void);

#endif

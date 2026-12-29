#include "proc/sched.h"

#include <stddef.h>
#include "arch/fpu.h"
#include "audio/mixer.h"
#include "arch/gdt.h"
#include "arch/panic.h"
#include "arch/spinlock.h"
#include "drivers/pit.h"
#include "gui/compositor.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "mm/pmm.h"
#include "mm/vmm.h"
#include "proc/syscall.h"

#define SCHED_TIME_SLICE_MS 10u
#define KSTACK_MAX_SLOTS    256u
#define KSTACK_PAGES        4u /* 16 KiB usable stack per thread */
#define KSTACK_SLOT_PAGES   (1u + KSTACK_PAGES) /* 1 unmapped guard page + 4 stack pages */
#define KSTACK_SLOT_SIZE    ((uint64_t)KSTACK_SLOT_PAGES * PAGE_SIZE)
#define EXIT_HIST_SIZE      64u
#define USER_BRK_LIMIT      0x0000500000000000ULL

struct thread {
    /* Must remain at offset 0 for 16-byte alignment required by fxsave/fxrstor. */
    uint8_t fpu_state[FPU_STATE_SIZE] __attribute__((aligned(16)));
    uint64_t tid;
    char name[24];
    enum thread_state state;
    uint64_t rsp;
    uint64_t stack_top;
    uint32_t stack_slot;
    uint64_t wake_ms;
    uint32_t slice_remaining;
    uint64_t cpu_ticks;
    bool is_user;
    struct vmm_space *space;
    uint64_t user_entry;
    uint64_t user_rsp;
    uint64_t user_argc;
    uint64_t user_argv;
    uint64_t brk_base;
    uint64_t brk_cur;
    struct vfs_file *fds[VFS_MAX_FDS];
    volatile bool killed;
    bool ignore_sigint;
    int kill_status;
    int exit_status;
    struct thread *all_next;
    struct thread *ready_next;
};

struct exit_record {
    uint64_t tid;
    int status;
    bool valid;
};

extern void context_switch(uint64_t *old_rsp, uint64_t new_rsp);
extern void context_enter(uint64_t new_rsp) __attribute__((noreturn));
extern void thread_trampoline(void);
extern void user_thread_trampoline(void);
extern void enter_userspace(uint64_t entry_rip, uint64_t user_rsp,
                            uint64_t argc, uint64_t argv) __attribute__((noreturn));

static spinlock_t g_sched_lock = SPINLOCK_INIT;
static volatile bool g_started = false;

static struct thread *g_all_list = NULL;
static struct thread *g_ready_head = NULL;
static struct thread *g_ready_tail = NULL;
static struct thread *g_current = NULL;
static struct thread *g_idle = NULL;

static uint64_t g_next_tid = 0;
static uint64_t g_context_switches = 0;
static uint64_t g_preempt_count = 0;
static uint64_t g_reaped_count = 0;
static uint64_t g_total_ticks = 0;
static uint64_t g_idle_ticks = 0;

static struct exit_record g_exit_hist[EXIT_HIST_SIZE];
static uint32_t g_exit_hist_idx = 0;

static uint8_t g_kstack_bitmap[KSTACK_MAX_SLOTS / 8u];
static spinlock_t g_kstack_lock = SPINLOCK_INIT;

static inline uint64_t align_up_page(uint64_t val) {
    return (val + PAGE_SIZE - 1ULL) & ~(PAGE_SIZE - 1ULL);
}

static bool kstack_alloc(uint32_t *out_slot, uint64_t *out_top) {
    uint64_t flags = spin_lock_irqsave(&g_kstack_lock);
    uint32_t slot = KSTACK_MAX_SLOTS;
    for (uint32_t i = 0; i < KSTACK_MAX_SLOTS; i++) {
        if ((g_kstack_bitmap[i >> 3] & (uint8_t)(1u << (i & 7u))) == 0) {
            g_kstack_bitmap[i >> 3] |= (uint8_t)(1u << (i & 7u));
            slot = i;
            break;
        }
    }
    spin_unlock_irqrestore(&g_kstack_lock, flags);

    if (slot == KSTACK_MAX_SLOTS) {
        return false;
    }

    uint64_t slot_base = KSTACK_REGION_BASE + (uint64_t)slot * KSTACK_SLOT_SIZE;
    /* Page 0 of the slot remains UNMAPPED as a stack overflow guard page. */
    uint64_t stack_base = slot_base + PAGE_SIZE;
    uint64_t map_flags = VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE | VMM_FLAG_NX;

    for (uint32_t p = 0; p < KSTACK_PAGES; p++) {
        uint64_t phys = pmm_alloc_page_zeroed();
        if (phys == 0 || !vmm_map_page(vmm_kernel_space(),
                                       stack_base + (uint64_t)p * PAGE_SIZE,
                                       phys, map_flags)) {
            if (phys != 0) {
                pmm_free_page(phys);
            }
            for (uint32_t j = 0; j < p; j++) {
                uint64_t old_phys = 0;
                if (vmm_unmap_page(vmm_kernel_space(),
                                   stack_base + (uint64_t)j * PAGE_SIZE, &old_phys)) {
                    pmm_free_page(old_phys);
                }
            }
            flags = spin_lock_irqsave(&g_kstack_lock);
            g_kstack_bitmap[slot >> 3] &= (uint8_t)~(1u << (slot & 7u));
            spin_unlock_irqrestore(&g_kstack_lock, flags);
            return false;
        }
    }

    *out_slot = slot;
    *out_top = slot_base + KSTACK_SLOT_SIZE;
    return true;
}

static void kstack_free(uint32_t slot) {
    if (slot >= KSTACK_MAX_SLOTS) {
        kernel_panic("kstack_free: invalid stack slot");
    }

    uint64_t slot_base = KSTACK_REGION_BASE + (uint64_t)slot * KSTACK_SLOT_SIZE;
    uint64_t stack_base = slot_base + PAGE_SIZE;

    for (uint32_t p = 0; p < KSTACK_PAGES; p++) {
        uint64_t phys = 0;
        if (!vmm_unmap_page(vmm_kernel_space(),
                            stack_base + (uint64_t)p * PAGE_SIZE, &phys)) {
            kernel_panic("kstack_free: stack page not mapped");
        }
        pmm_free_page(phys);
    }

    uint64_t flags = spin_lock_irqsave(&g_kstack_lock);
    g_kstack_bitmap[slot >> 3] &= (uint8_t)~(1u << (slot & 7u));
    spin_unlock_irqrestore(&g_kstack_lock, flags);
}

static void ready_push_locked(struct thread *t) {
    t->ready_next = NULL;
    if (g_ready_tail != NULL) {
        g_ready_tail->ready_next = t;
    } else {
        g_ready_head = t;
    }
    g_ready_tail = t;
}

static struct thread *ready_pop_locked(void) {
    struct thread *t = g_ready_head;
    if (t == NULL) {
        return NULL;
    }
    g_ready_head = t->ready_next;
    if (g_ready_head == NULL) {
        g_ready_tail = NULL;
    }
    t->ready_next = NULL;
    return t;
}

static void copy_name(char dst[24], const char *src) {
    size_t i = 0;
    if (src != NULL) {
        while (i < 23 && src[i] != '\0') {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = '\0';
}

static void record_exit_locked(uint64_t tid, int status) {
    g_exit_hist[g_exit_hist_idx].tid = tid;
    g_exit_hist[g_exit_hist_idx].status = status;
    g_exit_hist[g_exit_hist_idx].valid = true;
    g_exit_hist_idx = (g_exit_hist_idx + 1u) % EXIT_HIST_SIZE;
}

static void idle_thread_entry(void *arg) {
    (void)arg;
    for (;;) {
        sched_reap_zombies();
        __asm__ volatile("sti; hlt");
    }
}

void thread_entry_wrapper(thread_fn_t entry, void *arg) {
    /* First time this thread runs: release g_sched_lock and enable interrupts. */
    spin_unlock_irqrestore(&g_sched_lock, 0x202ULL);
    entry(arg);
    thread_exit();
}

void user_thread_entry_wrapper(void) {
    struct thread *t = g_current;
    uint64_t entry = t->user_entry;
    uint64_t user_rsp = t->user_rsp;
    uint64_t user_argc = t->user_argc;
    uint64_t user_argv = t->user_argv;
    struct vmm_space *space = t->space;

    vmm_switch_space(space);
    gdt_set_rsp0(t->stack_top);
    syscall_set_kernel_rsp(t->stack_top);

    /* Release g_sched_lock while keeping IF=0 until iretq restores 0x202. */
    spin_unlock_irqrestore(&g_sched_lock, 0x002ULL);
    enter_userspace(entry, user_rsp, user_argc, user_argv);
}

static void wake_sleepers_locked(uint64_t now_ms) {
    struct thread *t = g_all_list;
    while (t != NULL) {
        if (t->state == THREAD_SLEEPING && now_ms >= t->wake_ms) {
            t->state = THREAD_READY;
            t->wake_ms = 0;
            if (t != g_idle) {
                ready_push_locked(t);
            }
        }
        t = t->all_next;
    }
}

static void schedule_locked(void) {
    struct thread *prev = g_current;
    struct thread *next = ready_pop_locked();

    if (next == NULL) {
        if (prev != NULL && prev->state == THREAD_RUNNING) {
            prev->slice_remaining = SCHED_TIME_SLICE_MS;
            return;
        }
        next = g_idle;
    }

    if (next == prev) {
        prev->state = THREAD_RUNNING;
        prev->slice_remaining = SCHED_TIME_SLICE_MS;
        return;
    }

    if (prev != NULL && prev->state == THREAD_RUNNING && prev != g_idle) {
        prev->state = THREAD_READY;
        ready_push_locked(prev);
    } else if (prev == g_idle && prev->state == THREAD_RUNNING) {
        prev->state = THREAD_READY;
    }

    next->state = THREAD_RUNNING;
    next->slice_remaining = SCHED_TIME_SLICE_MS;
    g_current = next;
    g_context_switches++;

    /* Save/restore FPU + SSE state across every context switch. */
    fpu_save(prev->fpu_state);
    fpu_restore(next->fpu_state);

    /* Switch address space when moving between processes or kernel threads. */
    struct vmm_space *prev_space = prev->space ? prev->space : vmm_kernel_space();
    struct vmm_space *next_space = next->space ? next->space : vmm_kernel_space();
    if (next_space != prev_space) {
        vmm_switch_space(next_space);
    }

    gdt_set_rsp0(next->stack_top);
    syscall_set_kernel_rsp(next->stack_top);

    context_switch(&prev->rsp, next->rsp);
}

void sched_init(void) {
    memset(g_kstack_bitmap, 0, sizeof(g_kstack_bitmap));
    memset(g_exit_hist, 0, sizeof(g_exit_hist));
    g_exit_hist_idx = 0;
    g_all_list = NULL;
    g_ready_head = NULL;
    g_ready_tail = NULL;
    g_current = NULL;
    g_idle = NULL;
    g_next_tid = 0;
    g_context_switches = 0;
    g_preempt_count = 0;
    g_reaped_count = 0;
    g_total_ticks = 0;
    g_idle_ticks = 0;
    g_started = false;

    uint64_t idle_tid = thread_create("idle", idle_thread_entry, NULL);
    if (idle_tid == UINT64_MAX) {
        kernel_panic("sched_init: failed to create idle thread");
    }

    /* Detach idle from the normal ready queue; scheduler picks it as fallback. */
    g_idle = ready_pop_locked();
    if (g_idle == NULL) {
        kernel_panic("sched_init: idle thread missing from ready queue");
    }
}

static struct thread *alloc_thread_base(const char *name) {
    struct thread *t = (struct thread *)kmalloc(sizeof(struct thread));
    if (t == NULL) {
        return NULL;
    }
    if (((uintptr_t)t & 0xFULL) != 0) {
        kernel_panic("sched: thread control block is not 16-byte aligned for fxsave");
    }

    uint32_t slot = 0;
    uint64_t stack_top = 0;
    if (!kstack_alloc(&slot, &stack_top)) {
        kfree(t);
        return NULL;
    }

    memset(t, 0, sizeof(*t));
    fpu_init_state(t->fpu_state);
    copy_name(t->name, name);
    t->state = THREAD_READY;
    t->stack_slot = slot;
    t->stack_top = stack_top;
    t->slice_remaining = SCHED_TIME_SLICE_MS;
    return t;
}

uint64_t thread_create(const char *name, thread_fn_t entry, void *arg) {
    if (entry == NULL) {
        return UINT64_MAX;
    }

    struct thread *t = alloc_thread_base(name);
    if (t == NULL) {
        return UINT64_MAX;
    }

    uint64_t *sp = (uint64_t *)(uintptr_t)t->stack_top;
    *(--sp) = (uint64_t)(uintptr_t)thread_trampoline;
    *(--sp) = 0;                          /* rbp */
    *(--sp) = 0;                          /* rbx */
    *(--sp) = (uint64_t)(uintptr_t)entry; /* r12 */
    *(--sp) = (uint64_t)(uintptr_t)arg;   /* r13 */
    *(--sp) = 0;                          /* r14 */
    *(--sp) = 0;                          /* r15 */
    t->rsp = (uint64_t)(uintptr_t)sp;

    uint64_t flags = spin_lock_irqsave(&g_sched_lock);
    t->tid = g_next_tid++;
    t->all_next = g_all_list;
    g_all_list = t;
    ready_push_locked(t);
    uint64_t tid = t->tid;
    spin_unlock_irqrestore(&g_sched_lock, flags);

    return tid;
}

uint64_t thread_create_user(const char *name,
                            struct vmm_space *space,
                            uint64_t entry,
                            uint64_t user_rsp,
                            uint64_t brk_base,
                            uint64_t user_argc,
                            uint64_t user_argv,
                            struct vfs_file *const stdio[3]) {
    if (space == NULL) {
        return UINT64_MAX;
    }

    struct thread *t = alloc_thread_base(name);
    if (t == NULL) {
        return UINT64_MAX;
    }

    t->is_user = true;
    t->space = space;
    t->user_entry = entry;
    t->user_rsp = user_rsp;
    t->user_argc = user_argc;
    t->user_argv = user_argv;
    t->brk_base = brk_base;
    t->brk_cur = brk_base;
    vfs_init_stdio(t->fds);
    if (stdio != NULL) {
        for (int i = 0; i < 3; i++) {
            if (stdio[i] != NULL) {
                t->fds[i] = stdio[i];
            }
        }
    }

    uint64_t *sp = (uint64_t *)(uintptr_t)t->stack_top;
    *(--sp) = (uint64_t)(uintptr_t)user_thread_trampoline;
    *(--sp) = 0; /* rbp */
    *(--sp) = 0; /* rbx */
    *(--sp) = 0; /* r12 */
    *(--sp) = 0; /* r13 */
    *(--sp) = 0; /* r14 */
    *(--sp) = 0; /* r15 */
    t->rsp = (uint64_t)(uintptr_t)sp;

    uint64_t flags = spin_lock_irqsave(&g_sched_lock);
    t->tid = g_next_tid++;
    t->all_next = g_all_list;
    g_all_list = t;
    ready_push_locked(t);
    uint64_t tid = t->tid;
    spin_unlock_irqrestore(&g_sched_lock, flags);

    return tid;
}

void sched_start(void) {
    (void)spin_lock_irqsave(&g_sched_lock);
    struct thread *next = ready_pop_locked();
    if (next == NULL) {
        next = g_idle;
    }
    if (next == NULL) {
        kernel_panic("sched_start: no thread available to run");
    }

    next->state = THREAD_RUNNING;
    next->slice_remaining = SCHED_TIME_SLICE_MS;
    g_current = next;
    g_started = true;
    g_context_switches++;

    fpu_restore(next->fpu_state);
    if (next->space != NULL) {
        vmm_switch_space(next->space);
    }
    gdt_set_rsp0(next->stack_top);
    syscall_set_kernel_rsp(next->stack_top);

    /* Abandon Limine's boot stack permanently and enter the first thread. */
    context_enter(next->rsp);
}

void sched_tick(bool from_user) {
    if (!g_started) {
        return;
    }

    uint64_t flags = spin_lock_irqsave(&g_sched_lock);
    wake_sleepers_locked(pit_uptime_ms());

    if (g_current == NULL) {
        spin_unlock_irqrestore(&g_sched_lock, flags);
        return;
    }

    g_total_ticks++;
    g_current->cpu_ticks++;
    if (g_current == g_idle) {
        g_idle_ticks++;
        if (g_ready_head != NULL) {
            g_preempt_count++;
            schedule_locked();
        }
        spin_unlock_irqrestore(&g_sched_lock, flags);
        return;
    }

    if (g_current->slice_remaining > 0) {
        g_current->slice_remaining--;
    }
    if (g_current->slice_remaining == 0) {
        if (g_ready_head != NULL) {
            g_preempt_count++;
            schedule_locked();
        } else {
            g_current->slice_remaining = SCHED_TIME_SLICE_MS;
        }
    }

    spin_unlock_irqrestore(&g_sched_lock, flags);

    if (from_user && g_current != NULL && g_current->is_user && g_current->killed) {
        thread_exit_with_status(g_current->kill_status);
    }
}

void thread_yield(void) {
    if (!g_started) {
        return;
    }
    uint64_t flags = spin_lock_irqsave(&g_sched_lock);
    schedule_locked();
    spin_unlock_irqrestore(&g_sched_lock, flags);
}

void thread_sleep_ms(uint64_t ms) {
    if (!g_started) {
        pit_sleep_ms(ms);
        return;
    }
    if (ms == 0) {
        thread_yield();
        return;
    }

    uint64_t flags = spin_lock_irqsave(&g_sched_lock);
    g_current->wake_ms = pit_uptime_ms() + ms;
    g_current->state = THREAD_SLEEPING;
    schedule_locked();
    spin_unlock_irqrestore(&g_sched_lock, flags);
    thread_exit_if_killed();
}

bool thread_kill(uint64_t tid, int status) {
    uint64_t flags = spin_lock_irqsave(&g_sched_lock);
    bool found = false;
    struct thread *t = g_all_list;
    while (t != NULL) {
        if (t->tid == tid && t->is_user && t->state != THREAD_DEAD) {
            t->killed = true;
            t->kill_status = status;
            if (t->state == THREAD_SLEEPING) {
                t->state = THREAD_READY;
                t->wake_ms = 0;
                ready_push_locked(t);
            }
            found = true;
            break;
        }
        t = t->all_next;
    }
    spin_unlock_irqrestore(&g_sched_lock, flags);
    return found;
}

bool thread_current_killed(void) {
    return (g_current != NULL && g_current->is_user && g_current->killed);
}

void thread_set_ignore_sigint(bool ignore) {
    uint64_t flags = spin_lock_irqsave(&g_sched_lock);
    if (g_current != NULL) {
        g_current->ignore_sigint = ignore;
    }
    spin_unlock_irqrestore(&g_sched_lock, flags);
}

bool thread_ignores_sigint(uint64_t tid) {
    if (tid == 0) {
        return false;
    }
    bool ign = false;
    uint64_t flags = spin_lock_irqsave(&g_sched_lock);
    for (struct thread *t = g_all_list; t != NULL; t = t->all_next) {
        if (t->tid == tid) {
            ign = t->ignore_sigint;
            break;
        }
    }
    spin_unlock_irqrestore(&g_sched_lock, flags);
    return ign;
}

void thread_exit_if_killed(void) {
    if (g_current != NULL && g_current->is_user && g_current->killed) {
        thread_exit_with_status(g_current->kill_status);
    }
}

void thread_exit_with_status(int status) {
    /* Close FDs & destroy owned GUI windows before locking g_sched_lock. */
    if (g_current != NULL) {
        vfs_close_all(g_current->fds);
        if (g_current->is_user) {
            audio_cleanup_process(g_current->tid);
            gui_cleanup_process(g_current->tid);
        }
    }

    (void)spin_lock_irqsave(&g_sched_lock);
    g_current->exit_status = status;
    record_exit_locked(g_current->tid, status);
    g_current->state = THREAD_DEAD;
    schedule_locked();
    kernel_panic("thread_exit: scheduler returned to dead thread");
    for (;;) {
        __asm__ volatile("cli; hlt");
    }
}

void thread_exit(void) {
    thread_exit_with_status(0);
}

bool thread_join_status(uint64_t tid, int *out_status) {
    if (tid == 0 || (g_current != NULL && tid == g_current->tid)) {
        return false;
    }

    for (;;) {
        uint64_t flags = spin_lock_irqsave(&g_sched_lock);
        bool found = false;
        bool done = true;
        int status = 0;

        struct thread *t = g_all_list;
        while (t != NULL) {
            if (t->tid == tid) {
                found = true;
                if (t->state != THREAD_DEAD) {
                    done = false;
                } else {
                    status = t->exit_status;
                }
                break;
            }
            t = t->all_next;
        }

        if (done && !found) {
            for (uint32_t i = 0; i < EXIT_HIST_SIZE; i++) {
                if (g_exit_hist[i].valid && g_exit_hist[i].tid == tid) {
                    found = true;
                    status = g_exit_hist[i].status;
                    break;
                }
            }
        }
        spin_unlock_irqrestore(&g_sched_lock, flags);

        if (!found) {
            return false;
        }
        if (done) {
            sched_reap_zombies();
            if (out_status != NULL) {
                *out_status = status;
            }
            return true;
        }
        thread_yield();
    }
}

bool thread_join(uint64_t tid) {
    return thread_join_status(tid, NULL);
}

bool thread_try_join_status(uint64_t tid, int *out_status) {
    if (tid == 0 || (g_current != NULL && tid == g_current->tid)) {
        return false;
    }

    uint64_t flags = spin_lock_irqsave(&g_sched_lock);
    bool found = false;
    bool done = false;
    int status = 0;

    struct thread *t = g_all_list;
    while (t != NULL) {
        if (t->tid == tid) {
            found = true;
            if (t->state == THREAD_DEAD) {
                done = true;
                status = t->exit_status;
            }
            break;
        }
        t = t->all_next;
    }

    if (!found) {
        for (uint32_t i = 0; i < EXIT_HIST_SIZE; i++) {
            if (g_exit_hist[i].valid && g_exit_hist[i].tid == tid) {
                found = true;
                done = true;
                status = g_exit_hist[i].status;
                break;
            }
        }
    }
    spin_unlock_irqrestore(&g_sched_lock, flags);

    if (!found) {
        return true;
    }
    if (!done) {
        return false;
    }
    sched_reap_zombies();
    if (out_status != NULL) {
        *out_status = status;
    }
    return true;
}

struct vmm_space *thread_current_space(void) {
    return (g_current != NULL) ? g_current->space : NULL;
}

struct vfs_file **thread_current_fds(void) {
    return (g_current != NULL) ? g_current->fds : NULL;
}

uint64_t thread_sbrk(intptr_t increment) {
    struct thread *t = g_current;
    if (t == NULL || !t->is_user || t->space == NULL) {
        return (uint64_t)-1;
    }

    uint64_t old_brk = t->brk_cur;
    if (increment == 0) {
        return old_brk;
    }

    int64_t inc = (int64_t)increment;
    if (inc > 0) {
        if ((uint64_t)inc > USER_BRK_LIMIT - old_brk) {
            return (uint64_t)-1;
        }
        uint64_t new_brk = old_brk + (uint64_t)inc;
        uint64_t map_start = align_up_page(old_brk);
        uint64_t map_end = align_up_page(new_brk);
        uint64_t uflags = VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE | VMM_FLAG_USER | VMM_FLAG_NX;

        for (uint64_t va = map_start; va < map_end; va += PAGE_SIZE) {
            uint64_t phys = pmm_alloc_page_zeroed();
            if (phys == 0 || !vmm_map_page(t->space, va, phys, uflags)) {
                if (phys != 0) {
                    pmm_free_page(phys);
                }
                for (uint64_t u = map_start; u < va; u += PAGE_SIZE) {
                    uint64_t p = 0;
                    if (vmm_unmap_page(t->space, u, &p)) {
                        pmm_free_page(p);
                    }
                }
                return (uint64_t)-1;
            }
        }
        t->brk_cur = new_brk;
        return old_brk;
    }

    uint64_t dec = (uint64_t)(-inc);
    if (dec > old_brk - t->brk_base) {
        return (uint64_t)-1;
    }
    uint64_t new_brk = old_brk - dec;
    uint64_t unmap_start = align_up_page(new_brk);
    uint64_t unmap_end = align_up_page(old_brk);
    for (uint64_t va = unmap_start; va < unmap_end; va += PAGE_SIZE) {
        uint64_t phys = 0;
        if (vmm_unmap_page(t->space, va, &phys)) {
            pmm_free_page(phys);
        }
    }
    t->brk_cur = new_brk;
    return old_brk;
}

void sched_reap_zombies(void) {
    struct thread *reap_list = NULL;

    uint64_t flags = spin_lock_irqsave(&g_sched_lock);
    struct thread **pp = &g_all_list;
    while (*pp != NULL) {
        struct thread *t = *pp;
        if (t->state == THREAD_DEAD && t != g_current && t != g_idle) {
            *pp = t->all_next;
            t->all_next = reap_list;
            reap_list = t;
        } else {
            pp = &t->all_next;
        }
    }
    spin_unlock_irqrestore(&g_sched_lock, flags);

    while (reap_list != NULL) {
        struct thread *t = reap_list;
        reap_list = t->all_next;

        if (t->space != NULL) {
            vmm_destroy_space(t->space);
            t->space = NULL;
        }
        kstack_free(t->stack_slot);
        kfree(t);

        flags = spin_lock_irqsave(&g_sched_lock);
        g_reaped_count++;
        spin_unlock_irqrestore(&g_sched_lock, flags);
    }
}

uint64_t thread_current_id(void) {
    return (g_current != NULL) ? g_current->tid : 0;
}

const char *thread_current_name(void) {
    return (g_current != NULL) ? g_current->name : "boot";
}

uint64_t sched_context_switches(void) {
    uint64_t flags = spin_lock_irqsave(&g_sched_lock);
    uint64_t v = g_context_switches;
    spin_unlock_irqrestore(&g_sched_lock, flags);
    return v;
}

uint64_t sched_preempt_count(void) {
    uint64_t flags = spin_lock_irqsave(&g_sched_lock);
    uint64_t v = g_preempt_count;
    spin_unlock_irqrestore(&g_sched_lock, flags);
    return v;
}

uint64_t sched_reaped_count(void) {
    uint64_t flags = spin_lock_irqsave(&g_sched_lock);
    uint64_t v = g_reaped_count;
    spin_unlock_irqrestore(&g_sched_lock, flags);
    return v;
}

uint64_t sched_active_thread_count(void) {
    uint64_t flags = spin_lock_irqsave(&g_sched_lock);
    uint64_t count = 0;
    struct thread *t = g_all_list;
    while (t != NULL) {
        if (t->state != THREAD_DEAD) {
            count++;
        }
        t = t->all_next;
    }
    spin_unlock_irqrestore(&g_sched_lock, flags);
    return count;
}

uint64_t sched_stack_slot_count(void) {
    uint64_t flags = spin_lock_irqsave(&g_kstack_lock);
    uint64_t used = 0;
    for (uint32_t i = 0; i < KSTACK_MAX_SLOTS; i++) {
        if (g_kstack_bitmap[i >> 3] & (uint8_t)(1u << (i & 7u))) {
            used++;
        }
    }
    spin_unlock_irqrestore(&g_kstack_lock, flags);
    return used;
}

bool thread_is_user(uint64_t tid, bool *out_found) {
    bool found = false;
    bool is_user = false;
    uint64_t flags = spin_lock_irqsave(&g_sched_lock);
    for (struct thread *t = g_all_list; t != NULL; t = t->all_next) {
        if (t->tid == tid && t->state != THREAD_DEAD) {
            found = true;
            is_user = t->is_user;
            break;
        }
    }
    spin_unlock_irqrestore(&g_sched_lock, flags);
    if (out_found != NULL) *out_found = found;
    return is_user;
}

void sched_snapshot_procs(struct brunos_proc_snapshot *out) {
    if (out == NULL) return;
    sched_reap_zombies();
    memset(out, 0, sizeof(*out));

    uint64_t flags = spin_lock_irqsave(&g_sched_lock);
    out->uptime_ms = pit_uptime_ms();
    out->total_ticks = g_total_ticks;
    out->idle_ticks = g_idle_ticks;
    out->total_mem_bytes = pmm_total_usable_pages() * PAGE_SIZE;
    out->free_mem_bytes = pmm_free_page_count() * PAGE_SIZE;

    uint32_t n = 0;
    for (struct thread *t = g_all_list; t != NULL && n < BRUNOS_PROC_MAX; t = t->all_next) {
        if (t->state == THREAD_DEAD) continue;
        struct brunos_proc_entry *e = &out->procs[n++];
        e->pid = t->tid;
        copy_name(e->name, t->name);
        e->state = (uint32_t)t->state;
        e->flags = t->is_user ? PROC_FLAG_USER : PROC_FLAG_KERNEL;
        if (t == g_idle) {
            e->flags |= PROC_FLAG_IDLE;
        }
        e->cpu_ticks = t->cpu_ticks;
        uint64_t pages = KSTACK_PAGES;
        if (t->is_user && t->space != NULL) {
            pages += t->space->mapped_user_pages;
        }
        e->mem_bytes = pages * PAGE_SIZE;
        uint32_t fds = 0;
        for (uint32_t i = 0; i < VFS_MAX_FDS; i++) {
            if (t->fds[i] != NULL) fds++;
        }
        e->open_files = fds;
        e->window_count = 0;
    }
    out->count = n;
    spin_unlock_irqrestore(&g_sched_lock, flags);
}

#include "proc/sched_test.h"

#include <stddef.h>
#include <stdint.h>
#include "arch/panic.h"
#include "drivers/pit.h"
#include "lib/kprintf.h"
#include "mm/heap.h"
#include "mm/pmm.h"
#include "mm/vmm.h"
#include "proc/sched.h"

struct cpu_arg {
    int id;
    uint64_t duration_ms;
    volatile uint64_t iters;
    volatile uint64_t done;
};

struct mem_arg {
    uint64_t seed;
    uint32_t rounds;
    volatile uint32_t verified_ok;
    volatile uint64_t done;
};

struct sleep_arg {
    int id;
    uint64_t sleep_ms;
    uint32_t count;
    volatile uint64_t elapsed_ms;
    volatile uint64_t done;
};

static uint64_t xorshift(uint64_t *state) {
    uint64_t x = *state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *state = x;
    return x;
}

static void cpu_worker(void *raw) {
    struct cpu_arg *a = (struct cpu_arg *)raw;
    uint64_t end_ms = pit_uptime_ms() + a->duration_ms;
    uint64_t count = 0;

    /* Pure CPU-bound loop: NO yield or sleep. Relies strictly on timer preemption. */
    while (pit_uptime_ms() < end_ms) {
        count++;
        __asm__ volatile("" : "+r"(count));
    }

    a->iters = count;
    a->done = 1;
    kprintf("[THREAD %lu %s] CPU-bound finished: iters=%lu\n",
            thread_current_id(), thread_current_name(), count);
}

static void mem_worker(void *raw) {
    struct mem_arg *a = (struct mem_arg *)raw;
    uint64_t rng = a->seed;
    uint64_t hhdm = pmm_hhdm_offset();

    enum { SLOTS = 16 };
    uint8_t *hptrs[SLOTS];
    size_t   hsizes[SLOTS];
    uint64_t hseeds[SLOTS];
    uint64_t ppages[SLOTS];
    uint64_t pseeds[SLOTS];

    for (size_t i = 0; i < SLOTS; i++) {
        hptrs[i] = NULL;
        hsizes[i] = 0;
        hseeds[i] = 0;
        ppages[i] = 0;
        pseeds[i] = 0;
    }

    for (uint32_t r = 0; r < a->rounds; r++) {
        size_t s = (size_t)(xorshift(&rng) % SLOTS);

        /* Heap alloc/verify/free */
        if (hptrs[s] == NULL) {
            size_t sz = (size_t)(xorshift(&rng) % 2048u) + 16u;
            uint8_t *p = (uint8_t *)kmalloc(sz);
            if (p == NULL) {
                kernel_panic("sched_test mem_worker: kmalloc returned NULL");
            }
            uint64_t seed = xorshift(&rng) | 1ULL;
            for (size_t b = 0; b < sz; b++) {
                p[b] = (uint8_t)((seed + b * 37u) & 0xFFu);
            }
            hptrs[s] = p;
            hsizes[s] = sz;
            hseeds[s] = seed;
        } else {
            uint8_t *p = hptrs[s];
            for (size_t b = 0; b < hsizes[s]; b++) {
                if (p[b] != (uint8_t)((hseeds[s] + b * 37u) & 0xFFu)) {
                    kernel_panic("sched_test mem_worker: heap corruption across preemption");
                }
            }
            kfree(p);
            hptrs[s] = NULL;
            hsizes[s] = 0;
        }

        /* PMM page alloc/verify/free */
        if (ppages[s] == 0) {
            uint64_t phys = pmm_alloc_page();
            if (phys == 0) {
                kernel_panic("sched_test mem_worker: pmm_alloc_page returned 0");
            }
            uint64_t seed = xorshift(&rng) | 1ULL;
            uint64_t *w = (uint64_t *)(hhdm + phys);
            for (size_t q = 0; q < PAGE_SIZE / 8u; q++) {
                w[q] = seed ^ (q * 0x9E3779B97F4A7C15ULL);
            }
            ppages[s] = phys;
            pseeds[s] = seed;
        } else {
            uint64_t *w = (uint64_t *)(hhdm + ppages[s]);
            for (size_t q = 0; q < PAGE_SIZE / 8u; q++) {
                if (w[q] != (pseeds[s] ^ (q * 0x9E3779B97F4A7C15ULL))) {
                    kernel_panic("sched_test mem_worker: PMM page corruption across preemption");
                }
            }
            pmm_free_page(ppages[s]);
            ppages[s] = 0;
        }

        if ((r % 30u) == 0u) {
            thread_sleep_ms(2);
        }
    }

    for (size_t i = 0; i < SLOTS; i++) {
        if (hptrs[i] != NULL) {
            uint8_t *p = hptrs[i];
            for (size_t b = 0; b < hsizes[i]; b++) {
                if (p[b] != (uint8_t)((hseeds[i] + b * 37u) & 0xFFu)) {
                    kernel_panic("sched_test mem_worker: heap corruption on drain");
                }
            }
            kfree(p);
            hptrs[i] = NULL;
        }
        if (ppages[i] != 0) {
            uint64_t *w = (uint64_t *)(hhdm + ppages[i]);
            for (size_t q = 0; q < PAGE_SIZE / 8u; q++) {
                if (w[q] != (pseeds[i] ^ (q * 0x9E3779B97F4A7C15ULL))) {
                    kernel_panic("sched_test mem_worker: PMM page corruption on drain");
                }
            }
            pmm_free_page(ppages[i]);
            ppages[i] = 0;
        }
    }

    a->verified_ok = 1;
    a->done = 1;
    kprintf("[THREAD %lu %s] mem stress finished: %u rounds verified OK\n",
            thread_current_id(), thread_current_name(), a->rounds);
}

static void sleep_worker(void *raw) {
    struct sleep_arg *a = (struct sleep_arg *)raw;
    uint64_t start = pit_uptime_ms();
    for (uint32_t i = 0; i < a->count; i++) {
        thread_sleep_ms(a->sleep_ms);
    }
    a->elapsed_ms = pit_uptime_ms() - start;
    a->done = 1;
    kprintf("[THREAD %lu %s] sleeper finished: %u x %lu ms = %lu ms\n",
            thread_current_id(), thread_current_name(),
            a->count, a->sleep_ms, a->elapsed_ms);
}

void sched_run_tests(void) {
    uint64_t rsp = 0;
    __asm__ volatile("mov %%rsp, %0" : "=r"(rsp));
    if (rsp < KSTACK_REGION_BASE) {
        kernel_panic("sched_run_tests: still executing on Limine boot stack!");
    }
    kprintf("[OK] Kernel init thread running on guarded stack (RSP=0x%016lx, Limine stack abandoned)\n",
            rsp);

    uint64_t start_pmm = pmm_free_page_count();
    size_t   start_heap_free = heap_free_bytes();
    size_t   start_heap_used = heap_used_bytes();
    uint64_t start_preempts  = sched_preempt_count();
    uint64_t start_switches  = sched_context_switches();
    uint64_t start_reaped    = sched_reaped_count();

    static struct cpu_arg c0 = { .id = 0, .duration_ms = 80, .iters = 0, .done = 0 };
    static struct cpu_arg c1 = { .id = 1, .duration_ms = 80, .iters = 0, .done = 0 };
    static struct mem_arg m0 = { .seed = 0x123456789ABCDEF1ULL, .rounds = 300, .verified_ok = 0, .done = 0 };
    static struct mem_arg m1 = { .seed = 0xFEDCBA9876543211ULL, .rounds = 300, .verified_ok = 0, .done = 0 };
    static struct sleep_arg s0 = { .id = 0, .sleep_ms = 25, .count = 4, .elapsed_ms = 0, .done = 0 };
    static struct sleep_arg s1 = { .id = 1, .sleep_ms = 20, .count = 5, .elapsed_ms = 0, .done = 0 };

    uint64_t tids[6];
    tids[0] = thread_create("cpu0", cpu_worker, &c0);
    tids[1] = thread_create("cpu1", cpu_worker, &c1);
    tids[2] = thread_create("mem0", mem_worker, &m0);
    tids[3] = thread_create("mem1", mem_worker, &m1);
    tids[4] = thread_create("slp0", sleep_worker, &s0);
    tids[5] = thread_create("slp1", sleep_worker, &s1);

    for (int i = 0; i < 6; i++) {
        if (tids[i] == UINT64_MAX) {
            kernel_panic("sched_run_tests: failed to create worker thread");
        }
    }

    for (int i = 0; i < 6; i++) {
        thread_join(tids[i]);
    }
    sched_reap_zombies();

    if (!c0.done || !c1.done || !m0.done || !m1.done || !s0.done || !s1.done) {
        kernel_panic("sched_run_tests: thread joined before setting done flag");
    }
    if (!m0.verified_ok || !m1.verified_ok) {
        kernel_panic("sched_run_tests: memory worker failed verification");
    }
    if (c0.iters == 0 || c1.iters == 0) {
        kernel_panic("sched_run_tests: CPU worker made zero progress");
    }

    uint64_t end_pmm = pmm_free_page_count();
    size_t   end_heap_free = heap_free_bytes();
    size_t   end_heap_used = heap_used_bytes();
    uint64_t delta_preempts = sched_preempt_count() - start_preempts;
    uint64_t delta_switches = sched_context_switches() - start_switches;
    uint64_t delta_reaped   = sched_reaped_count() - start_reaped;

    if (delta_preempts == 0) {
        kernel_panic("sched_run_tests: no timer preemptions occurred");
    }
    if (sched_active_thread_count() != 2 || sched_stack_slot_count() != 2) {
        kprintf("[FAIL] active=%lu stacks=%lu\n",
                sched_active_thread_count(), sched_stack_slot_count());
        kernel_panic("sched_run_tests: dead threads or kernel stacks leaked");
    }
    if (end_heap_used != start_heap_used || end_heap_free != start_heap_free || end_pmm != start_pmm) {
        kprintf("[FAIL] heap used=%lu->%lu free=%lu->%lu pmm=%lu->%lu\n",
                (uint64_t)start_heap_used, (uint64_t)end_heap_used,
                (uint64_t)start_heap_free, (uint64_t)end_heap_free,
                start_pmm, end_pmm);
        kernel_panic("sched_run_tests: memory leak detected after thread cleanup");
    }

    kprintf("[OK] Sched test: 6 threads joined & reaped (%lu reaped, %lu switches, %lu preempts)\n",
            delta_reaped, delta_switches, delta_preempts);
    kprintf("[OK] Sched memory restored: heap used=%lu->%lu B, free=%lu->%lu B, PMM free=%lu->%lu pages\n",
            (uint64_t)start_heap_used, (uint64_t)end_heap_used,
            (uint64_t)start_heap_free, (uint64_t)end_heap_free,
            start_pmm, end_pmm);
    kprintf("[OK] Milestone 6 complete: Preemptive scheduler, guarded stacks, idle/sleep/exit/reap, zero leaks.\n");
}

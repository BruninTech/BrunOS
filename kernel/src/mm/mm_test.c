#include "mm/mm_test.h"

#include <stddef.h>
#include <stdint.h>
#include "arch/panic.h"
#include "lib/kprintf.h"
#include "mm/heap.h"
#include "mm/pmm.h"
#include "mm/vmm.h"

#define PMM_SLOTS      256
#define PMM_OPS        4000
#define HEAP_SLOTS     256
#define HEAP_OPS       5000
#define HEAP_MAX_ALLOC 24576

extern void kmain(void);

static uint64_t g_rng_state = 0x9E3779B97F4A7C15ULL;

static uint64_t rng_next(void) {
    uint64_t x = g_rng_state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    g_rng_state = x;
    return x;
}

static uint64_t pmm_pattern(uint64_t seed, size_t qword_idx) {
    return seed ^ (0xA5A5F0F05A5A0F0FULL + (uint64_t)qword_idx * 0x9E3779B97F4A7C15ULL);
}

static uint8_t heap_pattern(uint64_t seed, size_t idx) {
    return (uint8_t)((seed + (uint64_t)idx * 131ULL + (seed >> 8)) & 0xFFu);
}

static void test_pmm_stress(void) {
    struct pmm_slot {
        uint64_t phys;
        uint64_t seed;
    };
    static struct pmm_slot slots[PMM_SLOTS];
    for (size_t i = 0; i < PMM_SLOTS; i++) {
        slots[i].phys = 0;
        slots[i].seed = 0;
    }

    uint64_t start_free = pmm_free_page_count();
    uint64_t hhdm = pmm_hhdm_offset();
    size_t allocs = 0, frees = 0, live = 0, peak = 0;

    for (size_t op = 0; op < PMM_OPS; op++) {
        size_t idx = (size_t)(rng_next() % PMM_SLOTS);
        if (slots[idx].phys == 0) {
            uint64_t phys = pmm_alloc_page();
            if (phys == 0) {
                kernel_panic("PMM stress test: unexpected out of memory");
            }
            uint64_t seed = rng_next() | 1ULL;
            uint64_t *words = (uint64_t *)(hhdm + phys);
            for (size_t q = 0; q < PAGE_SIZE / sizeof(uint64_t); q++) {
                words[q] = pmm_pattern(seed, q);
            }
            slots[idx].phys = phys;
            slots[idx].seed = seed;
            allocs++;
            live++;
            if (live > peak) {
                peak = live;
            }
        } else {
            uint64_t *words = (uint64_t *)(hhdm + slots[idx].phys);
            for (size_t q = 0; q < PAGE_SIZE / sizeof(uint64_t); q++) {
                if (words[q] != pmm_pattern(slots[idx].seed, q)) {
                    kernel_panic("PMM stress test: page data corruption detected");
                }
            }
            pmm_free_page(slots[idx].phys);
            slots[idx].phys = 0;
            slots[idx].seed = 0;
            frees++;
            live--;
        }
    }

    for (size_t i = 0; i < PMM_SLOTS; i++) {
        if (slots[i].phys != 0) {
            uint64_t *words = (uint64_t *)(hhdm + slots[i].phys);
            for (size_t q = 0; q < PAGE_SIZE / sizeof(uint64_t); q++) {
                if (words[q] != pmm_pattern(slots[i].seed, q)) {
                    kernel_panic("PMM stress test: page data corruption during drain");
                }
            }
            pmm_free_page(slots[i].phys);
            slots[i].phys = 0;
            frees++;
        }
    }

    uint64_t end_free = pmm_free_page_count();
    if (end_free != start_free) {
        kernel_panic("PMM stress test: free page count leaked");
    }

    kprintf("[OK] PMM stress: %lu ops (%lu alloc, %lu free, peak %lu), free=%lu->%lu pages\n",
            (uint64_t)PMM_OPS, (uint64_t)allocs, (uint64_t)frees, (uint64_t)peak,
            start_free, end_free);
}

static void test_heap_stress(void) {
    struct heap_slot {
        uint8_t *ptr;
        size_t size;
        uint64_t seed;
    };
    static struct heap_slot slots[HEAP_SLOTS];
    for (size_t i = 0; i < HEAP_SLOTS; i++) {
        slots[i].ptr = NULL;
        slots[i].size = 0;
        slots[i].seed = 0;
    }

    uint64_t start_pmm_free = pmm_free_page_count();
    size_t start_heap_free = heap_free_bytes();
    size_t allocs = 0, reallocs = 0, frees = 0, live = 0, peak = 0;
    size_t peak_heap_total = heap_total_bytes();

    for (size_t op = 0; op < HEAP_OPS; op++) {
        size_t idx = (size_t)(rng_next() % HEAP_SLOTS);
        if (slots[idx].ptr == NULL) {
            size_t sz = (size_t)(rng_next() % HEAP_MAX_ALLOC) + 1u;
            uint8_t *p;
            if ((rng_next() & 3u) == 0) {
                p = (uint8_t *)kcalloc(sz, 1);
                if (p != NULL) {
                    for (size_t b = 0; b < sz; b++) {
                        if (p[b] != 0) {
                            kernel_panic("Heap stress test: kcalloc returned non-zero byte");
                        }
                    }
                }
            } else {
                p = (uint8_t *)kmalloc(sz);
            }
            if (p == NULL) {
                kernel_panic("Heap stress test: kmalloc/kcalloc returned NULL");
            }
            uint64_t seed = rng_next() | 1ULL;
            for (size_t b = 0; b < sz; b++) {
                p[b] = heap_pattern(seed, b);
            }
            slots[idx].ptr = p;
            slots[idx].size = sz;
            slots[idx].seed = seed;
            allocs++;
            live++;
            if (live > peak) {
                peak = live;
            }
            if (heap_total_bytes() > peak_heap_total) {
                peak_heap_total = heap_total_bytes();
            }
        } else if ((rng_next() % 5u) == 0) {
            uint8_t *old_p = slots[idx].ptr;
            size_t old_sz = slots[idx].size;
            uint64_t old_seed = slots[idx].seed;
            for (size_t b = 0; b < old_sz; b++) {
                if (old_p[b] != heap_pattern(old_seed, b)) {
                    kernel_panic("Heap stress test: corruption before krealloc");
                }
            }
            size_t new_sz = (size_t)(rng_next() % HEAP_MAX_ALLOC) + 1u;
            uint8_t *new_p = (uint8_t *)krealloc(old_p, new_sz);
            if (new_p == NULL) {
                kernel_panic("Heap stress test: krealloc returned NULL");
            }
            size_t check_sz = (new_sz < old_sz) ? new_sz : old_sz;
            for (size_t b = 0; b < check_sz; b++) {
                if (new_p[b] != heap_pattern(old_seed, b)) {
                    kernel_panic("Heap stress test: data mismatch after krealloc");
                }
            }
            uint64_t new_seed = rng_next() | 1ULL;
            for (size_t b = 0; b < new_sz; b++) {
                new_p[b] = heap_pattern(new_seed, b);
            }
            slots[idx].ptr = new_p;
            slots[idx].size = new_sz;
            slots[idx].seed = new_seed;
            reallocs++;
            if (heap_total_bytes() > peak_heap_total) {
                peak_heap_total = heap_total_bytes();
            }
        } else {
            uint8_t *p = slots[idx].ptr;
            size_t sz = slots[idx].size;
            for (size_t b = 0; b < sz; b++) {
                if (p[b] != heap_pattern(slots[idx].seed, b)) {
                    kernel_panic("Heap stress test: corruption before kfree");
                }
            }
            kfree(p);
            slots[idx].ptr = NULL;
            slots[idx].size = 0;
            slots[idx].seed = 0;
            frees++;
            live--;
        }
    }

    for (size_t i = 0; i < HEAP_SLOTS; i++) {
        if (slots[i].ptr != NULL) {
            uint8_t *p = slots[i].ptr;
            for (size_t b = 0; b < slots[i].size; b++) {
                if (p[b] != heap_pattern(slots[i].seed, b)) {
                    kernel_panic("Heap stress test: corruption during drain");
                }
            }
            kfree(p);
            slots[i].ptr = NULL;
            frees++;
        }
    }

    uint64_t end_pmm_free = pmm_free_page_count();
    size_t end_heap_free = heap_free_bytes();
    size_t end_heap_used = heap_used_bytes();

    if (end_heap_used != 0 || end_heap_free != start_heap_free || end_pmm_free != start_pmm_free) {
        kprintf("[FAIL] Heap end: used=%lu free=%lu->%lu pmm=%lu->%lu\n",
                (uint64_t)end_heap_used, (uint64_t)start_heap_free, (uint64_t)end_heap_free,
                start_pmm_free, end_pmm_free);
        kernel_panic("Heap stress test: memory leak detected after drain");
    }

    kprintf("[OK] Heap stress: %lu ops (%lu alloc, %lu realloc, %lu free, peak %lu KiB)\n",
            (uint64_t)HEAP_OPS, (uint64_t)allocs, (uint64_t)reallocs, (uint64_t)frees,
            (uint64_t)(peak_heap_total / 1024u));
    kprintf("[OK] Heap restored: free=%lu->%lu B, used=%lu B, PMM free=%lu->%lu pages\n",
            (uint64_t)start_heap_free, (uint64_t)end_heap_free, (uint64_t)end_heap_used,
            start_pmm_free, end_pmm_free);
}

static void test_user_space_isolation(void) {
    uint64_t start_free = pmm_free_page_count();

    struct vmm_space *user = vmm_create_space();
    if (user == NULL) {
        kernel_panic("VMM space test: vmm_create_space returned NULL");
    }

    const uint64_t user_va = 0x0000000040000000ULL;
    uint64_t page_phys = pmm_alloc_page_zeroed();
    if (page_phys == 0) {
        kernel_panic("VMM space test: failed to allocate test page");
    }

    if (!vmm_map_page(user, user_va, page_phys,
                      VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE | VMM_FLAG_USER | VMM_FLAG_NX)) {
        kernel_panic("VMM space test: failed to map user page");
    }

    if (vmm_virt_to_phys(user, user_va) != page_phys) {
        kernel_panic("VMM space test: user VA mismatch in user space");
    }
    if (vmm_virt_to_phys(vmm_kernel_space(), user_va) != 0) {
        kernel_panic("VMM space test: user VA leaked into kernel space");
    }
    if (vmm_virt_to_phys(user, (uint64_t)(uintptr_t)kmain) == 0) {
        kernel_panic("VMM space test: kernel text missing from user space");
    }

    vmm_destroy_space(user);

    uint64_t end_free = pmm_free_page_count();
    if (end_free != start_free) {
        kernel_panic("VMM space test: address space destruction leaked pages");
    }

    kprintf("[OK] VMM space isolation: created/mapped/verified/destroyed (PMM free=%lu->%lu)\n",
            start_free, end_free);
}

void mm_run_stress_tests(void) {
    test_pmm_stress();
    test_heap_stress();
    test_user_space_isolation();
}

#include "proc/user_test.h"

#include <stddef.h>
#include <stdint.h>
#include "arch/panic.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "mm/pmm.h"
#include "proc/elf.h"
#include "proc/sched.h"

static int str_ends_with(const char *s, const char *suffix) {
    if (!s || !suffix) return 0;
    size_t slen = strlen(s);
    size_t plen = strlen(suffix);
    if (plen > slen) return 0;
    return memcmp(s + slen - plen, suffix, plen) == 0;
}

static const struct limine_file *find_module(const struct limine_module_response *mods,
                                             const char *suffix) {
    if (mods == NULL) return NULL;
    for (uint64_t i = 0; i < mods->module_count; i++) {
        const struct limine_file *f = mods->modules[i];
        if (f && f->path && str_ends_with(f->path, suffix)) {
            return f;
        }
    }
    return NULL;
}

void user_run_tests(const struct limine_module_response *mods) {
    if (mods == NULL || mods->module_count == 0) {
        kernel_panic("user_run_tests: no Limine modules loaded");
    }

    const struct limine_file *f_hello  = find_module(mods, "/tests/hello.elf");
    const struct limine_file *f_fa     = find_module(mods, "/tests/float_a.elf");
    const struct limine_file *f_fb     = find_module(mods, "/tests/float_b.elf");
    const struct limine_file *f_div0   = find_module(mods, "/tests/crash_div0.elf");
    const struct limine_file *f_kmem   = find_module(mods, "/tests/crash_kmem.elf");
    const struct limine_file *f_badsys = find_module(mods, "/tests/bad_syscall.elf");

    if (!f_hello || !f_fa || !f_fb || !f_div0 || !f_kmem || !f_badsys) {
        kernel_panic("user_run_tests: missing one or more test ELF modules");
    }

    uint64_t start_pmm = pmm_free_page_count();
    size_t start_heap_free = heap_free_bytes();
    size_t start_heap_used = heap_used_bytes();

    /* 1. Hello world + user malloc/free */
    uint64_t pid_hello = process_spawn_elf("hello", f_hello->address, (size_t)f_hello->size);
    int st_hello = -1;
    if (pid_hello == UINT64_MAX || !thread_join_status(pid_hello, &st_hello) || st_hello != 0) {
        kprintf("[FAIL] hello status=%d\n", st_hello);
        kernel_panic("user_run_tests: hello.elf failed");
    }

    /* 2. Concurrent SSE2 float math (both running simultaneously) */
    uint64_t pid_fa = process_spawn_elf("float_a", f_fa->address, (size_t)f_fa->size);
    uint64_t pid_fb = process_spawn_elf("float_b", f_fb->address, (size_t)f_fb->size);
    int st_fa = -1, st_fb = -1;
    if (pid_fa == UINT64_MAX || pid_fb == UINT64_MAX) {
        kernel_panic("user_run_tests: failed to spawn float_a/float_b");
    }
    thread_join_status(pid_fa, &st_fa);
    thread_join_status(pid_fb, &st_fb);
    if (st_fa != 0 || st_fb != 0) {
        kprintf("[FAIL] float_a=%d float_b=%d\n", st_fa, st_fb);
        kernel_panic("user_run_tests: concurrent FPU/SSE test failed");
    }

    /* 3. Ring 3 divide-by-zero must kill process, never panic kernel */
    uint64_t pid_div0 = process_spawn_elf("crash_div0", f_div0->address, (size_t)f_div0->size);
    int st_div0 = 0;
    if (pid_div0 == UINT64_MAX || !thread_join_status(pid_div0, &st_div0) || st_div0 != -128) {
        kprintf("[FAIL] crash_div0 status=%d (expected -128)\n", st_div0);
        kernel_panic("user_run_tests: crash_div0 did not terminate with #DE");
    }

    /* 4. Ring 3 kernel memory write must kill process, never panic kernel */
    uint64_t pid_kmem = process_spawn_elf("crash_kmem", f_kmem->address, (size_t)f_kmem->size);
    int st_kmem = 0;
    if (pid_kmem == UINT64_MAX || !thread_join_status(pid_kmem, &st_kmem) || st_kmem != -142) {
        kprintf("[FAIL] crash_kmem status=%d (expected -142)\n", st_kmem);
        kernel_panic("user_run_tests: crash_kmem did not terminate with #PF");
    }

    /* 5. Invalid syscall pointers must return -EFAULT cleanly */
    uint64_t pid_badsys = process_spawn_elf("bad_syscall", f_badsys->address, (size_t)f_badsys->size);
    int st_badsys = -1;
    if (pid_badsys == UINT64_MAX || !thread_join_status(pid_badsys, &st_badsys) || st_badsys != 0) {
        kprintf("[FAIL] bad_syscall status=%d\n", st_badsys);
        kernel_panic("user_run_tests: bad_syscall failed");
    }

    /* Wait briefly / reap all dead user processes and destroy their address spaces. */
    sched_reap_zombies();

    uint64_t end_pmm = pmm_free_page_count();
    size_t end_heap_free = heap_free_bytes();
    size_t end_heap_used = heap_used_bytes();

    if (sched_active_thread_count() != 2 || sched_stack_slot_count() != 2) {
        kprintf("[FAIL] active=%lu stacks=%lu\n",
                sched_active_thread_count(), sched_stack_slot_count());
        kernel_panic("user_run_tests: user processes or stacks leaked");
    }
    if (end_heap_used != start_heap_used || end_heap_free != start_heap_free || end_pmm != start_pmm) {
        kprintf("[FAIL] user mem leak: heap used=%lu->%lu free=%lu->%lu pmm=%lu->%lu\n",
                (uint64_t)start_heap_used, (uint64_t)end_heap_used,
                (uint64_t)start_heap_free, (uint64_t)end_heap_free,
                start_pmm, end_pmm);
        kernel_panic("user_run_tests: memory leak detected after Ring 3 processes exited");
    }

    kprintf("[OK] Ring 3 tests passed: hello=%d, float_a=%d, float_b=%d, div0=%d, kmem=%d, badsys=%d\n",
            st_hello, st_fa, st_fb, st_div0, st_kmem, st_badsys);
    kprintf("[OK] Ring 3 memory restored: heap used=%lu->%lu B, free=%lu->%lu B, PMM free=%lu->%lu pages\n",
            (uint64_t)start_heap_used, (uint64_t)end_heap_used,
            (uint64_t)start_heap_free, (uint64_t)end_heap_free,
            start_pmm, end_pmm);
    kprintf("[OK] Milestone 7 complete: Ring 3, SYSCALL/SYSRET, ELF64, libc, FPU/SSE, isolation, zero leaks.\n");
}

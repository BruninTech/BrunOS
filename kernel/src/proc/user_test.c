#include "proc/user_test.h"

#include <stddef.h>
#include <stdint.h>
#include "arch/panic.h"
#include "fs/vfs.h"
#include "lib/kprintf.h"
#include "mm/heap.h"
#include "mm/pmm.h"
#include "proc/elf.h"
#include "proc/sched.h"

static int run_and_wait(const char *path) {
    int64_t pid = process_spawn_path(path, 0, NULL);
    if (pid < 0) {
        kprintf("[FAIL] spawn %s failed: %ld\n", path, pid);
        kernel_panic("user_run_tests: process_spawn_path failed");
    }
    int status = -999;
    if (!thread_join_status((uint64_t)pid, &status)) {
        kprintf("[FAIL] wait %s (pid=%ld) failed\n", path, pid);
        kernel_panic("user_run_tests: thread_join_status failed");
    }
    return status;
}

void user_run_tests(void) {
    uint64_t start_pmm = pmm_free_page_count();
    size_t start_heap_free = heap_free_bytes();
    size_t start_heap_used = heap_used_bytes();

    /* 1. Hello world + user malloc/free */
    int st_hello = run_and_wait("/initrd/tests/hello.elf");
    if (st_hello != 0) {
        kprintf("[FAIL] hello status=%d\n", st_hello);
        kernel_panic("user_run_tests: hello.elf failed");
    }

    /* 2. Concurrent SSE2 float math (both running simultaneously) */
    int64_t pid_fa = process_spawn_path("/initrd/tests/float_a.elf", 0, NULL);
    int64_t pid_fb = process_spawn_path("/initrd/tests/float_b.elf", 0, NULL);
    if (pid_fa < 0 || pid_fb < 0) {
        kernel_panic("user_run_tests: failed to spawn float_a/float_b");
    }
    int st_fa = -1, st_fb = -1;
    thread_join_status((uint64_t)pid_fa, &st_fa);
    thread_join_status((uint64_t)pid_fb, &st_fb);
    if (st_fa != 0 || st_fb != 0) {
        kprintf("[FAIL] float_a=%d float_b=%d\n", st_fa, st_fb);
        kernel_panic("user_run_tests: concurrent FPU/SSE test failed");
    }

    /* 3. Ring 3 divide-by-zero must kill process, never panic kernel */
    int st_div0 = run_and_wait("/initrd/tests/crash_div0.elf");
    if (st_div0 != -128) {
        kprintf("[FAIL] crash_div0 status=%d (expected -128)\n", st_div0);
        kernel_panic("user_run_tests: crash_div0 did not terminate with #DE");
    }

    /* 4. Ring 3 kernel memory write must kill process, never panic kernel */
    int st_kmem = run_and_wait("/initrd/tests/crash_kmem.elf");
    if (st_kmem != -142) {
        kprintf("[FAIL] crash_kmem status=%d (expected -142)\n", st_kmem);
        kernel_panic("user_run_tests: crash_kmem did not terminate with #PF");
    }

    /* 5. Invalid syscall pointers must return -EFAULT cleanly */
    int st_badsys = run_and_wait("/initrd/tests/bad_syscall.elf");
    if (st_badsys != 0) {
        kprintf("[FAIL] bad_syscall status=%d\n", st_badsys);
        kernel_panic("user_run_tests: bad_syscall failed");
    }

    /* 6. Unified VFS (initrd + RAMFS), spawn/wait, auto-close, invalid paths, DOOM.WAD */
    int st_fs = run_and_wait("/initrd/tests/fs_test.elf");
    if (st_fs != 0) {
        kprintf("[FAIL] fs_test status=%d\n", st_fs);
        kernel_panic("user_run_tests: fs_test failed");
    }

    sched_reap_zombies();

    uint64_t open_fds = vfs_open_file_count();
    uint64_t end_pmm = pmm_free_page_count();
    size_t end_heap_free = heap_free_bytes();
    size_t end_heap_used = heap_used_bytes();

    if (open_fds != 0) {
        kprintf("[FAIL] vfs_open_file_count=%lu (expected 0)\n", open_fds);
        kernel_panic("user_run_tests: open file leak detected");
    }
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
    kprintf("[OK] VFS tests passed: fs_test=%d, open_files=%lu\n", st_fs, open_fds);
    kprintf("[OK] Ring 3 memory restored: heap used=%lu->%lu B, free=%lu->%lu B, PMM free=%lu->%lu pages\n",
            (uint64_t)start_heap_used, (uint64_t)end_heap_used,
            (uint64_t)start_heap_free, (uint64_t)end_heap_free,
            start_pmm, end_pmm);
    kprintf("[OK] Milestone 8 complete: VFS (initrd + RAMFS), spawn/wait, auto-close, DOOM.WAD, zero leaks.\n");
}

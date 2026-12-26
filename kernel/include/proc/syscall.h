#ifndef BRUNOS_PROC_SYSCALL_H
#define BRUNOS_PROC_SYSCALL_H

#include <stdint.h>

struct syscall_frame {
    uint64_t r15, r14, r13, r12;
    uint64_t r10, r9, r8, rbp;
    uint64_t rdi, rsi, rdx, rbx, rax;
    uint64_t rip, cs, rflags, rsp, ss;
};

void syscall_init(void);
void syscall_set_kernel_rsp(uint64_t rsp);
void syscall_set_bootloader_info(const char *name, const char *version);
int64_t syscall_dispatch(struct syscall_frame *frame);
void syscall_kill_bad_return(void) __attribute__((noreturn));

#endif

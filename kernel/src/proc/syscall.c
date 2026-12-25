#include "proc/syscall.h"

#include <stddef.h>
#include "arch/gdt.h"
#include "arch/io.h"
#include "drivers/pit.h"
#include "drivers/serial.h"
#include "lib/kprintf.h"
#include "mm/vmm.h"
#include "proc/sched.h"
#include "uapi/syscall.h"

#define IA32_EFER_MSR           0xC0000080u
#define IA32_STAR_MSR           0xC0000081u
#define IA32_LSTAR_MSR          0xC0000082u
#define IA32_FMASK_MSR          0xC0000084u
#define IA32_GS_BASE_MSR        0xC0000101u
#define IA32_KERNEL_GS_BASE_MSR 0xC0000102u

#define EFER_SCE                (1ULL << 0)
#define SYS_WRITE_MAX_LEN       65536u

/* Verify GDT selector order required by SYSCALL/SYSRET:
 *   STAR[47:32] = 0x08 -> CS=0x08, SS=0x10
 *   STAR[63:48] = 0x10 -> o64 sysret: CS=(0x10+16)|3=0x23, SS=(0x10+8)|3=0x1B */
_Static_assert(GDT_KERNEL_CODE == 0x08, "SYSCALL requires kernel code at 0x08");
_Static_assert(GDT_KERNEL_DATA == 0x10, "SYSCALL requires kernel data at 0x10");
_Static_assert(GDT_USER_DATA   == 0x18, "SYSRET requires user data at 0x18");
_Static_assert(GDT_USER_CODE   == 0x20, "SYSRET requires user code at 0x20");

struct cpu_local {
    uint64_t kernel_rsp;   /* offset 0 */
    uint64_t user_rsp_tmp; /* offset 8 */
};

extern void syscall_entry(void);

static struct cpu_local g_cpu_local __attribute__((aligned(16)));

void syscall_init(void) {
    g_cpu_local.kernel_rsp = 0;
    g_cpu_local.user_rsp_tmp = 0;

    uint64_t efer = rdmsr(IA32_EFER_MSR);
    wrmsr(IA32_EFER_MSR, efer | EFER_SCE);

    uint64_t star = ((uint64_t)0x10ULL << 48) | ((uint64_t)0x08ULL << 32);
    wrmsr(IA32_STAR_MSR, star);
    wrmsr(IA32_LSTAR_MSR, (uint64_t)(uintptr_t)syscall_entry);
    wrmsr(IA32_FMASK_MSR, 0x4700ULL); /* Clear IF, DF, TF, NT on syscall entry */

    wrmsr(IA32_GS_BASE_MSR, 0ULL);
    wrmsr(IA32_KERNEL_GS_BASE_MSR, (uint64_t)(uintptr_t)&g_cpu_local);
}

void syscall_set_kernel_rsp(uint64_t rsp) {
    g_cpu_local.kernel_rsp = rsp;
}

void syscall_kill_bad_return(void) {
    kprintf("[USER CRASH] Process '%s' (pid=%lu) killed: non-canonical/kernel SYSRET target\n",
            thread_current_name(), thread_current_id());
    thread_exit_with_status(-139);
}

static int64_t sys_write(uint64_t fd, const void *buf, uint64_t len) {
    if (fd != 1 && fd != 2) {
        return -BRUNOS_EBADF;
    }
    if (len == 0) {
        return 0;
    }
    if (len > SYS_WRITE_MAX_LEN) {
        return -BRUNOS_EINVAL;
    }

    struct vmm_space *space = thread_current_space();
    if (!vmm_validate_user_range(space, buf, (size_t)len, false)) {
        return -BRUNOS_EFAULT;
    }

    /* Copy in bounded chunks so we never write straight from raw user memory. */
    char tmp[257];
    const uint8_t *src = (const uint8_t *)buf;
    uint64_t remaining = len;
    while (remaining > 0) {
        size_t chunk = (remaining > 256u) ? 256u : (size_t)remaining;
        for (size_t i = 0; i < chunk; i++) {
            tmp[i] = (char)src[i];
        }
        tmp[chunk] = '\0';
        serial_puts(tmp);
        src += chunk;
        remaining -= chunk;
    }

    return (int64_t)len;
}

int64_t syscall_dispatch(struct syscall_frame *frame) {
    uint64_t nr   = frame->rax;
    uint64_t arg1 = frame->rdi;
    uint64_t arg2 = frame->rsi;
    uint64_t arg3 = frame->rdx;

    switch (nr) {
    case SYS_EXIT:
        thread_exit_with_status((int)arg1);
        return 0;
    case SYS_WRITE:
        return sys_write(arg1, (const void *)(uintptr_t)arg2, arg3);
    case SYS_YIELD:
        thread_yield();
        return 0;
    case SYS_SLEEP_MS:
        thread_sleep_ms(arg1);
        return 0;
    case SYS_UPTIME_MS:
        return (int64_t)pit_uptime_ms();
    case SYS_GETPID:
        return (int64_t)thread_current_id();
    case SYS_SBRK: {
        uint64_t old = thread_sbrk((intptr_t)arg1);
        if (old == (uint64_t)-1) {
            return -BRUNOS_ENOMEM;
        }
        return (int64_t)old;
    }
    default:
        return -BRUNOS_ENOSYS;
    }
}

#include "proc/syscall.h"

#include <stddef.h>
#include "arch/gdt.h"
#include "arch/io.h"
#include "drivers/pit.h"
#include "drivers/serial.h"
#include "fs/vfs.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "mm/pmm.h"
#include "mm/vmm.h"
#include "proc/elf.h"
#include "proc/sched.h"
#include "uapi/fs.h"
#include "uapi/syscall.h"

#define IA32_EFER_MSR           0xC0000080u
#define IA32_STAR_MSR           0xC0000081u
#define IA32_LSTAR_MSR          0xC0000082u
#define IA32_FMASK_MSR          0xC0000084u
#define IA32_GS_BASE_MSR        0xC0000101u
#define IA32_KERNEL_GS_BASE_MSR 0xC0000102u

#define EFER_SCE                (1ULL << 0)
#define SYS_IO_MAX_LEN          65536u
#define MAX_SPAWN_ARGC          32
#define MAX_ARG_LEN             256u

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

static int64_t copy_user_string(struct vmm_space *space, const char *user_ptr,
                                char *kbuf, size_t max_len) {
    if (user_ptr == NULL || max_len == 0) {
        return -BRUNOS_EFAULT;
    }

    uint64_t base = (uint64_t)(uintptr_t)user_ptr;
    uint64_t checked_page = UINT64_MAX;

    for (size_t i = 0; i < max_len; i++) {
        uint64_t va = base + i;
        if (va < base || va >= USER_ADDR_LIMIT) {
            return -BRUNOS_EFAULT;
        }
        uint64_t page = va & ~(PAGE_SIZE - 1ULL);
        if (page != checked_page) {
            if (!vmm_check_user_page(space, va, false)) {
                return -BRUNOS_EFAULT;
            }
            checked_page = page;
        }
        char ch = *(const char *)(uintptr_t)va;
        kbuf[i] = ch;
        if (ch == '\0') {
            return (int64_t)i;
        }
    }
    return -BRUNOS_ENAMETOOLONG;
}

static void free_kernel_argv(char **kargv, int kargc) {
    if (kargv == NULL) {
        return;
    }
    for (int i = 0; i < kargc; i++) {
        if (kargv[i] != NULL) {
            kfree(kargv[i]);
        }
    }
    kfree(kargv);
}

static int64_t copy_user_argv(struct vmm_space *space, uint64_t user_argv,
                              char ***out_kargv, int *out_kargc) {
    *out_kargv = NULL;
    *out_kargc = 0;

    if (user_argv == 0) {
        return 0;
    }

    char **kargv = (char **)kmalloc(sizeof(char *) * (MAX_SPAWN_ARGC + 1));
    if (kargv == NULL) {
        return -BRUNOS_ENOMEM;
    }
    memset(kargv, 0, sizeof(char *) * (MAX_SPAWN_ARGC + 1));

    int count = 0;
    for (int i = 0; i < MAX_SPAWN_ARGC; i++) {
        uint64_t slot_va = user_argv + (uint64_t)i * sizeof(uint64_t);
        if (slot_va < user_argv ||
            !vmm_validate_user_range(space, (const void *)(uintptr_t)slot_va,
                                     sizeof(uint64_t), false)) {
            free_kernel_argv(kargv, count);
            return -BRUNOS_EFAULT;
        }

        uint64_t arg_ptr = *(const uint64_t *)(uintptr_t)slot_va;
        if (arg_ptr == 0) {
            *out_kargv = kargv;
            *out_kargc = count;
            return 0;
        }

        char *tmp = (char *)kmalloc(MAX_ARG_LEN);
        if (tmp == NULL) {
            free_kernel_argv(kargv, count);
            return -BRUNOS_ENOMEM;
        }
        int64_t slen = copy_user_string(space, (const char *)(uintptr_t)arg_ptr,
                                        tmp, MAX_ARG_LEN);
        if (slen < 0) {
            kfree(tmp);
            free_kernel_argv(kargv, count);
            return slen;
        }
        kargv[count++] = tmp;
    }

    /* Check that the MAX_SPAWN_ARGC-th slot is NULL terminator. */
    uint64_t term_va = user_argv + (uint64_t)MAX_SPAWN_ARGC * sizeof(uint64_t);
    if (term_va < user_argv ||
        !vmm_validate_user_range(space, (const void *)(uintptr_t)term_va,
                                 sizeof(uint64_t), false)) {
        free_kernel_argv(kargv, count);
        return -BRUNOS_EFAULT;
    }
    if (*(const uint64_t *)(uintptr_t)term_va != 0) {
        free_kernel_argv(kargv, count);
        return -BRUNOS_EINVAL;
    }

    *out_kargv = kargv;
    *out_kargc = count;
    return 0;
}

static int64_t sys_write(uint64_t fd, const void *buf, uint64_t len) {
    if (len == 0) {
        if (fd == 1 || fd == 2) {
            return 0;
        }
        return vfs_write(thread_current_fds(), (int)fd, buf, 0);
    }
    if (len > SYS_IO_MAX_LEN) {
        return -BRUNOS_EINVAL;
    }

    struct vmm_space *space = thread_current_space();
    if (!vmm_validate_user_range(space, buf, (size_t)len, false)) {
        return -BRUNOS_EFAULT;
    }

    if (fd == 1 || fd == 2) {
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

    return vfs_write(thread_current_fds(), (int)fd, buf, (size_t)len);
}

static int64_t sys_open(const char *user_path, uint64_t flags) {
    char kpath[VFS_PATH_MAX];
    int64_t len = copy_user_string(thread_current_space(), user_path, kpath, sizeof(kpath));
    if (len < 0) {
        return len;
    }
    return vfs_open(thread_current_fds(), kpath, (uint32_t)flags);
}

static int64_t sys_read(uint64_t fd, void *buf, uint64_t len) {
    if (fd < 3) {
        return -BRUNOS_EBADF;
    }
    if (len > SYS_IO_MAX_LEN) {
        return -BRUNOS_EINVAL;
    }
    if (len > 0 && !vmm_validate_user_range(thread_current_space(), buf, (size_t)len, true)) {
        return -BRUNOS_EFAULT;
    }
    return vfs_read(thread_current_fds(), (int)fd, buf, (size_t)len);
}

static int64_t sys_seek(uint64_t fd, int64_t offset, int whence) {
    return vfs_seek(thread_current_fds(), (int)fd, offset, whence);
}

static int64_t sys_close(uint64_t fd) {
    return vfs_close(thread_current_fds(), (int)fd);
}

static int64_t sys_stat(const char *user_path, struct vfs_stat *user_st) {
    struct vmm_space *space = thread_current_space();
    char kpath[VFS_PATH_MAX];
    int64_t len = copy_user_string(space, user_path, kpath, sizeof(kpath));
    if (len < 0) {
        return len;
    }
    if (!vmm_validate_user_range(space, user_st, sizeof(*user_st), true)) {
        return -BRUNOS_EFAULT;
    }
    struct vfs_stat kst;
    int64_t rc = vfs_stat(kpath, &kst);
    if (rc < 0) {
        return rc;
    }
    memcpy(user_st, &kst, sizeof(kst));
    return 0;
}

static int64_t sys_readdir(uint64_t fd, struct vfs_dirent *user_ent) {
    struct vmm_space *space = thread_current_space();
    if (!vmm_validate_user_range(space, user_ent, sizeof(*user_ent), true)) {
        return -BRUNOS_EFAULT;
    }
    struct vfs_dirent kent;
    int64_t rc = vfs_readdir(thread_current_fds(), (int)fd, &kent);
    if (rc <= 0) {
        return rc;
    }
    memcpy(user_ent, &kent, sizeof(kent));
    return rc;
}

static int64_t sys_mkdir(const char *user_path) {
    char kpath[VFS_PATH_MAX];
    int64_t len = copy_user_string(thread_current_space(), user_path, kpath, sizeof(kpath));
    if (len < 0) {
        return len;
    }
    return vfs_mkdir(kpath);
}

static int64_t sys_unlink(const char *user_path) {
    char kpath[VFS_PATH_MAX];
    int64_t len = copy_user_string(thread_current_space(), user_path, kpath, sizeof(kpath));
    if (len < 0) {
        return len;
    }
    return vfs_unlink(kpath);
}

static int64_t sys_rename(const char *user_old, const char *user_new) {
    struct vmm_space *space = thread_current_space();
    char *kold = (char *)kmalloc(VFS_PATH_MAX);
    char *knew = (char *)kmalloc(VFS_PATH_MAX);
    if (kold == NULL || knew == NULL) {
        if (kold) kfree(kold);
        if (knew) kfree(knew);
        return -BRUNOS_ENOMEM;
    }

    int64_t rc = copy_user_string(space, user_old, kold, VFS_PATH_MAX);
    if (rc >= 0) {
        rc = copy_user_string(space, user_new, knew, VFS_PATH_MAX);
    }
    if (rc >= 0) {
        rc = vfs_rename(kold, knew);
    }

    kfree(kold);
    kfree(knew);
    return rc;
}

static int64_t sys_spawn(const char *user_path, uint64_t user_argv) {
    struct vmm_space *space = thread_current_space();
    char kpath[VFS_PATH_MAX];
    int64_t len = copy_user_string(space, user_path, kpath, sizeof(kpath));
    if (len < 0) {
        return len;
    }

    char **kargv = NULL;
    int kargc = 0;
    int64_t err = copy_user_argv(space, user_argv, &kargv, &kargc);
    if (err < 0) {
        return err;
    }

    int64_t rc = process_spawn_path(kpath, kargc, (const char *const *)kargv);
    free_kernel_argv(kargv, kargc);
    return rc;
}

static int64_t sys_wait(uint64_t pid, int *user_status) {
    struct vmm_space *space = thread_current_space();
    if (user_status != NULL &&
        !vmm_validate_user_range(space, user_status, sizeof(*user_status), true)) {
        return -BRUNOS_EFAULT;
    }

    int status = 0;
    if (!thread_join_status(pid, &status)) {
        return -BRUNOS_ECHILD;
    }
    if (user_status != NULL) {
        *user_status = status;
    }
    return (int64_t)pid;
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
    case SYS_OPEN:
        return sys_open((const char *)(uintptr_t)arg1, arg2);
    case SYS_READ:
        return sys_read(arg1, (void *)(uintptr_t)arg2, arg3);
    case SYS_SEEK:
        return sys_seek(arg1, (int64_t)arg2, (int)arg3);
    case SYS_CLOSE:
        return sys_close(arg1);
    case SYS_STAT:
        return sys_stat((const char *)(uintptr_t)arg1, (struct vfs_stat *)(uintptr_t)arg2);
    case SYS_READDIR:
        return sys_readdir(arg1, (struct vfs_dirent *)(uintptr_t)arg2);
    case SYS_MKDIR:
        return sys_mkdir((const char *)(uintptr_t)arg1);
    case SYS_UNLINK:
        return sys_unlink((const char *)(uintptr_t)arg1);
    case SYS_RENAME:
        return sys_rename((const char *)(uintptr_t)arg1, (const char *)(uintptr_t)arg2);
    case SYS_SPAWN:
        return sys_spawn((const char *)(uintptr_t)arg1, arg2);
    case SYS_WAIT:
        return sys_wait(arg1, (int *)(uintptr_t)arg2);
    default:
        return -BRUNOS_ENOSYS;
    }
}

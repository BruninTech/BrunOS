#include "proc/syscall.h"

#include <stddef.h>
#include "arch/gdt.h"
#include "arch/hwinfo.h"
#include "arch/io.h"
#include "audio/mixer.h"
#include "drivers/fb.h"
#include "drivers/keyboard.h"
#include "drivers/mouse.h"
#include "drivers/pit.h"
#include "drivers/rtc.h"
#include "drivers/serial.h"
#include "drivers/tty.h"
#include "fs/pipe.h"
#include "fs/vfs.h"
#include "gui/compositor.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "mm/pmm.h"
#include "mm/vmm.h"
#include "proc/elf.h"
#include "proc/sched.h"
#include "uapi/fs.h"
#include "uapi/gui.h"
#include "uapi/syscall.h"
#include "uapi/hwinfo.h"
#include "uapi/input_diag.h"
#include "uapi/proc.h"
#include "uapi/sysinfo.h"
#include "uapi/theme.h"
#include "uapi/time.h"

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
 *   STAR[63:48] = 0x13 -> o64 sysret: CS=0x13+16=0x23, SS=0x13+8=0x1B (RPL=3 on all CPUs) */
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
static char g_bootloader_str[32] = "Limine";

void syscall_init(void) {
    g_cpu_local.kernel_rsp = 0;
    g_cpu_local.user_rsp_tmp = 0;

    uint64_t efer = rdmsr(IA32_EFER_MSR);
    wrmsr(IA32_EFER_MSR, efer | EFER_SCE);

    uint64_t star = ((uint64_t)0x13ULL << 48) | ((uint64_t)0x08ULL << 32);
    wrmsr(IA32_STAR_MSR, star);
    wrmsr(IA32_LSTAR_MSR, (uint64_t)(uintptr_t)syscall_entry);
    wrmsr(IA32_FMASK_MSR, 0x44700ULL); /* Clear IF, DF, TF, NT, and AC on syscall entry */

    wrmsr(IA32_GS_BASE_MSR, 0ULL);
    wrmsr(IA32_KERNEL_GS_BASE_MSR, (uint64_t)(uintptr_t)&g_cpu_local);
}

void syscall_set_kernel_rsp(uint64_t rsp) {
    g_cpu_local.kernel_rsp = rsp;
}

void syscall_set_bootloader_info(const char *name, const char *version) {
    if (name == NULL && version == NULL) {
        return;
    }
    ksnprintf(g_bootloader_str, sizeof(g_bootloader_str), "%s %s",
              name ? name : "Limine", version ? version : "");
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
    if (fd >= VFS_MAX_FDS) {
        return -BRUNOS_EBADF;
    }
    if (len > SYS_IO_MAX_LEN) {
        return -BRUNOS_EINVAL;
    }
    if (len > 0 && !vmm_validate_user_range(thread_current_space(), buf, (size_t)len, false)) {
        return -BRUNOS_EFAULT;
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
    if (fd >= VFS_MAX_FDS) {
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

    struct vfs_file **cur_fds = thread_current_fds();
    struct vfs_file *child_stdio[3] = { NULL, NULL, NULL };
    for (int i = 0; i < 3; i++) {
        if (cur_fds != NULL && pipe_is_pipe(cur_fds[i])) {
            child_stdio[i] = pipe_dup_file(cur_fds[i]);
            if (child_stdio[i] == NULL) {
                for (int j = 0; j < i; j++) {
                    if (child_stdio[j]) {
                        child_stdio[j]->ops->close(child_stdio[j]);
                        vfs_free_unlinked_file(child_stdio[j]);
                    }
                }
                return -BRUNOS_ENOMEM;
            }
        }
    }

    char **kargv = NULL;
    int kargc = 0;
    int64_t err = copy_user_argv(space, user_argv, &kargv, &kargc);
    if (err < 0) {
        for (int i = 0; i < 3; i++) {
            if (child_stdio[i]) {
                child_stdio[i]->ops->close(child_stdio[i]);
                vfs_free_unlinked_file(child_stdio[i]);
            }
        }
        return err;
    }

    int64_t rc = process_spawn_path_stdio(kpath, kargc, (const char *const *)kargv,
                                          child_stdio);
    free_kernel_argv(kargv, kargc);
    if (rc < 0) {
        for (int i = 0; i < 3; i++) {
            if (child_stdio[i]) {
                child_stdio[i]->ops->close(child_stdio[i]);
                vfs_free_unlinked_file(child_stdio[i]);
            }
        }
    }
    return rc;
}

static int64_t sys_wait(uint64_t pid, int *user_status) {
    struct vmm_space *space = thread_current_space();
    if (user_status != NULL &&
        !vmm_validate_user_range(space, user_status, sizeof(*user_status), true)) {
        return -BRUNOS_EFAULT;
    }

    struct vfs_file **fds = thread_current_fds();
    struct vfs_file *stdin_f = (fds != NULL) ? fds[0] : NULL;
    bool claimed_pipe = false;
    bool claimed_fg = false;
    uint64_t prev_fg = 0;

    if (pipe_is_pipe(stdin_f) && pid != 0) {
        prev_fg = pipe_swap_fg_pid(stdin_f, pid);
        claimed_pipe = true;
    } else if (tty_is_tty(stdin_f) && pid != 0) {
        prev_fg = tty_swap_fg_pid(pid);
        claimed_fg = true;
    }

    int status = 0;
    bool ok = thread_join_status(pid, &status);

    if (claimed_pipe) {
        pipe_restore_fg_pid(stdin_f, pid, prev_fg);
    }
    if (claimed_fg) {
        tty_restore_fg_pid(pid, prev_fg);
    }

    if (!ok) {
        return -BRUNOS_ECHILD;
    }
    if (user_status != NULL) {
        *user_status = status;
    }
    return (int64_t)pid;
}

static int64_t sys_sysinfo(struct brunos_sysinfo *user_info) {
    struct vmm_space *space = thread_current_space();
    if (!vmm_validate_user_range(space, user_info, sizeof(*user_info), true)) {
        return -BRUNOS_EFAULT;
    }

    struct brunos_sysinfo info;
    memset(&info, 0, sizeof(info));
    info.total_pages    = pmm_total_usable_pages();
    info.free_pages     = pmm_free_page_count();
    info.page_size      = PAGE_SIZE;
    info.heap_total     = (uint64_t)heap_total_bytes();
    info.heap_used      = (uint64_t)heap_used_bytes();
    info.heap_free      = (uint64_t)heap_free_bytes();
    info.uptime_ms      = pit_uptime_ms();
    info.active_threads = sched_active_thread_count();
    info.fb_width       = fb_width();
    info.fb_height      = fb_height();
    info.fb_bpp         = (uint32_t)fb_bpp();
    info.kbd_layout     = (uint32_t)kbd_get_layout();
    strncpy(info.bootloader, g_bootloader_str, sizeof(info.bootloader) - 1);

    memcpy(user_info, &info, sizeof(info));
    return 0;
}

static int64_t sys_reboot(void) {
    serial_puts("[SYS] Reboot requested\n");
    __asm__ volatile("cli");

    /* Try 8042 keyboard controller reset pulse (0xFE). */
    for (uint32_t i = 0; i < 100000u; i++) {
        if ((inb(0x64) & 0x02u) == 0) {
            break;
        }
    }
    outb(0x64, 0xFE);
    io_wait();

    /* Fallback: Intel ICH PCI reset control register (0x02 then 0x06). */
    outb(0xCF9, 0x02);
    io_wait();
    outb(0xCF9, 0x06);
    io_wait();

    /* Final fallback: load zero-limit IDT and trigger triple fault. */
    struct {
        uint16_t limit;
        uint64_t base;
    } __attribute__((packed)) zero_idt = { 0, 0 };
    __asm__ volatile("lidt %0; int3" : : "m"(zero_idt));

    for (;;) {
        __asm__ volatile("cli; hlt");
    }
    return 0;
}

static int64_t sys_kill(uint64_t pid, int status) {
    if (pid == 0 || pid == thread_current_id()) {
        return -BRUNOS_EACCES;
    }
    bool found = false;
    bool is_user = thread_is_user(pid, &found);
    if (!found) {
        return -BRUNOS_ECHILD;
    }
    if (!is_user) {
        return -BRUNOS_EACCES;
    }
    if (!thread_kill(pid, status)) {
        return -BRUNOS_ECHILD;
    }
    return 0;
}

static int64_t sys_win_create(const struct win_create_req *user_req, struct win_info *user_out) {
    struct vmm_space *space = thread_current_space();
    if (!vmm_validate_user_range(space, user_req, sizeof(*user_req), false) ||
        !vmm_validate_user_range(space, user_out, sizeof(*user_out), true)) {
        return -BRUNOS_EFAULT;
    }

    struct win_create_req kreq;
    memcpy(&kreq, user_req, sizeof(kreq));
    kreq.title[GUI_TITLE_MAX - 1] = '\0';

    struct win_info kinfo;
    memset(&kinfo, 0, sizeof(kinfo));
    int64_t rc = gui_win_create(thread_current_id(), space, &kreq, &kinfo);
    if (rc < 0) {
        return rc;
    }
    memcpy(user_out, &kinfo, sizeof(kinfo));
    return 0;
}

static int64_t sys_win_destroy(uint32_t win_id) {
    return gui_win_destroy(thread_current_id(), win_id);
}

static int64_t sys_win_present(uint32_t win_id, const struct win_rect *user_damage) {
    if (user_damage == NULL) {
        return gui_win_present(thread_current_id(), win_id, NULL);
    }
    struct vmm_space *space = thread_current_space();
    if (!vmm_validate_user_range(space, user_damage, sizeof(*user_damage), false)) {
        return -BRUNOS_EFAULT;
    }
    struct win_rect krect;
    memcpy(&krect, user_damage, sizeof(krect));
    return gui_win_present(thread_current_id(), win_id, &krect);
}

static int64_t sys_pipe(int *user_fds, uint64_t flags) {
    struct vmm_space *space = thread_current_space();
    if (!vmm_validate_user_range(space, user_fds, sizeof(int) * 2u, true)) {
        return -BRUNOS_EFAULT;
    }
    if ((flags & ~VFS_O_NONBLOCK) != 0) {
        return -BRUNOS_EINVAL;
    }
    int kfds[2] = { -1, -1 };
    int64_t rc = pipe_create_pair(thread_current_fds(), kfds, (uint32_t)flags);
    if (rc < 0) {
        return rc;
    }
    user_fds[0] = kfds[0];
    user_fds[1] = kfds[1];
    return 0;
}

static int64_t sys_spawn_stdio(const char *user_path, uint64_t user_argv,
                               const int *user_stdio) {
    struct vmm_space *space = thread_current_space();
    char kpath[VFS_PATH_MAX];
    int64_t len = copy_user_string(space, user_path, kpath, sizeof(kpath));
    if (len < 0) {
        return len;
    }

    int kstdio_fds[3] = { -1, -1, -1 };
    if (user_stdio != NULL) {
        if (!vmm_validate_user_range(space, user_stdio, sizeof(int) * 3u, false)) {
            return -BRUNOS_EFAULT;
        }
        memcpy(kstdio_fds, user_stdio, sizeof(kstdio_fds));
    }

    struct vfs_file **cur_fds = thread_current_fds();
    struct vfs_file *child_stdio[3] = { NULL, NULL, NULL };
    for (int i = 0; i < 3; i++) {
        if (kstdio_fds[i] >= 0) {
            struct vfs_file *src = vfs_get_file(cur_fds, kstdio_fds[i]);
            if (src == NULL || !pipe_is_pipe(src)) {
                for (int j = 0; j < i; j++) {
                    if (child_stdio[j]) {
                        child_stdio[j]->ops->close(child_stdio[j]);
                        vfs_free_unlinked_file(child_stdio[j]);
                    }
                }
                return -BRUNOS_EBADF;
            }
            child_stdio[i] = pipe_dup_file(src);
            if (child_stdio[i] == NULL) {
                for (int j = 0; j < i; j++) {
                    if (child_stdio[j]) {
                        child_stdio[j]->ops->close(child_stdio[j]);
                        vfs_free_unlinked_file(child_stdio[j]);
                    }
                }
                return -BRUNOS_ENOMEM;
            }
        }
    }

    char **kargv = NULL;
    int kargc = 0;
    int64_t err = copy_user_argv(space, user_argv, &kargv, &kargc);
    if (err < 0) {
        for (int i = 0; i < 3; i++) {
            if (child_stdio[i]) {
                child_stdio[i]->ops->close(child_stdio[i]);
                vfs_free_unlinked_file(child_stdio[i]);
            }
        }
        return err;
    }

    int64_t rc = process_spawn_path_stdio(kpath, kargc, (const char *const *)kargv,
                                          child_stdio);
    free_kernel_argv(kargv, kargc);
    if (rc < 0) {
        for (int i = 0; i < 3; i++) {
            if (child_stdio[i]) {
                child_stdio[i]->ops->close(child_stdio[i]);
                vfs_free_unlinked_file(child_stdio[i]);
            }
        }
    }
    return rc;
}

static int64_t sys_win_event(uint32_t win_id, struct win_event *user_ev, uint32_t wait_ms) {
    struct vmm_space *space = thread_current_space();
    if (!vmm_validate_user_range(space, user_ev, sizeof(*user_ev), true)) {
        return -BRUNOS_EFAULT;
    }
    struct win_event kev;
    memset(&kev, 0, sizeof(kev));
    int64_t rc = gui_win_poll_event(thread_current_id(), win_id, &kev, wait_ms);
    if (rc == 1) {
        memcpy(user_ev, &kev, sizeof(kev));
    }
    return rc;
}

int64_t syscall_dispatch(struct syscall_frame *frame) {
    uint64_t nr   = frame->rax;
    uint64_t arg1 = frame->rdi;
    uint64_t arg2 = frame->rsi;
    uint64_t arg3 = frame->rdx;
    int64_t ret;

    switch (nr) {
    case SYS_EXIT:
        thread_exit_with_status((int)arg1);
        return 0;
    case SYS_WRITE:
        ret = sys_write(arg1, (const void *)(uintptr_t)arg2, arg3);
        break;
    case SYS_YIELD:
        thread_yield();
        ret = 0;
        break;
    case SYS_SLEEP_MS:
        thread_sleep_ms(arg1);
        ret = 0;
        break;
    case SYS_UPTIME_MS:
        ret = (int64_t)pit_uptime_ms();
        break;
    case SYS_GETPID:
        ret = (int64_t)thread_current_id();
        break;
    case SYS_SBRK: {
        uint64_t old = thread_sbrk((intptr_t)arg1);
        ret = (old == (uint64_t)-1) ? -BRUNOS_ENOMEM : (int64_t)old;
        break;
    }
    case SYS_OPEN:
        ret = sys_open((const char *)(uintptr_t)arg1, arg2);
        break;
    case SYS_READ:
        ret = sys_read(arg1, (void *)(uintptr_t)arg2, arg3);
        break;
    case SYS_SEEK:
        ret = sys_seek(arg1, (int64_t)arg2, (int)arg3);
        break;
    case SYS_CLOSE:
        ret = sys_close(arg1);
        break;
    case SYS_STAT:
        ret = sys_stat((const char *)(uintptr_t)arg1, (struct vfs_stat *)(uintptr_t)arg2);
        break;
    case SYS_READDIR:
        ret = sys_readdir(arg1, (struct vfs_dirent *)(uintptr_t)arg2);
        break;
    case SYS_MKDIR:
        ret = sys_mkdir((const char *)(uintptr_t)arg1);
        break;
    case SYS_UNLINK:
        ret = sys_unlink((const char *)(uintptr_t)arg1);
        break;
    case SYS_RENAME:
        ret = sys_rename((const char *)(uintptr_t)arg1, (const char *)(uintptr_t)arg2);
        break;
    case SYS_SPAWN:
        ret = sys_spawn((const char *)(uintptr_t)arg1, arg2);
        break;
    case SYS_WAIT:
        ret = sys_wait(arg1, (int *)(uintptr_t)arg2);
        break;
    case SYS_SYSINFO:
        ret = sys_sysinfo((struct brunos_sysinfo *)(uintptr_t)arg1);
        break;
    case SYS_REBOOT:
        ret = sys_reboot();
        break;
    case SYS_KILL:
        ret = sys_kill(arg1, (int)arg2);
        break;
    case SYS_WIN_CREATE:
        ret = sys_win_create((const struct win_create_req *)(uintptr_t)arg1,
                             (struct win_info *)(uintptr_t)arg2);
        break;
    case SYS_WIN_DESTROY:
        ret = sys_win_destroy((uint32_t)arg1);
        break;
    case SYS_WIN_PRESENT:
        ret = sys_win_present((uint32_t)arg1, (const struct win_rect *)(uintptr_t)arg2);
        break;
    case SYS_WIN_EVENT:
        ret = sys_win_event((uint32_t)arg1, (struct win_event *)(uintptr_t)arg2, (uint32_t)arg3);
        break;
    case SYS_PIPE:
        ret = sys_pipe((int *)(uintptr_t)arg1, arg2);
        break;
    case SYS_SPAWN_STDIO:
        ret = sys_spawn_stdio((const char *)(uintptr_t)arg1, arg2,
                              (const int *)(uintptr_t)arg3);
        break;
    case SYS_DESKTOP:
        if (gui_is_active()) {
            ret = -BRUNOS_EBUSY;
        } else {
            gui_request_desktop();
            ret = 0;
        }
        break;
    case SYS_WALLPAPER: {
        struct vmm_space *space = thread_current_space();
        if (!vmm_validate_user_range(space, (const void *)(uintptr_t)arg1,
                                     sizeof(struct wallpaper_req), false)) {
            ret = -BRUNOS_EFAULT;
        } else {
            struct wallpaper_req kreq;
            memcpy(&kreq, (const void *)(uintptr_t)arg1, sizeof(kreq));
            ret = gui_set_wallpaper(space, &kreq);
        }
        break;
    }
    case SYS_SIGINT_IGNORE:
        thread_set_ignore_sigint(arg1 != 0);
        ret = 0;
        break;
    case SYS_AUDIO_OPEN: {
        struct vmm_space *space = thread_current_space();
        if (!vmm_validate_user_range(space, (const void *)(uintptr_t)arg1,
                                     sizeof(struct audio_params), false)) {
            ret = -BRUNOS_EFAULT;
        } else {
            struct audio_params kp;
            memcpy(&kp, (const void *)(uintptr_t)arg1, sizeof(kp));
            ret = audio_open(thread_current_id(), &kp);
        }
        break;
    }
    case SYS_AUDIO_WRITE: {
        struct vmm_space *space = thread_current_space();
        if (arg3 > AUDIO_MAX_WRITE_BYTES) {
            ret = -BRUNOS_EINVAL;
        } else if (arg3 > 0 && !vmm_validate_user_range(space, (const void *)(uintptr_t)arg2,
                                                        (size_t)arg3, false)) {
            ret = -BRUNOS_EFAULT;
        } else {
            ret = audio_write(thread_current_id(), (int)(int64_t)arg1,
                              (const void *)(uintptr_t)arg2, (size_t)arg3);
        }
        break;
    }
    case SYS_AUDIO_CTL:
        ret = audio_ctl(thread_current_id(), (int)(int64_t)arg1, (uint32_t)arg2, arg3);
        break;
    case SYS_AUDIO_CLOSE:
        ret = audio_close(thread_current_id(), (int)(int64_t)arg1);
        break;
    case SYS_TIME_CTL: {
        struct vmm_space *space = thread_current_space();
        uint32_t op = (uint32_t)arg1;
        struct brunos_time_info *user_ti = (struct brunos_time_info *)(uintptr_t)arg2;
        if (!vmm_validate_user_range(space, user_ti, sizeof(*user_ti), op == TIME_OP_GET)) {
            ret = -BRUNOS_EFAULT;
        } else if (op == TIME_OP_GET) {
            struct brunos_time_info kti;
            memset(&kti, 0, sizeof(kti));
            rtc_get_info(&kti);
            memcpy(user_ti, &kti, sizeof(kti));
            ret = 0;
        } else if (op == TIME_OP_SET) {
            struct brunos_time_info kreq;
            memcpy(&kreq, user_ti, sizeof(kreq));
            if (!rtc_set_config(kreq.tz_offset_min, kreq.rtc_local != 0)) {
                ret = -BRUNOS_EINVAL;
            } else {
                gui_notify_time_changed();
                ret = 0;
            }
        } else {
            ret = -BRUNOS_EINVAL;
        }
        break;
    }
    case SYS_HWINFO: {
        struct vmm_space *space = thread_current_space();
        struct brunos_hwinfo *user_hw = (struct brunos_hwinfo *)(uintptr_t)arg1;
        if (!vmm_validate_user_range(space, user_hw, sizeof(*user_hw), true)) {
            ret = -BRUNOS_EFAULT;
        } else {
            struct brunos_hwinfo *khw = (struct brunos_hwinfo *)kmalloc(sizeof(*khw));
            if (khw == NULL) {
                ret = -BRUNOS_ENOMEM;
            } else {
                hwinfo_collect(khw);
                memcpy(user_hw, khw, sizeof(*khw));
                kfree(khw);
                ret = 0;
            }
        }
        break;
    }
    case SYS_INPUT_DIAG: {
        struct vmm_space *space = thread_current_space();
        struct brunos_input_diag *user_id = (struct brunos_input_diag *)(uintptr_t)arg1;
        if (!vmm_validate_user_range(space, user_id, sizeof(*user_id), true)) {
            ret = -BRUNOS_EFAULT;
        } else {
            struct brunos_input_diag *kid = (struct brunos_input_diag *)kmalloc(sizeof(*kid));
            if (kid == NULL) {
                ret = -BRUNOS_ENOMEM;
            } else {
                if (arg2 != 0) {
                    mouse_reset_diag();
                }
                mouse_get_diag(kid);
                memcpy(user_id, kid, sizeof(*kid));
                kfree(kid);
                ret = 0;
            }
        }
        break;
    }
    case SYS_PROC_LIST: {
        struct vmm_space *space = thread_current_space();
        struct brunos_proc_snapshot *user_snap = (struct brunos_proc_snapshot *)(uintptr_t)arg1;
        if (!vmm_validate_user_range(space, user_snap, sizeof(*user_snap), true)) {
            ret = -BRUNOS_EFAULT;
        } else {
            struct brunos_proc_snapshot *ksnap =
                (struct brunos_proc_snapshot *)kmalloc(sizeof(*ksnap));
            if (ksnap == NULL) {
                ret = -BRUNOS_ENOMEM;
            } else {
                sched_snapshot_procs(ksnap);
                gui_fill_window_counts(ksnap);
                memcpy(user_snap, ksnap, sizeof(*ksnap));
                kfree(ksnap);
                ret = 0;
            }
        }
        break;
    }
    case SYS_THEME_CTL: {
        struct vmm_space *space = thread_current_space();
        uint32_t op = (uint32_t)arg1;
        struct brunos_theme *user_t = (struct brunos_theme *)(uintptr_t)arg2;
        if (!vmm_validate_user_range(space, user_t, sizeof(*user_t), op == THEME_OP_GET)) {
            ret = -BRUNOS_EFAULT;
        } else if (op == THEME_OP_GET) {
            struct brunos_theme kt;
            gui_theme_get(&kt);
            memcpy(user_t, &kt, sizeof(kt));
            ret = 0;
        } else if (op == THEME_OP_SET) {
            struct brunos_theme kt;
            memcpy(&kt, user_t, sizeof(kt));
            ret = gui_theme_set(&kt);
        } else {
            ret = -BRUNOS_EINVAL;
        }
        break;
    }
    default:
        ret = -BRUNOS_ENOSYS;
        break;
    }

    thread_exit_if_killed();
    return ret;
}

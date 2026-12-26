#include "drivers/tty.h"

#include "arch/spinlock.h"
#include "drivers/console.h"
#include "drivers/keyboard.h"
#include "drivers/serial.h"
#include "proc/sched.h"
#include "uapi/syscall.h"

#define TTY_IN_BUF_SIZE 256u
#define TTY_IN_BUF_MASK (TTY_IN_BUF_SIZE - 1u)

static spinlock_t g_tty_in_lock = SPINLOCK_INIT;
static uint8_t g_in_buf[TTY_IN_BUF_SIZE];
static uint32_t g_in_head = 0;
static uint32_t g_in_tail = 0;

static volatile bool g_screen_enabled = false;
static volatile uint64_t g_fg_pid = 0;
static volatile bool g_layout_changed = false;

/* Tiny ANSI stripper for clean COM1 serial mirroring. */
enum ser_ansi_state {
    SER_NORMAL = 0,
    SER_ESC    = 1,
    SER_CSI    = 2
};

static spinlock_t g_tty_ser_lock = SPINLOCK_INIT;
static enum ser_ansi_state g_ser_state = SER_NORMAL;

static void tty_in_push(uint8_t byte) {
    uint64_t flags = spin_lock_irqsave(&g_tty_in_lock);
    uint32_t next = (g_in_head + 1u) & TTY_IN_BUF_MASK;
    if (next != g_in_tail) {
        g_in_buf[g_in_head] = byte;
        g_in_head = next;
    }
    spin_unlock_irqrestore(&g_tty_in_lock, flags);
}

static void tty_in_push_str(const char *s) {
    while (*s != '\0') {
        tty_in_push((uint8_t)*s++);
    }
}

static size_t tty_in_pop_some(uint8_t *dst, size_t max_len) {
    uint64_t flags = spin_lock_irqsave(&g_tty_in_lock);
    size_t n = 0;
    while (n < max_len && g_in_tail != g_in_head) {
        dst[n++] = g_in_buf[g_in_tail];
        g_in_tail = (g_in_tail + 1u) & TTY_IN_BUF_MASK;
    }
    spin_unlock_irqrestore(&g_tty_in_lock, flags);
    return n;
}

static void tty_serial_mirror(const char *buf, size_t len) {
    uint64_t flags = spin_lock_irqsave(&g_tty_ser_lock);
    for (size_t i = 0; i < len; i++) {
        uint8_t b = (uint8_t)buf[i];
        if (g_ser_state == SER_ESC) {
            g_ser_state = (b == '[') ? SER_CSI : SER_NORMAL;
            continue;
        }
        if (g_ser_state == SER_CSI) {
            if (b >= 0x40 && b <= 0x7E) {
                g_ser_state = SER_NORMAL;
            }
            continue;
        }
        if (b == 0x1B) {
            g_ser_state = SER_ESC;
            continue;
        }
        if (b >= 0x80) {
            /* Encode Latin-1 byte to 2-byte UTF-8 for clean serial logs. */
            serial_putc((char)(0xC0u | (b >> 6)));
            serial_putc((char)(0x80u | (b & 0x3Fu)));
        } else {
            serial_putc((char)b);
        }
    }
    spin_unlock_irqrestore(&g_tty_ser_lock, flags);
}

static void tty_write_raw(const char *buf, size_t len) {
    if (len == 0) {
        return;
    }
    if (g_screen_enabled) {
        console_write(buf, len);
    }
    tty_serial_mirror(buf, len);
}

static int64_t tty_open_op(void *fs_data, const char *rel_path, uint32_t flags,
                           bool must_be_dir, struct vfs_file *out_file) {
    (void)fs_data; (void)rel_path; (void)flags; (void)must_be_dir; (void)out_file;
    return -BRUNOS_ENOSYS;
}

static int64_t tty_read_op(struct vfs_file *file, void *buf, size_t len) {
    (void)file;
    if (len == 0) {
        return 0;
    }

    uint8_t *dst = (uint8_t *)buf;
    for (;;) {
        size_t got = tty_in_pop_some(dst, len);
        if (got > 0) {
            return (int64_t)got;
        }
        thread_exit_if_killed();
        thread_sleep_ms(5);
    }
}

static int64_t tty_write_op(struct vfs_file *file, const void *buf, size_t len) {
    (void)file;
    tty_write_raw((const char *)buf, len);
    return (int64_t)len;
}

static int64_t tty_seek_op(struct vfs_file *file, int64_t offset, int whence) {
    (void)file; (void)offset; (void)whence;
    return -BRUNOS_EINVAL;
}

static int64_t tty_close_op(struct vfs_file *file) {
    (void)file;
    return 0;
}

static int64_t tty_stat_op(void *fs_data, const char *rel_path, bool must_be_dir,
                           struct vfs_stat *out_stat) {
    (void)fs_data; (void)rel_path; (void)must_be_dir; (void)out_stat;
    return -BRUNOS_ENOSYS;
}

static int64_t tty_readdir_op(struct vfs_file *file, struct vfs_dirent *out_entry) {
    (void)file; (void)out_entry;
    return -BRUNOS_ENOTDIR;
}

static int64_t tty_mkdir_op(void *fs_data, const char *rel_path) {
    (void)fs_data; (void)rel_path;
    return -BRUNOS_ENOSYS;
}

static int64_t tty_unlink_op(void *fs_data, const char *rel_path, bool must_be_dir) {
    (void)fs_data; (void)rel_path; (void)must_be_dir;
    return -BRUNOS_ENOSYS;
}

static int64_t tty_rename_op(void *fs_data, const char *old_rel, bool old_must_be_dir,
                              const char *new_rel, bool new_must_be_dir) {
    (void)fs_data; (void)old_rel; (void)old_must_be_dir;
    (void)new_rel; (void)new_must_be_dir;
    return -BRUNOS_ENOSYS;
}

static const struct vfs_fs_ops g_tty_ops = {
    .readonly    = false,
    .unlocked_io = true,
    .open        = tty_open_op,
    .read        = tty_read_op,
    .write       = tty_write_op,
    .seek        = tty_seek_op,
    .close       = tty_close_op,
    .stat        = tty_stat_op,
    .readdir     = tty_readdir_op,
    .mkdir       = tty_mkdir_op,
    .unlink      = tty_unlink_op,
    .rename      = tty_rename_op
};

static struct vfs_file g_tty_stdin = {
    .ops        = &g_tty_ops,
    .fs_data    = NULL,
    .node       = NULL,
    .open_flags = VFS_O_RDONLY,
    .type       = VFS_TYPE_FILE,
    .offset     = 0,
    .readonly   = false,
    .is_static  = true
};

static struct vfs_file g_tty_stdout = {
    .ops        = &g_tty_ops,
    .fs_data    = NULL,
    .node       = NULL,
    .open_flags = VFS_O_WRONLY,
    .type       = VFS_TYPE_FILE,
    .offset     = 0,
    .readonly   = false,
    .is_static  = true
};

static struct vfs_file g_tty_stderr = {
    .ops        = &g_tty_ops,
    .fs_data    = NULL,
    .node       = NULL,
    .open_flags = VFS_O_WRONLY,
    .type       = VFS_TYPE_FILE,
    .offset     = 0,
    .readonly   = false,
    .is_static  = true
};

void tty_init(void) {
    g_in_head = 0;
    g_in_tail = 0;
    g_screen_enabled = false;
    g_fg_pid = 0;
    g_layout_changed = false;
    g_ser_state = SER_NORMAL;
}

void tty_set_screen_enabled(bool enabled) {
    g_screen_enabled = enabled;
}

void tty_set_fg_pid(uint64_t pid) {
    g_fg_pid = pid;
}

uint64_t tty_get_fg_pid(void) {
    return g_fg_pid;
}

uint64_t tty_swap_fg_pid(uint64_t pid) {
    uint64_t irq = spin_lock_irqsave(&g_tty_in_lock);
    uint64_t old = g_fg_pid;
    g_fg_pid = pid;
    spin_unlock_irqrestore(&g_tty_in_lock, irq);
    return old;
}

void tty_restore_fg_pid(uint64_t expected_pid, uint64_t prev_pid) {
    uint64_t irq = spin_lock_irqsave(&g_tty_in_lock);
    if (g_fg_pid == expected_pid) {
        g_fg_pid = prev_pid;
    }
    spin_unlock_irqrestore(&g_tty_in_lock, irq);
}

bool tty_is_tty(const struct vfs_file *f) {
    return (f != NULL && f->ops == &g_tty_ops);
}

bool tty_consume_layout_changed(void) {
    bool ch = g_layout_changed;
    g_layout_changed = false;
    return ch;
}

void tty_poll_input(void) {
    struct key_event ev;
    while (kbd_pop_event(&ev)) {
        if (!ev.pressed) {
            continue;
        }
        if (ev.keycode == KEY_F2) {
            kbd_toggle_layout();
            g_layout_changed = true;
            continue;
        }
        if (ev.keycode == KEY_C && (ev.modifiers & KEY_MOD_CTRL) != 0) {
            uint64_t fg = g_fg_pid;
            if (fg != 0 && !thread_ignores_sigint(fg)) {
                (void)thread_kill(fg, -130);
            } else {
                tty_in_push(0x03u);
            }
            continue;
        }
        if (ev.keycode == KEY_L && (ev.modifiers & KEY_MOD_CTRL) != 0) {
            tty_in_push(0x0Cu);
            continue;
        }

        switch (ev.keycode) {
        case KEY_UP:     tty_in_push_str("\x1b[A"); break;
        case KEY_DOWN:   tty_in_push_str("\x1b[B"); break;
        case KEY_RIGHT:  tty_in_push_str("\x1b[C"); break;
        case KEY_LEFT:   tty_in_push_str("\x1b[D"); break;
        case KEY_HOME:   tty_in_push_str("\x1b[H"); break;
        case KEY_END:    tty_in_push_str("\x1b[F"); break;
        case KEY_DELETE: tty_in_push_str("\x1b[3~"); break;
        default:
            if ((ev.modifiers & KEY_MOD_CTRL) == 0 && ev.ch != 0) {
                tty_in_push(ev.ch);
            }
            break;
        }
    }
}

struct vfs_file *tty_stdin_file(void)  { return &g_tty_stdin; }
struct vfs_file *tty_stdout_file(void) { return &g_tty_stdout; }
struct vfs_file *tty_stderr_file(void) { return &g_tty_stderr; }
const struct vfs_fs_ops *tty_ops(void) { return &g_tty_ops; }

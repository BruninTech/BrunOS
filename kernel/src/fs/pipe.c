#include "fs/pipe.h"

#include "arch/spinlock.h"
#include "mm/heap.h"
#include "proc/sched.h"
#include "uapi/syscall.h"

#define PIPE_BUF_SIZE 4096u
#define PIPE_BUF_MASK (PIPE_BUF_SIZE - 1u)

struct pipe_state {
    spinlock_t lock;
    uint8_t buf[PIPE_BUF_SIZE];
    uint32_t head;
    uint32_t tail;
    uint32_t count;
    uint32_t readers;
    uint32_t writers;
    uint64_t fg_pid;
};

static int64_t pipe_open_op(void *fs_data, const char *rel_path, uint32_t flags,
                            bool must_be_dir, struct vfs_file *out_file) {
    (void)fs_data; (void)rel_path; (void)flags; (void)must_be_dir; (void)out_file;
    return -BRUNOS_ENOSYS;
}

static int64_t pipe_read_op(struct vfs_file *file, void *buf, size_t len) {
    struct pipe_state *p = (struct pipe_state *)file->node;
    if (p == NULL || len == 0) {
        return 0;
    }

    uint8_t *dst = (uint8_t *)buf;
    for (;;) {
        uint64_t irq = spin_lock_irqsave(&p->lock);
        if (p->count > 0) {
            size_t n = 0;
            while (n < len && p->count > 0) {
                dst[n++] = p->buf[p->tail];
                p->tail = (p->tail + 1u) & PIPE_BUF_MASK;
                p->count--;
            }
            spin_unlock_irqrestore(&p->lock, irq);
            return (int64_t)n;
        }
        if (p->writers == 0) {
            spin_unlock_irqrestore(&p->lock, irq);
            return 0; /* EOF */
        }
        spin_unlock_irqrestore(&p->lock, irq);

        if (file->open_flags & VFS_O_NONBLOCK) {
            return -BRUNOS_EAGAIN;
        }
        thread_exit_if_killed();
        thread_sleep_ms(5);
    }
}

static int64_t pipe_write_op(struct vfs_file *file, const void *buf, size_t len) {
    struct pipe_state *p = (struct pipe_state *)file->node;
    if (p == NULL || len == 0) {
        return 0;
    }

    const uint8_t *src = (const uint8_t *)buf;
    size_t written = 0;

    while (written < len) {
        /* Read fg_pid and ignore_sigint without nesting g_sched_lock inside p->lock. */
        uint64_t fg_snap = pipe_get_fg_pid(file);
        bool fg_killable = (fg_snap != 0 && !thread_ignores_sigint(fg_snap));

        uint64_t kill_pid = 0;
        uint64_t irq = spin_lock_irqsave(&p->lock);
        if (p->readers == 0) {
            spin_unlock_irqrestore(&p->lock, irq);
            return (written > 0) ? (int64_t)written : -BRUNOS_EPIPE;
        }

        while (written < len && p->count < PIPE_BUF_SIZE) {
            uint8_t b = src[written++];
            /* Intercept Ctrl+C (0x03) only when foreground child doesn't ignore SIGINT. */
            if (b == 0x03u && p->fg_pid != 0 && fg_killable && p->fg_pid == fg_snap) {
                kill_pid = p->fg_pid;
                break;
            }
            p->buf[p->head] = b;
            p->head = (p->head + 1u) & PIPE_BUF_MASK;
            p->count++;
        }
        spin_unlock_irqrestore(&p->lock, irq);

        if (kill_pid != 0) {
            (void)thread_kill(kill_pid, -130);
            continue;
        }
        if (written < len) {
            if (file->open_flags & VFS_O_NONBLOCK) {
                return (written > 0) ? (int64_t)written : -BRUNOS_EAGAIN;
            }
            thread_exit_if_killed();
            thread_sleep_ms(5);
        }
    }

    return (int64_t)written;
}

static int64_t pipe_seek_op(struct vfs_file *file, int64_t offset, int whence) {
    (void)file; (void)offset; (void)whence;
    return -BRUNOS_EINVAL;
}

static int64_t pipe_close_op(struct vfs_file *file) {
    struct pipe_state *p = (struct pipe_state *)file->node;
    if (p == NULL) {
        return 0;
    }

    uint32_t acc = file->open_flags & VFS_O_ACCMODE;
    bool free_it = false;
    uint64_t kill_pid = 0;

    uint64_t irq = spin_lock_irqsave(&p->lock);
    if (acc == VFS_O_RDONLY && p->readers > 0) {
        p->readers--;
    } else if (acc == VFS_O_WRONLY && p->writers > 0) {
        p->writers--;
        if (p->writers == 0 && p->fg_pid != 0) {
            kill_pid = p->fg_pid;
        }
    }
    if (p->readers == 0 && p->writers == 0) {
        free_it = true;
    }
    spin_unlock_irqrestore(&p->lock, irq);

    if (kill_pid != 0) {
        (void)thread_kill(kill_pid, -137);
    }
    if (free_it) {
        kfree(p);
    }
    file->node = NULL;
    return 0;
}

static int64_t pipe_stat_op(void *fs_data, const char *rel_path, bool must_be_dir,
                            struct vfs_stat *out_stat) {
    (void)fs_data; (void)rel_path; (void)must_be_dir; (void)out_stat;
    return -BRUNOS_ENOSYS;
}

static int64_t pipe_readdir_op(struct vfs_file *file, struct vfs_dirent *out_entry) {
    (void)file; (void)out_entry;
    return -BRUNOS_ENOTDIR;
}

static int64_t pipe_mkdir_op(void *fs_data, const char *rel_path) {
    (void)fs_data; (void)rel_path;
    return -BRUNOS_ENOSYS;
}

static int64_t pipe_unlink_op(void *fs_data, const char *rel_path, bool must_be_dir) {
    (void)fs_data; (void)rel_path; (void)must_be_dir;
    return -BRUNOS_ENOSYS;
}

static int64_t pipe_rename_op(void *fs_data, const char *old_rel, bool old_must_be_dir,
                               const char *new_rel, bool new_must_be_dir) {
    (void)fs_data; (void)old_rel; (void)old_must_be_dir;
    (void)new_rel; (void)new_must_be_dir;
    return -BRUNOS_ENOSYS;
}

static const struct vfs_fs_ops g_pipe_ops = {
    .readonly    = false,
    .unlocked_io = true,
    .open        = pipe_open_op,
    .read        = pipe_read_op,
    .write       = pipe_write_op,
    .seek        = pipe_seek_op,
    .close       = pipe_close_op,
    .stat        = pipe_stat_op,
    .readdir     = pipe_readdir_op,
    .mkdir       = pipe_mkdir_op,
    .unlink      = pipe_unlink_op,
    .rename      = pipe_rename_op
};

int64_t pipe_create_pair(struct vfs_file **fds, int out_fds[2], uint32_t flags) {
    if (fds == NULL || out_fds == NULL) {
        return -BRUNOS_EINVAL;
    }

    int rslot = -1, wslot = -1;
    for (int i = 3; i < (int)VFS_MAX_FDS; i++) {
        if (fds[i] == NULL) {
            if (rslot < 0) rslot = i;
            else { wslot = i; break; }
        }
    }
    if (rslot < 0 || wslot < 0) {
        return -BRUNOS_EMFILE;
    }

    struct pipe_state *p = (struct pipe_state *)kmalloc(sizeof(struct pipe_state));
    if (p == NULL) {
        return -BRUNOS_ENOMEM;
    }
    p->lock = (spinlock_t)SPINLOCK_INIT;
    p->head = 0;
    p->tail = 0;
    p->count = 0;
    p->readers = 1;
    p->writers = 1;
    p->fg_pid = 0;

    struct vfs_file *rf = vfs_alloc_file(&g_pipe_ops, NULL, p,
                                         VFS_O_RDONLY | (flags & VFS_O_NONBLOCK),
                                         VFS_TYPE_FILE);
    struct vfs_file *wf = vfs_alloc_file(&g_pipe_ops, NULL, p,
                                         VFS_O_WRONLY,
                                         VFS_TYPE_FILE);
    if (rf == NULL || wf == NULL) {
        if (rf) vfs_free_unlinked_file(rf);
        if (wf) vfs_free_unlinked_file(wf);
        kfree(p);
        return -BRUNOS_ENOMEM;
    }

    fds[rslot] = rf;
    fds[wslot] = wf;
    out_fds[0] = rslot;
    out_fds[1] = wslot;
    return 0;
}

struct vfs_file *pipe_dup_file(struct vfs_file *src) {
    if (src == NULL || !pipe_is_pipe(src)) {
        return NULL;
    }
    struct pipe_state *p = (struct pipe_state *)src->node;
    struct vfs_file *dup = vfs_alloc_file(&g_pipe_ops, NULL, p,
                                          src->open_flags, VFS_TYPE_FILE);
    if (dup == NULL) {
        return NULL;
    }
    uint64_t irq = spin_lock_irqsave(&p->lock);
    uint32_t acc = src->open_flags & VFS_O_ACCMODE;
    if (acc == VFS_O_RDONLY) p->readers++;
    else if (acc == VFS_O_WRONLY) p->writers++;
    spin_unlock_irqrestore(&p->lock, irq);
    return dup;
}

bool pipe_is_pipe(const struct vfs_file *f) {
    return (f != NULL && f->ops == &g_pipe_ops);
}

void pipe_set_fg_pid(struct vfs_file *f, uint64_t pid) {
    if (!pipe_is_pipe(f)) {
        return;
    }
    struct pipe_state *p = (struct pipe_state *)f->node;
    uint64_t irq = spin_lock_irqsave(&p->lock);
    p->fg_pid = pid;
    spin_unlock_irqrestore(&p->lock, irq);
}

uint64_t pipe_get_fg_pid(struct vfs_file *f) {
    if (!pipe_is_pipe(f)) {
        return 0;
    }
    struct pipe_state *p = (struct pipe_state *)f->node;
    uint64_t irq = spin_lock_irqsave(&p->lock);
    uint64_t pid = p->fg_pid;
    spin_unlock_irqrestore(&p->lock, irq);
    return pid;
}

uint64_t pipe_swap_fg_pid(struct vfs_file *f, uint64_t pid) {
    if (!pipe_is_pipe(f)) {
        return 0;
    }
    struct pipe_state *p = (struct pipe_state *)f->node;
    uint64_t irq = spin_lock_irqsave(&p->lock);
    uint64_t old = p->fg_pid;
    p->fg_pid = pid;
    spin_unlock_irqrestore(&p->lock, irq);
    return old;
}

void pipe_restore_fg_pid(struct vfs_file *f, uint64_t expected_pid, uint64_t prev_pid) {
    if (!pipe_is_pipe(f)) {
        return;
    }
    struct pipe_state *p = (struct pipe_state *)f->node;
    uint64_t irq = spin_lock_irqsave(&p->lock);
    if (p->fg_pid == expected_pid) {
        p->fg_pid = prev_pid;
    }
    spin_unlock_irqrestore(&p->lock, irq);
}

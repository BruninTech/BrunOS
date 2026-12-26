#include "fs/vfs.h"

#include "arch/panic.h"
#include "arch/spinlock.h"
#include "drivers/ata.h"
#include "drivers/blk.h"
#include "drivers/rtc.h"
#include "drivers/tty.h"
#include "fs/fat32.h"
#include "fs/initrd.h"
#include "fs/ramfs.h"
#include "gui/compositor.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "mm/pmm.h"
#include "uapi/syscall.h"

#define VFS_MAX_MOUNTS 4u

struct vfs_mount {
    char prefix[VFS_PATH_MAX];
    size_t prefix_len;
    const struct vfs_fs_ops *ops;
    void *fs_data;
    bool used;
};

static spinlock_t g_vfs_lock = SPINLOCK_INIT;
static struct vfs_mount g_mounts[VFS_MAX_MOUNTS];
static uint64_t g_open_files = 0;
static bool g_disk_mounted = false;
static bool g_disable_disk = false;
static void *g_ramfs_data  = NULL;
static int g_skipped_drives = 0;
static char g_disk_status[96] = "RAM only";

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

static int64_t vfs_normalize_path(const char *raw, char out[VFS_PATH_MAX],
                                  bool *out_trailing_slash) {
    if (raw == NULL) {
        return -BRUNOS_EINVAL;
    }
    if (raw[0] == '\0') {
        return -BRUNOS_ENOENT;
    }
    if (raw[0] != '/') {
        return -BRUNOS_EINVAL;
    }

    size_t raw_len = strlen(raw);
    if (raw_len >= VFS_PATH_MAX) {
        return -BRUNOS_ENAMETOOLONG;
    }

    bool trailing_slash = (raw_len > 1 && raw[raw_len - 1] == '/');
    size_t out_len = 0;
    out[0] = '/';
    out[1] = '\0';
    out_len = 1;

    size_t i = 0;
    while (i < raw_len) {
        while (i < raw_len && raw[i] == '/') {
            i++;
        }
        if (i >= raw_len) {
            break;
        }

        size_t start = i;
        while (i < raw_len && raw[i] != '/') {
            i++;
        }
        size_t seg_len = i - start;
        if (seg_len >= VFS_NAME_MAX) {
            return -BRUNOS_ENAMETOOLONG;
        }

        if (seg_len == 1 && raw[start] == '.') {
            continue;
        }
        if (seg_len == 2 && raw[start] == '.' && raw[start + 1] == '.') {
            if (out_len > 1) {
                while (out_len > 1 && out[out_len - 1] != '/') {
                    out_len--;
                }
                if (out_len > 1) {
                    out_len--;
                }
                out[out_len] = '\0';
            }
            continue;
        }

        size_t need = (out_len > 1 ? 1u : 0u) + seg_len;
        if (out_len + need >= VFS_PATH_MAX) {
            return -BRUNOS_ENAMETOOLONG;
        }
        if (out_len > 1) {
            out[out_len++] = '/';
        }
        memcpy(out + out_len, raw + start, seg_len);
        out_len += seg_len;
        out[out_len] = '\0';
    }

    if (out_trailing_slash != NULL) {
        *out_trailing_slash = trailing_slash && (out_len > 1);
    }
    return 0;
}

static bool vfs_mount_register_locked(const char *prefix, const struct vfs_fs_ops *ops,
                                      void *fs_data) {
    for (size_t i = 0; i < VFS_MAX_MOUNTS; i++) {
        if (!g_mounts[i].used) {
            strcpy(g_mounts[i].prefix, prefix);
            g_mounts[i].prefix_len = strlen(prefix);
            g_mounts[i].ops = ops;
            g_mounts[i].fs_data = fs_data;
            g_mounts[i].used = true;
            return true;
        }
    }
    return false;
}

static const struct vfs_mount *vfs_resolve_mount_locked(const char *norm_path,
                                                        const char **out_rel) {
    const struct vfs_mount *best = NULL;
    size_t best_len = 0;

    for (size_t i = 0; i < VFS_MAX_MOUNTS; i++) {
        const struct vfs_mount *m = &g_mounts[i];
        if (!m->used) continue;

        if (m->prefix_len == 1 && m->prefix[0] == '/') {
            if (best == NULL) {
                best = m;
                best_len = 1;
            }
            continue;
        }

        if (strncmp(norm_path, m->prefix, m->prefix_len) == 0 &&
            (norm_path[m->prefix_len] == '\0' || norm_path[m->prefix_len] == '/')) {
            if (m->prefix_len > best_len) {
                best = m;
                best_len = m->prefix_len;
            }
        }
    }

    if (best == NULL) {
        return NULL;
    }

    if (out_rel != NULL) {
        if (best->prefix_len == 1 && best->prefix[0] == '/') {
            *out_rel = norm_path;
        } else if (norm_path[best->prefix_len] == '\0') {
            *out_rel = "/";
        } else {
            *out_rel = norm_path + best->prefix_len;
        }
    }
    return best;
}

static bool vfs_is_protected_mount_path(const char *norm_path) {
    if (strcmp(norm_path, "/") == 0) {
        return true;
    }
    for (size_t i = 0; i < VFS_MAX_MOUNTS; i++) {
        if (g_mounts[i].used && strcmp(norm_path, g_mounts[i].prefix) == 0) {
            return true;
        }
    }
    return false;
}

static int64_t vfs_open_internal_locked(const char *path, uint32_t flags,
                                        struct vfs_file **out_file) {
    uint32_t acc = flags & VFS_O_ACCMODE;
    if (acc == 3u) {
        return -BRUNOS_EINVAL;
    }
    if ((flags & ~(VFS_O_ACCMODE | VFS_O_CREAT | VFS_O_TRUNC | VFS_O_APPEND)) != 0) {
        return -BRUNOS_EINVAL;
    }

    char norm[VFS_PATH_MAX];
    bool trailing_slash = false;
    int64_t err = vfs_normalize_path(path, norm, &trailing_slash);
    if (err < 0) {
        return err;
    }

    const char *rel = NULL;
    const struct vfs_mount *m = vfs_resolve_mount_locked(norm, &rel);
    if (m == NULL) {
        return -BRUNOS_ENOENT;
    }

    bool wants_write = (acc == VFS_O_WRONLY || acc == VFS_O_RDWR ||
                        (flags & (VFS_O_CREAT | VFS_O_TRUNC)) != 0);
    if (m->ops->readonly && wants_write) {
        return -BRUNOS_EROFS;
    }

    struct vfs_file *f = (struct vfs_file *)kmalloc(sizeof(struct vfs_file));
    if (f == NULL) {
        return -BRUNOS_ENOMEM;
    }
    memset(f, 0, sizeof(*f));
    f->ops = m->ops;
    f->fs_data = m->fs_data;
    f->open_flags = flags;
    f->readonly = m->ops->readonly;

    int64_t rc = m->ops->open(m->fs_data, rel, flags, trailing_slash, f);
    if (rc < 0) {
        kfree(f);
        return rc;
    }

    g_open_files++;
    *out_file = f;
    return 0;
}

static void vfs_close_file_locked(struct vfs_file *f) {
    if (f == NULL || f->is_static) {
        return;
    }
    if (f->ops && f->ops->close) {
        (void)f->ops->close(f);
    }
    if (g_open_files > 0) {
        g_open_files--;
    }
    kfree(f);
}

void vfs_init_stdio(struct vfs_file **fds) {
    if (fds == NULL) {
        return;
    }
    fds[0] = tty_stdin_file();
    fds[1] = tty_stdout_file();
    fds[2] = tty_stderr_file();
}

struct vfs_file *vfs_alloc_file(const struct vfs_fs_ops *ops, void *fs_data,
                                void *node, uint32_t open_flags, uint32_t type) {
    struct vfs_file *f = (struct vfs_file *)kmalloc(sizeof(struct vfs_file));
    if (f == NULL) {
        return NULL;
    }
    memset(f, 0, sizeof(*f));
    f->ops = ops;
    f->fs_data = fs_data;
    f->node = node;
    f->open_flags = open_flags;
    f->type = type;
    f->readonly = (ops != NULL) ? ops->readonly : false;
    f->is_static = false;

    uint64_t irq = spin_lock_irqsave(&g_vfs_lock);
    g_open_files++;
    spin_unlock_irqrestore(&g_vfs_lock, irq);
    return f;
}

void vfs_free_unlinked_file(struct vfs_file *f) {
    if (f == NULL) {
        return;
    }
    uint64_t irq = spin_lock_irqsave(&g_vfs_lock);
    if (g_open_files > 0) {
        g_open_files--;
    }
    spin_unlock_irqrestore(&g_vfs_lock, irq);
    kfree(f);
}

struct vfs_file *vfs_get_file(struct vfs_file **fds, int fd) {
    if (fds == NULL || fd < 0 || fd >= (int)VFS_MAX_FDS) {
        return NULL;
    }
    uint64_t irq = spin_lock_irqsave(&g_vfs_lock);
    struct vfs_file *f = fds[fd];
    spin_unlock_irqrestore(&g_vfs_lock, irq);
    return f;
}

void vfs_init(const struct limine_module_response *mods, bool disable_disk) {
    memset(g_mounts, 0, sizeof(g_mounts));
    g_open_files = 0;
    g_disk_mounted = false;
    g_skipped_drives = 0;
    strcpy(g_disk_status, "RAM only");

    if (mods == NULL || mods->module_count == 0) {
        kernel_panic("vfs_init: no Limine modules loaded");
    }

    const struct limine_file *initrd_mod = find_module(mods, "/boot/initrd.tar");
    if (initrd_mod == NULL) {
        kernel_panic("vfs_init: missing /boot/initrd.tar Limine module");
    }

    const struct limine_file *wad_mod = find_module(mods, "/DOOM.WAD");
    void *wad_addr = NULL;
    size_t wad_size = 0;
    if (wad_mod != NULL) {
        wad_addr = wad_mod->address;
        wad_size = (size_t)wad_mod->size;
    } else {
        kprintf("[WARN] /DOOM.WAD module not present; DOOM will be unavailable\n");
    }

    void *ramfs_data = ramfs_create();
    if (ramfs_data == NULL) {
        kernel_panic("vfs_init: failed to create RAMFS");
    }
    g_ramfs_data = ramfs_data;
    g_disable_disk = disable_disk;

    if (!vfs_mount_register_locked("/", ramfs_ops(), ramfs_data)) {
        kernel_panic("vfs_init: failed to mount RAMFS at /");
    }

    /* Pre-create the /initrd mountpoint directory in RAMFS. */
    int64_t mk = ramfs_ops()->mkdir(ramfs_data, "/initrd");
    if (mk < 0) {
        kernel_panic("vfs_init: failed to create /initrd mountpoint in RAMFS");
    }

    void *initrd_data = initrd_create(initrd_mod->address, (size_t)initrd_mod->size,
                                      wad_addr, wad_size);
    if (initrd_data == NULL) {
        kernel_panic("vfs_init: failed to parse initrd.tar");
    }

    if (!vfs_mount_register_locked("/initrd", initrd_ops(), initrd_data)) {
        kernel_panic("vfs_init: failed to mount initrd at /initrd");
    }

    kprintf("[OK] VFS ready: / (RAMFS rw), /initrd (initrd %lu B + DOOM.WAD %lu B ro)\n",
            (uint64_t)initrd_mod->size, (uint64_t)wad_size);

    blk_init();
    if (disable_disk) {
        strcpy(g_disk_status, "RAM only (disk disabled / safe mode)");
        kprintf("[INFO] Disk probing disabled (nodisk/safe mode); using RAM only\n");
        return;
    }

    ata_init();
    (void)vfs_try_mount_disk();
}

bool vfs_try_mount_disk(void) {
    if (g_disable_disk || g_ramfs_data == NULL) {
        return false;
    }
    uint64_t irq = spin_lock_irqsave(&g_vfs_lock);
    if (g_disk_mounted) {
        spin_unlock_irqrestore(&g_vfs_lock, irq);
        return true;
    }
    spin_unlock_irqrestore(&g_vfs_lock, irq);

    int total_devs = blk_device_count();
    if (total_devs <= 0) {
        strcpy(g_disk_status, "RAM only (no ATA/USB disk found)");
        kprintf("[INFO] No ATA disk found; /disk not mounted (using RAM only)\n");
        return false;
    }

    void *fat_data = fat32_mount();
    if (fat_data == NULL) {
        g_skipped_drives = total_devs;
        ksnprintf(g_disk_status, sizeof(g_disk_status),
                  "RAM only (no BRUNOS64 disk; %d untouched)", total_devs);
        kprintf("[SAFE] No BRUNOS64 volume found; %d drive(s) left untouched. Using RAM only.\n",
                total_devs);
        return false;
    }

    irq = spin_lock_irqsave(&g_vfs_lock);
    if (g_disk_mounted) {
        spin_unlock_irqrestore(&g_vfs_lock, irq);
        return true;
    }
    /* /disk mountpoint may already exist if a previous attempt failed halfway. */
    struct vfs_stat dummy;
    if (ramfs_ops()->stat(g_ramfs_data, "/disk", true, &dummy) != 0) {
        if (ramfs_ops()->mkdir(g_ramfs_data, "/disk") != 0) {
            spin_unlock_irqrestore(&g_vfs_lock, irq);
            kprintf("[WARN] Failed to create /disk mountpoint\n");
            return false;
        }
    }
    if (!vfs_mount_register_locked("/disk", fat32_ops(), fat_data)) {
        spin_unlock_irqrestore(&g_vfs_lock, irq);
        strcpy(g_disk_status, "RAM only (failed to mount /disk)");
        kprintf("[WARN] Failed to register FAT32 mount at /disk\n");
        return false;
    }
    g_disk_mounted = true;
    g_skipped_drives = (total_devs > 1) ? (total_devs - 1) : 0;
    ksnprintf(g_disk_status, sizeof(g_disk_status),
              "/disk (FAT32 BRUNOS64, %lu MiB free)",
              fat32_free_bytes(fat_data) / (1024ULL * 1024ULL));
    spin_unlock_irqrestore(&g_vfs_lock, irq);

    kprintf("[OK] Disk mounted at /disk (FAT32 LFN BRUNOS64, %lu MiB total, %lu MiB free)\n",
            fat32_total_bytes(fat_data) / (1024ULL * 1024ULL),
            fat32_free_bytes(fat_data) / (1024ULL * 1024ULL));
    rtc_load_config();
    if (gui_is_initialized()) {
        gui_refresh_disk_status();
    }
    return true;
}

bool vfs_disk_mounted(void) {
    return g_disk_mounted;
}

int vfs_skipped_drive_count(void) {
    return g_skipped_drives;
}

const char *vfs_disk_status(void) {
    return g_disk_status;
}

int64_t vfs_open(struct vfs_file **fds, const char *path, uint32_t flags) {
    if (fds == NULL) {
        return -BRUNOS_EINVAL;
    }

    uint64_t irq = spin_lock_irqsave(&g_vfs_lock);
    int slot = -1;
    for (int i = 3; i < (int)VFS_MAX_FDS; i++) {
        if (fds[i] == NULL) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        spin_unlock_irqrestore(&g_vfs_lock, irq);
        return -BRUNOS_EMFILE;
    }

    struct vfs_file *f = NULL;
    int64_t rc = vfs_open_internal_locked(path, flags, &f);
    if (rc < 0) {
        spin_unlock_irqrestore(&g_vfs_lock, irq);
        return rc;
    }

    fds[slot] = f;
    spin_unlock_irqrestore(&g_vfs_lock, irq);
    return (int64_t)slot;
}

int64_t vfs_read(struct vfs_file **fds, int fd, void *buf, size_t len) {
    if (fds == NULL || fd < 0 || fd >= (int)VFS_MAX_FDS) {
        return -BRUNOS_EBADF;
    }
    if (buf == NULL && len > 0) {
        return -BRUNOS_EFAULT;
    }

    uint64_t irq = spin_lock_irqsave(&g_vfs_lock);
    struct vfs_file *f = fds[fd];
    if (f == NULL) {
        spin_unlock_irqrestore(&g_vfs_lock, irq);
        return -BRUNOS_EBADF;
    }
    if (f->type == VFS_TYPE_DIR) {
        spin_unlock_irqrestore(&g_vfs_lock, irq);
        return -BRUNOS_EISDIR;
    }
    uint32_t acc = f->open_flags & VFS_O_ACCMODE;
    if (acc == VFS_O_WRONLY) {
        spin_unlock_irqrestore(&g_vfs_lock, irq);
        return -BRUNOS_EBADF;
    }
    if (f->ops->unlocked_io) {
        const struct vfs_fs_ops *ops = f->ops;
        spin_unlock_irqrestore(&g_vfs_lock, irq);
        return ops->read(f, buf, len);
    }
    int64_t rc = f->ops->read(f, buf, len);
    spin_unlock_irqrestore(&g_vfs_lock, irq);
    return rc;
}

int64_t vfs_write(struct vfs_file **fds, int fd, const void *buf, size_t len) {
    if (fds == NULL || fd < 0 || fd >= (int)VFS_MAX_FDS) {
        return -BRUNOS_EBADF;
    }
    if (buf == NULL && len > 0) {
        return -BRUNOS_EFAULT;
    }

    uint64_t irq = spin_lock_irqsave(&g_vfs_lock);
    struct vfs_file *f = fds[fd];
    if (f == NULL) {
        spin_unlock_irqrestore(&g_vfs_lock, irq);
        return -BRUNOS_EBADF;
    }
    if (f->type == VFS_TYPE_DIR) {
        spin_unlock_irqrestore(&g_vfs_lock, irq);
        return -BRUNOS_EISDIR;
    }
    if (f->readonly) {
        spin_unlock_irqrestore(&g_vfs_lock, irq);
        return -BRUNOS_EROFS;
    }
    uint32_t acc = f->open_flags & VFS_O_ACCMODE;
    if (acc == VFS_O_RDONLY) {
        spin_unlock_irqrestore(&g_vfs_lock, irq);
        return -BRUNOS_EBADF;
    }
    if (f->ops->unlocked_io) {
        const struct vfs_fs_ops *ops = f->ops;
        spin_unlock_irqrestore(&g_vfs_lock, irq);
        return ops->write(f, buf, len);
    }
    int64_t rc = f->ops->write(f, buf, len);
    spin_unlock_irqrestore(&g_vfs_lock, irq);
    return rc;
}

int64_t vfs_seek(struct vfs_file **fds, int fd, int64_t offset, int whence) {
    if (fds == NULL || fd < 3 || fd >= (int)VFS_MAX_FDS) {
        return -BRUNOS_EBADF;
    }
    if (whence != VFS_SEEK_SET && whence != VFS_SEEK_CUR && whence != VFS_SEEK_END) {
        return -BRUNOS_EINVAL;
    }

    uint64_t irq = spin_lock_irqsave(&g_vfs_lock);
    struct vfs_file *f = fds[fd];
    if (f == NULL) {
        spin_unlock_irqrestore(&g_vfs_lock, irq);
        return -BRUNOS_EBADF;
    }
    if (f->type == VFS_TYPE_DIR) {
        spin_unlock_irqrestore(&g_vfs_lock, irq);
        return -BRUNOS_EISDIR;
    }
    int64_t rc = f->ops->seek(f, offset, whence);
    spin_unlock_irqrestore(&g_vfs_lock, irq);
    return rc;
}

int64_t vfs_close(struct vfs_file **fds, int fd) {
    if (fds == NULL || fd < 3 || fd >= (int)VFS_MAX_FDS) {
        return -BRUNOS_EBADF;
    }

    uint64_t irq = spin_lock_irqsave(&g_vfs_lock);
    struct vfs_file *f = fds[fd];
    if (f == NULL) {
        spin_unlock_irqrestore(&g_vfs_lock, irq);
        return -BRUNOS_EBADF;
    }
    fds[fd] = NULL;
    vfs_close_file_locked(f);
    spin_unlock_irqrestore(&g_vfs_lock, irq);
    return 0;
}

int64_t vfs_stat(const char *path, struct vfs_stat *out_stat) {
    if (out_stat == NULL) {
        return -BRUNOS_EFAULT;
    }

    char norm[VFS_PATH_MAX];
    bool trailing_slash = false;
    int64_t err = vfs_normalize_path(path, norm, &trailing_slash);
    if (err < 0) {
        return err;
    }

    uint64_t irq = spin_lock_irqsave(&g_vfs_lock);
    const char *rel = NULL;
    const struct vfs_mount *m = vfs_resolve_mount_locked(norm, &rel);
    if (m == NULL) {
        spin_unlock_irqrestore(&g_vfs_lock, irq);
        return -BRUNOS_ENOENT;
    }

    memset(out_stat, 0, sizeof(*out_stat));
    int64_t rc = m->ops->stat(m->fs_data, rel, trailing_slash, out_stat);
    spin_unlock_irqrestore(&g_vfs_lock, irq);
    return rc;
}

int64_t vfs_readdir(struct vfs_file **fds, int fd, struct vfs_dirent *out_entry) {
    if (fds == NULL || fd < 3 || fd >= (int)VFS_MAX_FDS) {
        return -BRUNOS_EBADF;
    }
    if (out_entry == NULL) {
        return -BRUNOS_EFAULT;
    }

    uint64_t irq = spin_lock_irqsave(&g_vfs_lock);
    struct vfs_file *f = fds[fd];
    if (f == NULL) {
        spin_unlock_irqrestore(&g_vfs_lock, irq);
        return -BRUNOS_EBADF;
    }
    if (f->type != VFS_TYPE_DIR) {
        spin_unlock_irqrestore(&g_vfs_lock, irq);
        return -BRUNOS_ENOTDIR;
    }

    memset(out_entry, 0, sizeof(*out_entry));
    int64_t rc = f->ops->readdir(f, out_entry);
    spin_unlock_irqrestore(&g_vfs_lock, irq);
    return rc;
}

int64_t vfs_mkdir(const char *path) {
    char norm[VFS_PATH_MAX];
    bool trailing_slash = false;
    int64_t err = vfs_normalize_path(path, norm, &trailing_slash);
    if (err < 0) {
        return err;
    }
    (void)trailing_slash;

    uint64_t irq = spin_lock_irqsave(&g_vfs_lock);
    if (vfs_is_protected_mount_path(norm)) {
        spin_unlock_irqrestore(&g_vfs_lock, irq);
        return -BRUNOS_EEXIST;
    }

    const char *rel = NULL;
    const struct vfs_mount *m = vfs_resolve_mount_locked(norm, &rel);
    if (m == NULL) {
        spin_unlock_irqrestore(&g_vfs_lock, irq);
        return -BRUNOS_ENOENT;
    }
    if (m->ops->readonly) {
        spin_unlock_irqrestore(&g_vfs_lock, irq);
        return -BRUNOS_EROFS;
    }

    int64_t rc = m->ops->mkdir(m->fs_data, rel);
    spin_unlock_irqrestore(&g_vfs_lock, irq);
    return rc;
}

int64_t vfs_unlink(const char *path) {
    char norm[VFS_PATH_MAX];
    bool trailing_slash = false;
    int64_t err = vfs_normalize_path(path, norm, &trailing_slash);
    if (err < 0) {
        return err;
    }

    uint64_t irq = spin_lock_irqsave(&g_vfs_lock);
    if (vfs_is_protected_mount_path(norm)) {
        spin_unlock_irqrestore(&g_vfs_lock, irq);
        return -BRUNOS_EBUSY;
    }

    const char *rel = NULL;
    const struct vfs_mount *m = vfs_resolve_mount_locked(norm, &rel);
    if (m == NULL) {
        spin_unlock_irqrestore(&g_vfs_lock, irq);
        return -BRUNOS_ENOENT;
    }
    if (m->ops->readonly) {
        spin_unlock_irqrestore(&g_vfs_lock, irq);
        return -BRUNOS_EROFS;
    }

    int64_t rc = m->ops->unlink(m->fs_data, rel, trailing_slash);
    spin_unlock_irqrestore(&g_vfs_lock, irq);
    return rc;
}

int64_t vfs_rename(const char *old_path, const char *new_path) {
    char old_norm[VFS_PATH_MAX];
    char new_norm[VFS_PATH_MAX];
    bool old_slash = false;
    bool new_slash = false;

    int64_t err = vfs_normalize_path(old_path, old_norm, &old_slash);
    if (err < 0) {
        return err;
    }
    err = vfs_normalize_path(new_path, new_norm, &new_slash);
    if (err < 0) {
        return err;
    }

    uint64_t irq = spin_lock_irqsave(&g_vfs_lock);
    if (vfs_is_protected_mount_path(old_norm) || vfs_is_protected_mount_path(new_norm)) {
        spin_unlock_irqrestore(&g_vfs_lock, irq);
        return -BRUNOS_EBUSY;
    }

    const char *old_rel = NULL;
    const char *new_rel = NULL;
    const struct vfs_mount *old_m = vfs_resolve_mount_locked(old_norm, &old_rel);
    const struct vfs_mount *new_m = vfs_resolve_mount_locked(new_norm, &new_rel);
    if (old_m == NULL || new_m == NULL) {
        spin_unlock_irqrestore(&g_vfs_lock, irq);
        return -BRUNOS_ENOENT;
    }
    if (old_m != new_m) {
        spin_unlock_irqrestore(&g_vfs_lock, irq);
        return -BRUNOS_EXDEV;
    }
    if (old_m->ops->readonly) {
        spin_unlock_irqrestore(&g_vfs_lock, irq);
        return -BRUNOS_EROFS;
    }

    int64_t rc = old_m->ops->rename(old_m->fs_data, old_rel, old_slash,
                                    new_rel, new_slash);
    spin_unlock_irqrestore(&g_vfs_lock, irq);
    return rc;
}

void vfs_close_all(struct vfs_file **fds) {
    if (fds == NULL) {
        return;
    }

    uint64_t irq = spin_lock_irqsave(&g_vfs_lock);
    for (int i = 0; i < (int)VFS_MAX_FDS; i++) {
        if (fds[i] != NULL) {
            struct vfs_file *f = fds[i];
            fds[i] = NULL;
            vfs_close_file_locked(f);
        }
    }
    spin_unlock_irqrestore(&g_vfs_lock, irq);
}

int64_t vfs_kernel_open(const char *path, uint32_t flags, struct vfs_file **out_file) {
    if (out_file == NULL) {
        return -BRUNOS_EINVAL;
    }
    *out_file = NULL;

    uint64_t irq = spin_lock_irqsave(&g_vfs_lock);
    int64_t rc = vfs_open_internal_locked(path, flags, out_file);
    spin_unlock_irqrestore(&g_vfs_lock, irq);
    return rc;
}

int64_t vfs_kernel_read(struct vfs_file *file, void *buf, size_t len) {
    if (file == NULL) {
        return -BRUNOS_EBADF;
    }
    if (buf == NULL && len > 0) {
        return -BRUNOS_EINVAL;
    }

    uint64_t irq = spin_lock_irqsave(&g_vfs_lock);
    if (file->type == VFS_TYPE_DIR) {
        spin_unlock_irqrestore(&g_vfs_lock, irq);
        return -BRUNOS_EISDIR;
    }
    int64_t rc = file->ops->read(file, buf, len);
    spin_unlock_irqrestore(&g_vfs_lock, irq);
    return rc;
}

int64_t vfs_kernel_size(struct vfs_file *file, uint64_t *out_size) {
    if (file == NULL || out_size == NULL) {
        return -BRUNOS_EINVAL;
    }

    uint64_t irq = spin_lock_irqsave(&g_vfs_lock);
    if (file->type == VFS_TYPE_DIR) {
        spin_unlock_irqrestore(&g_vfs_lock, irq);
        return -BRUNOS_EISDIR;
    }
    uint64_t saved = file->offset;
    int64_t end = file->ops->seek(file, 0, VFS_SEEK_END);
    (void)file->ops->seek(file, (int64_t)saved, VFS_SEEK_SET);
    spin_unlock_irqrestore(&g_vfs_lock, irq);

    if (end < 0) {
        return end;
    }
    *out_size = (uint64_t)end;
    return 0;
}

void vfs_kernel_close(struct vfs_file *file) {
    if (file == NULL) {
        return;
    }
    uint64_t irq = spin_lock_irqsave(&g_vfs_lock);
    vfs_close_file_locked(file);
    spin_unlock_irqrestore(&g_vfs_lock, irq);
}

uint64_t vfs_open_file_count(void) {
    uint64_t irq = spin_lock_irqsave(&g_vfs_lock);
    uint64_t count = g_open_files;
    spin_unlock_irqrestore(&g_vfs_lock, irq);
    return count;
}

uint32_t vfs_get_mount_stats(struct brunos_fs_entry *out, uint32_t max_entries) {
    if (out == NULL || max_entries == 0) {
        return 0;
    }
    uint32_t n = 0;
    uint64_t irq = spin_lock_irqsave(&g_vfs_lock);
    for (size_t i = 0; i < VFS_MAX_MOUNTS && n < max_entries; i++) {
        const struct vfs_mount *m = &g_mounts[i];
        if (!m->used) continue;
        struct brunos_fs_entry *e = &out[n];
        memset(e, 0, sizeof(*e));
        strncpy(e->mount, m->prefix, sizeof(e->mount) - 1);
        if (m->ops == ramfs_ops()) {
            strcpy(e->fstype, "ramfs");
            e->used_bytes = ramfs_used_bytes(m->fs_data);
            e->total_bytes = pmm_total_usable_pages() * PAGE_SIZE;
        } else if (m->ops == initrd_ops()) {
            strcpy(e->fstype, "ustar");
            uint64_t sz = initrd_used_bytes(m->fs_data);
            e->used_bytes = sz;
            e->total_bytes = sz;
        } else if (m->ops == fat32_ops()) {
            strcpy(e->fstype, "fat32");
            uint64_t tot = fat32_total_bytes(m->fs_data);
            uint64_t fre = fat32_free_bytes(m->fs_data);
            e->total_bytes = tot;
            e->used_bytes = (tot >= fre) ? (tot - fre) : 0;
        } else {
            strcpy(e->fstype, "vfs");
        }
        n++;
    }
    spin_unlock_irqrestore(&g_vfs_lock, irq);
    return n;
}

#ifndef BRUNOS_FS_VFS_H
#define BRUNOS_FS_VFS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "limine.h"
#include "uapi/fs.h"
#include "uapi/hwinfo.h"

#define VFS_MAX_FDS 32u

struct vfs_mount;

struct vfs_file {
    const struct vfs_fs_ops *ops;
    void *fs_data;
    void *node;
    uint32_t open_flags;
    uint32_t type;
    uint64_t offset;
    bool readonly;
    bool is_static;
};

struct vfs_fs_ops {
    bool readonly;
    bool unlocked_io;
    int64_t (*open)(void *fs_data, const char *rel_path, uint32_t flags,
                    bool must_be_dir, struct vfs_file *out_file);
    int64_t (*read)(struct vfs_file *file, void *buf, size_t len);
    int64_t (*write)(struct vfs_file *file, const void *buf, size_t len);
    int64_t (*seek)(struct vfs_file *file, int64_t offset, int whence);
    int64_t (*close)(struct vfs_file *file);
    int64_t (*stat)(void *fs_data, const char *rel_path, bool must_be_dir,
                    struct vfs_stat *out_stat);
    int64_t (*readdir)(struct vfs_file *file, struct vfs_dirent *out_entry);
    int64_t (*mkdir)(void *fs_data, const char *rel_path);
    int64_t (*unlink)(void *fs_data, const char *rel_path, bool must_be_dir);
    int64_t (*rename)(void *fs_data, const char *old_rel, bool old_must_be_dir,
                      const char *new_rel, bool new_must_be_dir);
};

void vfs_init(const struct limine_module_response *mods, bool disable_disk);
bool vfs_try_mount_disk(void);
bool vfs_disk_mounted(void);
int  vfs_skipped_drive_count(void);
const char *vfs_disk_status(void);
void vfs_init_stdio(struct vfs_file **fds);
struct vfs_file *vfs_alloc_file(const struct vfs_fs_ops *ops, void *fs_data,
                                void *node, uint32_t open_flags, uint32_t type);
void vfs_free_unlinked_file(struct vfs_file *f);
struct vfs_file *vfs_get_file(struct vfs_file **fds, int fd);

int64_t vfs_open(struct vfs_file **fds, const char *path, uint32_t flags);
int64_t vfs_read(struct vfs_file **fds, int fd, void *buf, size_t len);
int64_t vfs_write(struct vfs_file **fds, int fd, const void *buf, size_t len);
int64_t vfs_seek(struct vfs_file **fds, int fd, int64_t offset, int whence);
int64_t vfs_close(struct vfs_file **fds, int fd);
int64_t vfs_stat(const char *path, struct vfs_stat *out_stat);
int64_t vfs_readdir(struct vfs_file **fds, int fd, struct vfs_dirent *out_entry);
int64_t vfs_mkdir(const char *path);
int64_t vfs_unlink(const char *path);
int64_t vfs_rename(const char *old_path, const char *new_path);
void vfs_close_all(struct vfs_file **fds);

/* Kernel-internal helpers for loading ELFs and inspecting files directly. */
int64_t vfs_kernel_open(const char *path, uint32_t flags, struct vfs_file **out_file);
int64_t vfs_kernel_read(struct vfs_file *file, void *buf, size_t len);
int64_t vfs_kernel_size(struct vfs_file *file, uint64_t *out_size);
void vfs_kernel_close(struct vfs_file *file);

uint64_t vfs_open_file_count(void);
uint32_t vfs_get_mount_stats(struct brunos_fs_entry *out, uint32_t max_entries);

#endif

#ifndef BRUNOS_USER_FS_H
#define BRUNOS_USER_FS_H

#include <stdint.h>

#define VFS_O_RDONLY  0u
#define VFS_O_WRONLY  1u
#define VFS_O_RDWR    2u
#define VFS_O_ACCMODE 3u
#define VFS_O_CREAT   4u
#define VFS_O_TRUNC   8u
#define VFS_O_APPEND   16u
#define VFS_O_NONBLOCK 32u

#define O_RDONLY   VFS_O_RDONLY
#define O_WRONLY   VFS_O_WRONLY
#define O_RDWR     VFS_O_RDWR
#define O_CREAT    VFS_O_CREAT
#define O_TRUNC    VFS_O_TRUNC
#define O_APPEND   VFS_O_APPEND
#define O_NONBLOCK VFS_O_NONBLOCK

#define VFS_SEEK_SET 0
#define VFS_SEEK_CUR 1
#define VFS_SEEK_END 2

#define SEEK_SET VFS_SEEK_SET
#define SEEK_CUR VFS_SEEK_CUR
#define SEEK_END VFS_SEEK_END

#define VFS_TYPE_FILE 1u
#define VFS_TYPE_DIR  2u

#define VFS_STAT_READONLY 1u

#define VFS_NAME_MAX 64u
#define VFS_PATH_MAX 256u

struct vfs_stat {
    uint32_t type;
    uint32_t flags;
    uint64_t size;
};

struct vfs_dirent {
    uint32_t type;
    uint32_t reserved;
    uint64_t size;
    char name[VFS_NAME_MAX];
};

#endif

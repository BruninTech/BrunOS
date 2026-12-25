#ifndef BRUNOS_FS_RAMFS_H
#define BRUNOS_FS_RAMFS_H

#include "fs/vfs.h"

void *ramfs_create(void);
const struct vfs_fs_ops *ramfs_ops(void);

#endif

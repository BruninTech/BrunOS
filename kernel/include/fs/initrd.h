#ifndef BRUNOS_FS_INITRD_H
#define BRUNOS_FS_INITRD_H

#include <stddef.h>
#include "fs/vfs.h"

void *initrd_create(const void *tar_data, size_t tar_size,
                    const void *wad_data, size_t wad_size);
const struct vfs_fs_ops *initrd_ops(void);
uint64_t initrd_used_bytes(void *fs_data);

#endif

#ifndef BRUNOS_FS_FAT32_H
#define BRUNOS_FS_FAT32_H

#include <stdint.h>
#include "fs/vfs.h"

void *fat32_mount(void);
const struct vfs_fs_ops *fat32_ops(void);
uint64_t fat32_total_bytes(void *fs_data);
uint64_t fat32_free_bytes(void *fs_data);

#endif

#ifndef BRUNOS_FS_PIPE_H
#define BRUNOS_FS_PIPE_H

#include <stdbool.h>
#include <stdint.h>
#include "fs/vfs.h"

int64_t pipe_create_pair(struct vfs_file **fds, int out_fds[2], uint32_t flags);
struct vfs_file *pipe_dup_file(struct vfs_file *src);
bool pipe_is_pipe(const struct vfs_file *f);
void pipe_set_fg_pid(struct vfs_file *f, uint64_t pid);
uint64_t pipe_get_fg_pid(struct vfs_file *f);
uint64_t pipe_swap_fg_pid(struct vfs_file *f, uint64_t pid);
void pipe_restore_fg_pid(struct vfs_file *f, uint64_t expected_pid, uint64_t prev_pid);

#endif

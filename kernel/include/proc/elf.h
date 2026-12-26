#ifndef BRUNOS_PROC_ELF_H
#define BRUNOS_PROC_ELF_H

#include <stddef.h>
#include <stdint.h>

#include "fs/vfs.h"

uint64_t process_spawn_elf(const char *name, const void *elf_data, size_t elf_size);
uint64_t process_spawn_elf_argv(const char *name, const void *elf_data, size_t elf_size,
                                int argc, const char *const *argv);
uint64_t process_spawn_elf_argv_stdio(const char *name, const void *elf_data, size_t elf_size,
                                      int argc, const char *const *argv,
                                      struct vfs_file *const stdio[3]);
int64_t process_spawn_path(const char *path, int argc, const char *const *argv);
int64_t process_spawn_path_stdio(const char *path, int argc, const char *const *argv,
                                 struct vfs_file *const stdio[3]);

#endif

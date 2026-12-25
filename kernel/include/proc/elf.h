#ifndef BRUNOS_PROC_ELF_H
#define BRUNOS_PROC_ELF_H

#include <stddef.h>
#include <stdint.h>

uint64_t process_spawn_elf(const char *name, const void *elf_data, size_t elf_size);
uint64_t process_spawn_elf_argv(const char *name, const void *elf_data, size_t elf_size,
                                int argc, const char *const *argv);
int64_t process_spawn_path(const char *path, int argc, const char *const *argv);

#endif

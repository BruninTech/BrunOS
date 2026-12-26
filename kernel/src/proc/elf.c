#include "proc/elf.h"

#include <stdbool.h>
#include "fs/vfs.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "mm/pmm.h"
#include "mm/vmm.h"
#include "proc/sched.h"
#include "uapi/syscall.h"

#define ELF_MAGIC       0x464C457Fu /* "\x7FELF" little-endian */
#define ELFCLASS64      2u
#define ELFDATA2LSB     1u
#define ET_EXEC         2u
#define EM_X86_64       62u
#define PT_LOAD         1u

#define PF_X 0x1u
#define PF_W 0x2u
#define PF_R 0x4u

#define USER_STACK_PAGES 64u /* 256 KiB user stack */
#define USER_STACK_TOP   0x00007FFFFFF00000ULL
#define MAX_ELF_BYTES    (16u * 1024u * 1024u)
#define MAX_ELF_ARGC     32

struct elf64_ehdr {
    uint8_t  e_ident[16];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint64_t e_entry;
    uint64_t e_phoff;
    uint64_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
} __attribute__((packed));

struct elf64_phdr {
    uint32_t p_type;
    uint32_t p_flags;
    uint64_t p_offset;
    uint64_t p_vaddr;
    uint64_t p_paddr;
    uint64_t p_filesz;
    uint64_t p_memsz;
    uint64_t p_align;
} __attribute__((packed));

static inline uint64_t align_down_page(uint64_t v) {
    return v & ~(PAGE_SIZE - 1ULL);
}

static inline uint64_t align_up_page(uint64_t v) {
    return (v + PAGE_SIZE - 1ULL) & ~(PAGE_SIZE - 1ULL);
}

static bool write_to_user_space(struct vmm_space *space, uint64_t va,
                                const void *src, size_t len) {
    uint64_t hhdm = pmm_hhdm_offset();
    const uint8_t *in = (const uint8_t *)src;
    size_t done = 0;

    while (done < len) {
        uint64_t cur_va = va + done;
        uint64_t phys = vmm_virt_to_phys(space, cur_va);
        if (phys == 0) {
            return false;
        }
        size_t page_rem = (size_t)(PAGE_SIZE - (cur_va & (PAGE_SIZE - 1ULL)));
        size_t chunk = (len - done < page_rem) ? (len - done) : page_rem;
        memcpy((uint8_t *)(hhdm + phys), in + done, chunk);
        done += chunk;
    }
    return true;
}

static bool setup_user_argv(struct vmm_space *space, uint64_t stack_base,
                            int argc, const char *const *argv,
                            uint64_t *out_rsp, uint64_t *out_argc,
                            uint64_t *out_argv) {
    if (argc < 0 || argc > MAX_ELF_ARGC) {
        return false;
    }

    uint64_t arg_ptrs[MAX_ELF_ARGC + 1];
    uint64_t sp = USER_STACK_TOP;

    for (int i = argc - 1; i >= 0; i--) {
        const char *s = (argv && argv[i]) ? argv[i] : "";
        size_t slen = strlen(s) + 1;
        if (slen > sp - stack_base) {
            return false;
        }
        sp -= slen;
        if (!write_to_user_space(space, sp, s, slen)) {
            return false;
        }
        arg_ptrs[i] = sp;
    }
    arg_ptrs[argc] = 0;

    /* Align down for pointer array and ensure final user RSP is 16-byte aligned. */
    sp &= ~0x7ULL;
    size_t ptr_bytes = (size_t)(argc + 1) * sizeof(uint64_t);
    if (ptr_bytes > sp - stack_base) {
        return false;
    }
    uint64_t argv_va = (sp - ptr_bytes) & ~0xFULL;
    if (argv_va < stack_base) {
        return false;
    }
    if (!write_to_user_space(space, argv_va, arg_ptrs, ptr_bytes)) {
        return false;
    }

    *out_rsp = argv_va;
    *out_argc = (uint64_t)argc;
    *out_argv = argv_va;
    return true;
}

uint64_t process_spawn_elf_argv_stdio(const char *name, const void *elf_data, size_t elf_size,
                                      int argc, const char *const *argv,
                                      struct vfs_file *const stdio[3]) {
    if (elf_data == NULL || elf_size < sizeof(struct elf64_ehdr)) {
        kprintf("[ELF] '%s': invalid buffer or truncated header\n", name);
        return UINT64_MAX;
    }

    const uint8_t *bytes = (const uint8_t *)elf_data;
    const struct elf64_ehdr *eh = (const struct elf64_ehdr *)bytes;

    uint32_t magic = 0;
    memcpy(&magic, eh->e_ident, sizeof(magic));
    if (magic != ELF_MAGIC ||
        eh->e_ident[4] != ELFCLASS64 ||
        eh->e_ident[5] != ELFDATA2LSB ||
        eh->e_type != ET_EXEC ||
        eh->e_machine != EM_X86_64) {
        kprintf("[ELF] '%s': unsupported ELF header\n", name);
        return UINT64_MAX;
    }

    if (eh->e_entry == 0 || eh->e_entry >= USER_ADDR_LIMIT) {
        kprintf("[ELF] '%s': invalid entry point 0x%016lx\n", name, eh->e_entry);
        return UINT64_MAX;
    }

    if (eh->e_phnum == 0 || eh->e_phentsize < sizeof(struct elf64_phdr)) {
        kprintf("[ELF] '%s': invalid program headers\n", name);
        return UINT64_MAX;
    }

    uint64_t pht_size = (uint64_t)eh->e_phnum * (uint64_t)eh->e_phentsize;
    if (eh->e_phoff > elf_size || pht_size > (uint64_t)elf_size - eh->e_phoff) {
        kprintf("[ELF] '%s': program header table out of bounds\n", name);
        return UINT64_MAX;
    }

    struct vmm_space *space = vmm_create_space();
    if (space == NULL) {
        kprintf("[ELF] '%s': out of memory creating address space\n", name);
        return UINT64_MAX;
    }

    uint64_t hhdm = pmm_hhdm_offset();
    uint64_t max_end = 0;

    for (uint16_t i = 0; i < eh->e_phnum; i++) {
        const struct elf64_phdr *ph = (const struct elf64_phdr *)(
            bytes + eh->e_phoff + (uint64_t)i * eh->e_phentsize);

        if (ph->p_type != PT_LOAD || ph->p_memsz == 0) {
            continue;
        }
        if (ph->p_filesz > ph->p_memsz) {
            kprintf("[ELF] '%s': segment %u filesz > memsz\n", name, (unsigned)i);
            vmm_destroy_space(space);
            return UINT64_MAX;
        }
        if (ph->p_offset > elf_size || ph->p_filesz > (uint64_t)elf_size - ph->p_offset) {
            kprintf("[ELF] '%s': segment %u exceeds file size\n", name, (unsigned)i);
            vmm_destroy_space(space);
            return UINT64_MAX;
        }
        uint64_t seg_end = ph->p_vaddr + ph->p_memsz;
        if (seg_end < ph->p_vaddr || seg_end >= USER_ADDR_LIMIT) {
            kprintf("[ELF] '%s': segment %u outside user address space\n", name, (unsigned)i);
            vmm_destroy_space(space);
            return UINT64_MAX;
        }

        uint64_t flags = VMM_FLAG_PRESENT | VMM_FLAG_USER;
        if (ph->p_flags & PF_W) flags |= VMM_FLAG_WRITABLE;
        if (!(ph->p_flags & PF_X)) flags |= VMM_FLAG_NX;

        uint64_t page_start = align_down_page(ph->p_vaddr);
        uint64_t page_end   = align_up_page(seg_end);

        for (uint64_t va = page_start; va < page_end; va += PAGE_SIZE) {
            uint64_t phys = vmm_virt_to_phys(space, va);
            if (phys == 0) {
                phys = pmm_alloc_page_zeroed();
                if (phys == 0 || !vmm_map_page(space, va, phys, flags)) {
                    if (phys != 0) pmm_free_page(phys);
                    vmm_destroy_space(space);
                    return UINT64_MAX;
                }
            } else if (ph->p_flags & PF_W) {
                vmm_map_page(space, va, phys, flags);
            }

            uint64_t file_start = ph->p_vaddr;
            uint64_t file_end   = ph->p_vaddr + ph->p_filesz;
            uint64_t copy_s = (va > file_start) ? va : file_start;
            uint64_t copy_e = (va + PAGE_SIZE < file_end) ? (va + PAGE_SIZE) : file_end;
            if (copy_e > copy_s) {
                uint64_t dst_off = copy_s - va;
                uint64_t src_off = ph->p_offset + (copy_s - file_start);
                memcpy((uint8_t *)(hhdm + phys) + dst_off,
                       bytes + src_off,
                       (size_t)(copy_e - copy_s));
            }
        }

        if (seg_end > max_end) {
            max_end = seg_end;
        }
    }

    /* Map 64 KiB user stack below USER_STACK_TOP (unmapped guard page below stack_base). */
    uint64_t stack_base = USER_STACK_TOP - (uint64_t)USER_STACK_PAGES * PAGE_SIZE;
    uint64_t stack_flags = VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE | VMM_FLAG_USER | VMM_FLAG_NX;
    for (uint64_t p = 0; p < USER_STACK_PAGES; p++) {
        uint64_t phys = pmm_alloc_page_zeroed();
        if (phys == 0 || !vmm_map_page(space, stack_base + p * PAGE_SIZE, phys, stack_flags)) {
            if (phys != 0) pmm_free_page(phys);
            vmm_destroy_space(space);
            return UINT64_MAX;
        }
    }

    const char *default_argv[1] = { name ? name : "proc" };
    int eff_argc = (argc > 0 && argv != NULL) ? argc : 1;
    const char *const *eff_argv = (argc > 0 && argv != NULL) ? argv : default_argv;

    uint64_t user_rsp = USER_STACK_TOP;
    uint64_t user_argc = 0;
    uint64_t user_argv = 0;
    if (!setup_user_argv(space, stack_base, eff_argc, eff_argv,
                         &user_rsp, &user_argc, &user_argv)) {
        vmm_destroy_space(space);
        return UINT64_MAX;
    }

    uint64_t brk_base = align_up_page(max_end);
    if (brk_base < 0x0000000010000000ULL) {
        brk_base = 0x0000000010000000ULL;
    }

    uint64_t tid = thread_create_user(name, space, eh->e_entry, user_rsp, brk_base,
                                      user_argc, user_argv, stdio);
    if (tid == UINT64_MAX) {
        vmm_destroy_space(space);
        return UINT64_MAX;
    }

    return tid;
}

uint64_t process_spawn_elf_argv(const char *name, const void *elf_data, size_t elf_size,
                                int argc, const char *const *argv) {
    return process_spawn_elf_argv_stdio(name, elf_data, elf_size, argc, argv, NULL);
}

uint64_t process_spawn_elf(const char *name, const void *elf_data, size_t elf_size) {
    return process_spawn_elf_argv(name, elf_data, elf_size, 0, NULL);
}

static const char *path_basename(const char *path) {
    const char *base = path;
    for (const char *p = path; *p != '\0'; p++) {
        if (*p == '/' && p[1] != '\0') {
            base = p + 1;
        }
    }
    return base;
}

int64_t process_spawn_path_stdio(const char *path, int argc, const char *const *argv,
                                 struct vfs_file *const stdio[3]) {
    if (path == NULL) {
        return -BRUNOS_EINVAL;
    }

    struct vfs_file *f = NULL;
    int64_t err = vfs_kernel_open(path, VFS_O_RDONLY, &f);
    if (err < 0) {
        return err;
    }
    if (f->type == VFS_TYPE_DIR) {
        vfs_kernel_close(f);
        return -BRUNOS_EISDIR;
    }

    uint64_t size = 0;
    err = vfs_kernel_size(f, &size);
    if (err < 0) {
        vfs_kernel_close(f);
        return err;
    }
    if (size < sizeof(struct elf64_ehdr) || size > MAX_ELF_BYTES) {
        vfs_kernel_close(f);
        return -BRUNOS_ENOEXEC;
    }

    uint8_t *buf = (uint8_t *)kmalloc((size_t)size);
    if (buf == NULL) {
        vfs_kernel_close(f);
        return -BRUNOS_ENOMEM;
    }

    size_t total = 0;
    while (total < (size_t)size) {
        int64_t n = vfs_kernel_read(f, buf + total, (size_t)size - total);
        if (n <= 0) {
            kfree(buf);
            vfs_kernel_close(f);
            return -BRUNOS_ENOEXEC;
        }
        total += (size_t)n;
    }
    vfs_kernel_close(f);

    const char *default_argv[1] = { path };
    int eff_argc = (argc > 0 && argv != NULL) ? argc : 1;
    const char *const *eff_argv = (argc > 0 && argv != NULL) ? argv : default_argv;

    uint64_t tid = process_spawn_elf_argv_stdio(path_basename(path), buf, total,
                                                eff_argc, eff_argv, stdio);
    kfree(buf);

    if (tid == UINT64_MAX) {
        return -BRUNOS_ENOEXEC;
    }
    return (int64_t)tid;
}

int64_t process_spawn_path(const char *path, int argc, const char *const *argv) {
    return process_spawn_path_stdio(path, argc, argv, NULL);
}

#include "proc/elf.h"

#include <stdbool.h>
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/pmm.h"
#include "mm/vmm.h"
#include "proc/sched.h"

#define ELF_MAGIC   0x464C457Fu /* "\x7FELF" little-endian */
#define ELFCLASS64  2u
#define ELFDATA2LSB 1u
#define ET_EXEC     2u
#define EM_X86_64   62u
#define PT_LOAD     1u

#define PF_X 0x1u
#define PF_W 0x2u
#define PF_R 0x4u

#define USER_STACK_PAGES 16u /* 64 KiB user stack */
#define USER_STACK_TOP   0x00007FFFFFF00000ULL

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

uint64_t process_spawn_elf(const char *name, const void *elf_data, size_t elf_size) {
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
                /* Adjacent segment shares this page: upgrade to writable if requested. */
                vmm_map_page(space, va, phys, flags);
            }

            /* Copy overlapping file bytes into this physical page via HHDM. */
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

    uint64_t brk_base = align_up_page(max_end);
    if (brk_base < 0x0000000010000000ULL) {
        brk_base = 0x0000000010000000ULL;
    }

    uint64_t tid = thread_create_user(name, space, eh->e_entry, USER_STACK_TOP, brk_base);
    if (tid == UINT64_MAX) {
        vmm_destroy_space(space);
        return UINT64_MAX;
    }

    return tid;
}

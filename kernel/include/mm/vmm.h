#ifndef BRUNOS_MM_VMM_H
#define BRUNOS_MM_VMM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "limine.h"

#define VMM_FLAG_PRESENT  (1ULL << 0)
#define VMM_FLAG_WRITABLE (1ULL << 1)
#define VMM_FLAG_USER     (1ULL << 2)
#define VMM_FLAG_PWT      (1ULL << 3)
#define VMM_FLAG_PCD      (1ULL << 4)
#define VMM_FLAG_NX       (1ULL << 63)

/* Lower-half canonical user virtual address limit (exclusive). */
#define USER_ADDR_LIMIT    0x0000800000000000ULL
/* Kernel heap virtual region (PML4 index 384, shared across all address spaces). */
#define KHEAP_BASE         0xFFFFC00000000000ULL
/* Guarded kernel stacks virtual region (PML4 index 416, shared across all address spaces). */
#define KSTACK_REGION_BASE 0xFFFFD00000000000ULL
/* GUI backbuffer & shared window buffers region (PML4 index 448, shared across all spaces). */
#define KGUI_REGION_BASE   0xFFFFE00000000000ULL
/* Kernel MMIO region for PCI BARs such as xHCI (PML4 index 464, shared across all spaces). */
#define KMMIO_REGION_BASE  0xFFFFE80000000000ULL

struct vmm_space {
    uint64_t pml4_phys;
    size_t   mapped_user_pages;
};

void vmm_init(const struct limine_memmap_response *memmap,
              const struct limine_executable_address_response *exec_addr,
              const struct limine_framebuffer *fb,
              uint64_t hhdm_offset);

struct vmm_space *vmm_kernel_space(void);
struct vmm_space *vmm_active_space(void);
struct vmm_space *vmm_create_space(void);
void vmm_destroy_space(struct vmm_space *space);
void vmm_switch_space(struct vmm_space *space);

bool vmm_map_page(struct vmm_space *space, uint64_t virt, uint64_t phys, uint64_t flags);
bool vmm_unmap_page(struct vmm_space *space, uint64_t virt, uint64_t *out_phys);
void *vmm_map_mmio(uint64_t phys_addr, size_t size);
uint64_t vmm_virt_to_phys(struct vmm_space *space, uint64_t virt);
bool vmm_check_user_page(struct vmm_space *space, uint64_t virt, bool write);
bool vmm_validate_user_range(struct vmm_space *space, const void *ptr, size_t len, bool write);
bool vmm_nx_enabled(void);
bool vmm_pat_wc_enabled(void);
uint64_t vmm_cr3(void);

#endif

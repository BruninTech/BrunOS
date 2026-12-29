#include "mm/vmm.h"

#include <stddef.h>
#include "arch/io.h"
#include "arch/panic.h"
#include "arch/spinlock.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "mm/pmm.h"

#define PTE_ADDR_MASK 0x000FFFFFFFFFF000ULL
#define PTE_PS_FLAG   (1ULL << 7)
#define IA32_EFER_MSR 0xC0000080
#define IA32_PAT_MSR  0x277u
#define EFER_NXE      (1ULL << 11)
#define CR0_WP        (1ULL << 16)
#define PAT_TYPE_WC   0x01ULL

/* Linker-exported section boundaries (4 KiB page-aligned). */
extern char __limine_reqs_start[];
extern char __limine_reqs_end[];
extern char __text_start[];
extern char __text_end[];
extern char __rodata_start[];
extern char __rodata_end[];
extern char __data_start[];
extern char __data_end[];

static spinlock_t g_vmm_lock = SPINLOCK_INIT;
static struct vmm_space g_kernel_space;
static struct vmm_space *g_active_space = NULL;
static uint64_t g_hhdm_offset = 0;
static uint64_t g_nx_mask = 0;
static bool g_pat_wc = false;

static inline uint64_t align_down(uint64_t val, uint64_t align) {
    return val & ~(align - 1ULL);
}

static inline uint64_t align_up(uint64_t val, uint64_t align) {
    return (val + align - 1ULL) & ~(align - 1ULL);
}

static inline uint64_t *phys_to_table(uint64_t phys) {
    return (uint64_t *)(g_hhdm_offset + phys);
}

static inline uint64_t read_cr0(void) {
    uint64_t val;
    __asm__ volatile("mov %%cr0, %0" : "=r"(val));
    return val;
}

static inline void write_cr0(uint64_t val) {
    __asm__ volatile("mov %0, %%cr0" : : "r"(val) : "memory");
}

static inline void write_cr3(uint64_t phys) {
    __asm__ volatile("mov %0, %%cr3" : : "r"(phys) : "memory");
}

static inline void invlpg(uint64_t virt) {
    __asm__ volatile("invlpg (%0)" : : "r"(virt) : "memory");
}

uint64_t vmm_cr3(void) {
    uint64_t val;
    __asm__ volatile("mov %%cr3, %0" : "=r"(val));
    return val;
}

bool vmm_nx_enabled(void) {
    return g_nx_mask != 0;
}

bool vmm_pat_wc_enabled(void) {
    return g_pat_wc;
}

static uint64_t *get_or_alloc_next_table(uint64_t *table, size_t index, bool user) {
    uint64_t entry = table[index];
    if (entry & VMM_FLAG_PRESENT) {
        if (user && !(entry & VMM_FLAG_USER)) {
            table[index] = entry | VMM_FLAG_USER;
        }
        return phys_to_table(entry & PTE_ADDR_MASK);
    }

    uint64_t next_phys = pmm_alloc_page_zeroed();
    if (next_phys == 0) {
        return NULL;
    }

    uint64_t new_flags = VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE;
    if (user) {
        new_flags |= VMM_FLAG_USER;
    }
    table[index] = next_phys | new_flags;
    return phys_to_table(next_phys);
}

bool vmm_map_page(struct vmm_space *space, uint64_t virt, uint64_t phys, uint64_t flags) {
    if (space == NULL || space->pml4_phys == 0) {
        return false;
    }
    if ((virt & (PAGE_SIZE - 1ULL)) != 0 || (phys & (PAGE_SIZE - 1ULL)) != 0) {
        return false;
    }

    uint64_t irq_flags = spin_lock_irqsave(&g_vmm_lock);
    size_t pml4_idx = (size_t)((virt >> 39) & 0x1FFULL);
    size_t pdpt_idx = (size_t)((virt >> 30) & 0x1FFULL);
    size_t pd_idx   = (size_t)((virt >> 21) & 0x1FFULL);
    size_t pt_idx   = (size_t)((virt >> 12) & 0x1FFULL);

    bool user = (flags & VMM_FLAG_USER) != 0;
    bool ok = false;

    uint64_t *pml4 = phys_to_table(space->pml4_phys);
    uint64_t *pdpt = get_or_alloc_next_table(pml4, pml4_idx, user);
    if (pdpt != NULL) {
        uint64_t *pd = get_or_alloc_next_table(pdpt, pdpt_idx, user);
        if (pd != NULL) {
            uint64_t *pt = get_or_alloc_next_table(pd, pd_idx, user);
            if (pt != NULL) {
                uint64_t entry_flags = flags & ~VMM_FLAG_NX;
                if (flags & VMM_FLAG_NX) {
                    entry_flags |= g_nx_mask;
                }
                if (virt < USER_ADDR_LIMIT && !(pt[pt_idx] & VMM_FLAG_PRESENT)) {
                    space->mapped_user_pages++;
                }
                pt[pt_idx] = (phys & PTE_ADDR_MASK) | entry_flags | VMM_FLAG_PRESENT;
                if (space == g_active_space) {
                    invlpg(virt);
                }
                ok = true;
            }
        }
    }

    spin_unlock_irqrestore(&g_vmm_lock, irq_flags);
    return ok;
}

bool vmm_unmap_page(struct vmm_space *space, uint64_t virt, uint64_t *out_phys) {
    if (space == NULL || space->pml4_phys == 0) {
        return false;
    }
    if ((virt & (PAGE_SIZE - 1ULL)) != 0) {
        return false;
    }

    uint64_t irq_flags = spin_lock_irqsave(&g_vmm_lock);
    size_t pml4_idx = (size_t)((virt >> 39) & 0x1FFULL);
    size_t pdpt_idx = (size_t)((virt >> 30) & 0x1FFULL);
    size_t pd_idx   = (size_t)((virt >> 21) & 0x1FFULL);
    size_t pt_idx   = (size_t)((virt >> 12) & 0x1FFULL);

    bool ok = false;
    uint64_t *pml4 = phys_to_table(space->pml4_phys);
    if (pml4[pml4_idx] & VMM_FLAG_PRESENT) {
        uint64_t *pdpt = phys_to_table(pml4[pml4_idx] & PTE_ADDR_MASK);
        if ((pdpt[pdpt_idx] & VMM_FLAG_PRESENT) && !(pdpt[pdpt_idx] & PTE_PS_FLAG)) {
            uint64_t *pd = phys_to_table(pdpt[pdpt_idx] & PTE_ADDR_MASK);
            if ((pd[pd_idx] & VMM_FLAG_PRESENT) && !(pd[pd_idx] & PTE_PS_FLAG)) {
                uint64_t pt_phys = pd[pd_idx] & PTE_ADDR_MASK;
                uint64_t *pt = phys_to_table(pt_phys);
                if (pt[pt_idx] & VMM_FLAG_PRESENT) {
                    if (out_phys != NULL) {
                        *out_phys = pt[pt_idx] & PTE_ADDR_MASK;
                    }
                    if (virt < USER_ADDR_LIMIT && space->mapped_user_pages > 0) {
                        space->mapped_user_pages--;
                    }
                    pt[pt_idx] = 0;

                    if (space == g_active_space) {
                        invlpg(virt);
                    }

                    /* Reclaim the leaf page table if it is now completely empty. */
                    bool empty = true;
                    for (size_t i = 0; i < 512; i++) {
                        if (pt[i] != 0) {
                            empty = false;
                            break;
                        }
                    }
                    if (empty) {
                        pd[pd_idx] = 0;
                        pmm_free_page(pt_phys);
                        if (space == g_active_space) {
                            write_cr3(space->pml4_phys);
                        }
                    }
                    ok = true;
                }
            }
        }
    }

    spin_unlock_irqrestore(&g_vmm_lock, irq_flags);
    return ok;
}

uint64_t vmm_virt_to_phys(struct vmm_space *space, uint64_t virt) {
    if (space == NULL || space->pml4_phys == 0) {
        return 0;
    }

    uint64_t irq_flags = spin_lock_irqsave(&g_vmm_lock);
    size_t pml4_idx = (size_t)((virt >> 39) & 0x1FFULL);
    size_t pdpt_idx = (size_t)((virt >> 30) & 0x1FFULL);
    size_t pd_idx   = (size_t)((virt >> 21) & 0x1FFULL);
    size_t pt_idx   = (size_t)((virt >> 12) & 0x1FFULL);
    uint64_t offset = virt & (PAGE_SIZE - 1ULL);
    uint64_t result = 0;

    uint64_t *pml4 = phys_to_table(space->pml4_phys);
    if (pml4[pml4_idx] & VMM_FLAG_PRESENT) {
        uint64_t *pdpt = phys_to_table(pml4[pml4_idx] & PTE_ADDR_MASK);
        uint64_t pdpte = pdpt[pdpt_idx];
        if (pdpte & VMM_FLAG_PRESENT) {
            if (pdpte & PTE_PS_FLAG) {
                result = (pdpte & 0x000FFFFFC0000000ULL) | (virt & 0x3FFFFFFFULL);
            } else {
                uint64_t *pd = phys_to_table(pdpte & PTE_ADDR_MASK);
                uint64_t pde = pd[pd_idx];
                if (pde & VMM_FLAG_PRESENT) {
                    if (pde & PTE_PS_FLAG) {
                        result = (pde & 0x000FFFFFFFE00000ULL) | (virt & 0x1FFFFFULL);
                    } else {
                        uint64_t *pt = phys_to_table(pde & PTE_ADDR_MASK);
                        uint64_t pte = pt[pt_idx];
                        if (pte & VMM_FLAG_PRESENT) {
                            result = (pte & PTE_ADDR_MASK) | offset;
                        }
                    }
                }
            }
        }
    }

    spin_unlock_irqrestore(&g_vmm_lock, irq_flags);
    return result;
}

bool vmm_check_user_page(struct vmm_space *space, uint64_t virt, bool write) {
    if (space == NULL || space->pml4_phys == 0 || virt >= USER_ADDR_LIMIT) {
        return false;
    }

    uint64_t irq_flags = spin_lock_irqsave(&g_vmm_lock);
    size_t pml4_idx = (size_t)((virt >> 39) & 0x1FFULL);
    size_t pdpt_idx = (size_t)((virt >> 30) & 0x1FFULL);
    size_t pd_idx   = (size_t)((virt >> 21) & 0x1FFULL);
    size_t pt_idx   = (size_t)((virt >> 12) & 0x1FFULL);
    bool ok = false;

    uint64_t req = VMM_FLAG_PRESENT | VMM_FLAG_USER;
    uint64_t *pml4 = phys_to_table(space->pml4_phys);
    if ((pml4[pml4_idx] & req) == req) {
        uint64_t *pdpt = phys_to_table(pml4[pml4_idx] & PTE_ADDR_MASK);
        uint64_t pdpte = pdpt[pdpt_idx];
        if ((pdpte & req) == req && !(pdpte & PTE_PS_FLAG)) {
            uint64_t *pd = phys_to_table(pdpte & PTE_ADDR_MASK);
            uint64_t pde = pd[pd_idx];
            if ((pde & req) == req && !(pde & PTE_PS_FLAG)) {
                uint64_t *pt = phys_to_table(pde & PTE_ADDR_MASK);
                uint64_t pte = pt[pt_idx];
                uint64_t leaf_req = write ? (req | VMM_FLAG_WRITABLE) : req;
                if ((pte & leaf_req) == leaf_req) {
                    ok = true;
                }
            }
        }
    }

    spin_unlock_irqrestore(&g_vmm_lock, irq_flags);
    return ok;
}

bool vmm_validate_user_range(struct vmm_space *space, const void *ptr, size_t len, bool write) {
    if (len == 0) {
        return true;
    }
    if (space == NULL || ptr == NULL) {
        return false;
    }
    uint64_t start = (uint64_t)(uintptr_t)ptr;
    uint64_t end = start + (uint64_t)len;
    if (end < start || start >= USER_ADDR_LIMIT || end > USER_ADDR_LIMIT) {
        return false;
    }

    uint64_t page = align_down(start, PAGE_SIZE);
    uint64_t last_page = align_down(end - 1ULL, PAGE_SIZE);
    for (;;) {
        if (!vmm_check_user_page(space, page, write)) {
            return false;
        }
        if (page == last_page) {
            break;
        }
        page += PAGE_SIZE;
    }
    return true;
}

#define HUGE_PAGE_2M  (2ULL * 1024ULL * 1024ULL)

static bool map_2m_page_locked(struct vmm_space *space, uint64_t virt, uint64_t phys, uint64_t flags) {
    size_t pml4_idx = (size_t)((virt >> 39) & 0x1FFULL);
    size_t pdpt_idx = (size_t)((virt >> 30) & 0x1FFULL);
    size_t pd_idx   = (size_t)((virt >> 21) & 0x1FFULL);
    uint64_t *pml4 = phys_to_table(space->pml4_phys);
    uint64_t *pdpt = get_or_alloc_next_table(pml4, pml4_idx, false);
    if (pdpt == NULL) return false;
    uint64_t *pd = get_or_alloc_next_table(pdpt, pdpt_idx, false);
    if (pd == NULL) return false;
    /* Defensive guard: never overwrite an existing 4 KiB page-table pointer with a 2 MiB leaf. */
    if ((pd[pd_idx] & VMM_FLAG_PRESENT) && !(pd[pd_idx] & PTE_PS_FLAG)) {
        return false;
    }
    uint64_t entry_flags = flags & ~VMM_FLAG_NX;
    if (flags & VMM_FLAG_NX) entry_flags |= g_nx_mask;
    pd[pd_idx] = (phys & 0x000FFFFFFFE00000ULL) | entry_flags | PTE_PS_FLAG | VMM_FLAG_PRESENT;
    return true;
}

static void map_range_hhdm(struct vmm_space *space, uint64_t p_start, uint64_t p_end,
                           uint64_t fb_pstart, uint64_t fb_pend, uint64_t flags,
                           bool allow_huge) {
    uint64_t p = align_down(p_start, PAGE_SIZE);
    uint64_t end = align_up(p_end, PAGE_SIZE);
    while (p < end) {
        bool overlaps_fb = (fb_pend > fb_pstart) &&
                           (p + HUGE_PAGE_2M > fb_pstart) && (p < fb_pend);
        if (allow_huge && !overlaps_fb &&
            ((p & (HUGE_PAGE_2M - 1ULL)) == 0) &&
            ((p + HUGE_PAGE_2M) <= end) && ((p + HUGE_PAGE_2M) > p)) {
            uint64_t irq = spin_lock_irqsave(&g_vmm_lock);
            bool mapped_2m = map_2m_page_locked(space, g_hhdm_offset + p, p, flags);
            spin_unlock_irqrestore(&g_vmm_lock, irq);
            if (mapped_2m) {
                p += HUGE_PAGE_2M;
                continue;
            }
            /* Fall back to 4 KiB pages for this 2 MiB span. */
            uint64_t span_end = p + HUGE_PAGE_2M;
            while (p < span_end && p < end) {
                if (!vmm_map_page(space, g_hhdm_offset + p, p, flags)) {
                    kernel_panic("VMM failed to map HHDM fallback page during initialization");
                }
                p += PAGE_SIZE;
            }
        } else {
            if (!vmm_map_page(space, g_hhdm_offset + p, p, flags)) {
                kernel_panic("VMM failed to map HHDM page during initialization");
            }
            p += PAGE_SIZE;
        }
    }
}

static void map_range(struct vmm_space *space, uint64_t virt_start, uint64_t virt_end,
                      uint64_t phys_start, uint64_t flags) {
    uint64_t v = align_down(virt_start, PAGE_SIZE);
    uint64_t end = align_up(virt_end, PAGE_SIZE);
    uint64_t p = align_down(phys_start, PAGE_SIZE);
    while (v < end) {
        if (!vmm_map_page(space, v, p, flags)) {
            kernel_panic("VMM failed to map page during initialization");
        }
        v += PAGE_SIZE;
        p += PAGE_SIZE;
    }
}

static bool should_map_hhdm_type(uint64_t type) {
    switch (type) {
    case LIMINE_MEMMAP_USABLE:
    case LIMINE_MEMMAP_BOOTLOADER_RECLAIMABLE:
    case LIMINE_MEMMAP_EXECUTABLE_AND_MODULES:
    case LIMINE_MEMMAP_ACPI_RECLAIMABLE:
    case LIMINE_MEMMAP_ACPI_NVS:
    case LIMINE_MEMMAP_RESERVED_MAPPED:
    case LIMINE_MEMMAP_FRAMEBUFFER:
        return true;
    default:
        return false;
    }
}

void vmm_init(const struct limine_memmap_response *memmap,
              const struct limine_executable_address_response *exec_addr,
              const struct limine_framebuffer *fb,
              uint64_t hhdm_offset) {
    if (memmap == NULL || exec_addr == NULL || fb == NULL) {
        kernel_panic("VMM init failed: missing Limine boot response");
    }

    g_hhdm_offset = hhdm_offset;

    /* Ensure Ring 0 write-protect (CR0.WP) is enabled so RO pages fault in kernel mode. */
    uint64_t cr0 = read_cr0();
    if (!(cr0 & CR0_WP)) {
        write_cr0(cr0 | CR0_WP);
    }

    /* Respect hardware NX capability enabled by Limine. */
    uint64_t efer = rdmsr(IA32_EFER_MSR);
    g_nx_mask = (efer & EFER_NXE) ? VMM_FLAG_NX : 0;

    /* Program PAT entries 1 and 5 to Write-Combining (0x01) for framebuffer writes.
     * Entry 0 stays WB (0x06); entries 2/3 stay UC-/UC. */
    g_pat_wc = false;
    if (cpuid_has_pat()) {
        uint64_t pat = rdmsr(IA32_PAT_MSR);
        pat = (pat & ~(0xFFULL << 8)) | (PAT_TYPE_WC << 8);
        pat = (pat & ~(0xFFULL << 40)) | (PAT_TYPE_WC << 40);
        wrmsr(IA32_PAT_MSR, pat);
        g_pat_wc = true;
    }

    g_kernel_space.pml4_phys = pmm_alloc_page_zeroed();
    if (g_kernel_space.pml4_phys == 0) {
        kernel_panic("VMM init failed: out of memory for kernel PML4");
    }

    /* 1. Map HHDM regions (RW, NX). Keep bootloader-reclaimable memory mapped. */
    uint64_t rw_nx = VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE | VMM_FLAG_NX;
    uint64_t fb_flags = rw_nx | (g_pat_wc ? VMM_FLAG_PWT : 0);
    uint64_t ro_nx = VMM_FLAG_PRESENT | VMM_FLAG_NX;
    uint64_t rx    = VMM_FLAG_PRESENT;

    uint64_t fb_virt = (uint64_t)(uintptr_t)fb->address;
    uint64_t fb_pstart = 0;
    uint64_t fb_pend = 0;
    if (fb_virt >= g_hhdm_offset) {
        uint64_t fb_phys = fb_virt - g_hhdm_offset;
        uint64_t fb_size = fb->height * fb->pitch;
        fb_pstart = align_down(fb_phys, PAGE_SIZE);
        fb_pend   = align_up(fb_phys + fb_size, PAGE_SIZE);
    }

    for (uint64_t i = 0; i < memmap->entry_count; i++) {
        const struct limine_memmap_entry *e = memmap->entries[i];
        if (!should_map_hhdm_type(e->type) || e->length == 0) {
            continue;
        }
        uint64_t end_raw = e->base + e->length;
        if (end_raw < e->base) end_raw = UINT64_MAX - PAGE_SIZE + 1ULL;
        uint64_t p_start = align_down(e->base, PAGE_SIZE);
        uint64_t p_end   = align_up(end_raw, PAGE_SIZE);
        bool is_fb = (e->type == LIMINE_MEMMAP_FRAMEBUFFER);
        uint64_t mflags = is_fb ? fb_flags : rw_nx;
        map_range_hhdm(&g_kernel_space, p_start, p_end, fb_pstart, fb_pend, mflags, !is_fb);
    }

    /* Ensure full framebuffer range is explicitly mapped as Write-Combining (PAT=1). */
    if (fb_pend > fb_pstart) {
        map_range(&g_kernel_space,
                  align_down(fb_virt, PAGE_SIZE),
                  align_up(fb_virt + (fb->height * fb->pitch), PAGE_SIZE),
                  fb_pstart,
                  fb_flags);
    }

    /* 2. Map kernel ELF sections with strict W^X permissions. */
    uint64_t k_vbase = exec_addr->virtual_base;
    uint64_t k_pbase = exec_addr->physical_base;

    uint64_t reqs_s   = (uint64_t)(uintptr_t)__limine_reqs_start;
    uint64_t reqs_e   = (uint64_t)(uintptr_t)__limine_reqs_end;
    uint64_t text_s   = (uint64_t)(uintptr_t)__text_start;
    uint64_t text_e   = (uint64_t)(uintptr_t)__text_end;
    uint64_t rodata_s = (uint64_t)(uintptr_t)__rodata_start;
    uint64_t rodata_e = (uint64_t)(uintptr_t)__rodata_end;
    uint64_t data_s   = (uint64_t)(uintptr_t)__data_start;
    uint64_t data_e   = (uint64_t)(uintptr_t)__data_end;

    map_range(&g_kernel_space, reqs_s,   reqs_e,   (reqs_s - k_vbase)   + k_pbase, rw_nx);
    map_range(&g_kernel_space, text_s,   text_e,   (text_s - k_vbase)   + k_pbase, rx);
    map_range(&g_kernel_space, rodata_s, rodata_e, (rodata_s - k_vbase) + k_pbase, ro_nx);
    map_range(&g_kernel_space, data_s,   data_e,   (data_s - k_vbase)   + k_pbase, rw_nx);

    /* 3. Pre-allocate kernel heap, stack, GUI, and MMIO PDPTs so all address spaces share them. */
    size_t heap_pml4_idx  = (size_t)((KHEAP_BASE >> 39) & 0x1FFULL);
    size_t stack_pml4_idx = (size_t)((KSTACK_REGION_BASE >> 39) & 0x1FFULL);
    size_t gui_pml4_idx   = (size_t)((KGUI_REGION_BASE >> 39) & 0x1FFULL);
    size_t mmio_pml4_idx  = (size_t)((KMMIO_REGION_BASE >> 39) & 0x1FFULL);
    uint64_t *k_pml4 = phys_to_table(g_kernel_space.pml4_phys);
    if (get_or_alloc_next_table(k_pml4, heap_pml4_idx, false) == NULL) {
        kernel_panic("VMM init failed: cannot allocate kernel heap PDPT");
    }
    if (get_or_alloc_next_table(k_pml4, stack_pml4_idx, false) == NULL) {
        kernel_panic("VMM init failed: cannot allocate kernel stack PDPT");
    }
    if (get_or_alloc_next_table(k_pml4, gui_pml4_idx, false) == NULL) {
        kernel_panic("VMM init failed: cannot allocate kernel GUI PDPT");
    }
    if (get_or_alloc_next_table(k_pml4, mmio_pml4_idx, false) == NULL) {
        kernel_panic("VMM init failed: cannot allocate kernel MMIO PDPT");
    }

    /* 4. Switch CPU to BrunOS's own page tables. */
    vmm_switch_space(&g_kernel_space);
}

static uint64_t g_mmio_next_va = KMMIO_REGION_BASE;

void *vmm_map_mmio(uint64_t phys_addr, size_t size) {
    if (size == 0) {
        return NULL;
    }
    uint64_t p_start = align_down(phys_addr, PAGE_SIZE);
    uint64_t p_end   = align_up(phys_addr + (uint64_t)size, PAGE_SIZE);
    if (p_end <= p_start) {
        return NULL;
    }
    uint64_t span = p_end - p_start;
    uint64_t off  = phys_addr - p_start;

    uint64_t irq = spin_lock_irqsave(&g_vmm_lock);
    uint64_t v_base = g_mmio_next_va;
    if (v_base + span < v_base || v_base + span >= KMMIO_REGION_BASE + (512ULL * 1024ULL * 1024ULL * 1024ULL)) {
        spin_unlock_irqrestore(&g_vmm_lock, irq);
        return NULL;
    }
    g_mmio_next_va += span;
    spin_unlock_irqrestore(&g_vmm_lock, irq);

    /* Uncacheable (UC) RW NX mapping for hardware MMIO registers. */
    uint64_t flags = VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE | VMM_FLAG_PCD | VMM_FLAG_PWT | VMM_FLAG_NX;
    for (uint64_t p = 0; p < span; p += PAGE_SIZE) {
        if (!vmm_map_page(&g_kernel_space, v_base + p, p_start + p, flags)) {
            return NULL;
        }
    }
    return (void *)(uintptr_t)(v_base + off);
}

struct vmm_space *vmm_kernel_space(void) {
    return &g_kernel_space;
}

struct vmm_space *vmm_active_space(void) {
    return g_active_space;
}

void vmm_switch_space(struct vmm_space *space) {
    if (space == NULL || space->pml4_phys == 0) {
        kernel_panic("VMM switch failed: invalid address space");
    }
    uint64_t irq_flags = spin_lock_irqsave(&g_vmm_lock);
    g_active_space = space;
    write_cr3(space->pml4_phys);
    spin_unlock_irqrestore(&g_vmm_lock, irq_flags);
}

struct vmm_space *vmm_create_space(void) {
    struct vmm_space *space = (struct vmm_space *)kmalloc(sizeof(struct vmm_space));
    if (space == NULL) {
        return NULL;
    }

    uint64_t irq_flags = spin_lock_irqsave(&g_vmm_lock);
    uint64_t pml4_phys = pmm_alloc_page_zeroed();
    if (pml4_phys != 0) {
        uint64_t *src = phys_to_table(g_kernel_space.pml4_phys);
        uint64_t *dst = phys_to_table(pml4_phys);
        /* Lower half (0..255) is private to the process; upper half (256..511) is kernel. */
        for (size_t i = 256; i < 512; i++) {
            dst[i] = src[i];
        }
    }
    spin_unlock_irqrestore(&g_vmm_lock, irq_flags);

    if (pml4_phys == 0) {
        kfree(space);
        return NULL;
    }

    space->pml4_phys = pml4_phys;
    space->mapped_user_pages = 0;
    return space;
}

static void free_user_table(uint64_t table_phys, int level) {
    uint64_t *table = phys_to_table(table_phys);
    for (size_t i = 0; i < 512; i++) {
        uint64_t entry = table[i];
        if (!(entry & VMM_FLAG_PRESENT)) {
            continue;
        }
        uint64_t child_phys = entry & PTE_ADDR_MASK;
        if (level == 1) {
            pmm_free_page(child_phys);
        } else if (!(entry & PTE_PS_FLAG)) {
            free_user_table(child_phys, level - 1);
        }
    }
    pmm_free_page(table_phys);
}

void vmm_destroy_space(struct vmm_space *space) {
    if (space == NULL || space == &g_kernel_space) {
        return;
    }

    uint64_t irq_flags = spin_lock_irqsave(&g_vmm_lock);
    if (space == g_active_space) {
        g_active_space = &g_kernel_space;
        write_cr3(g_kernel_space.pml4_phys);
    }

    uint64_t *pml4 = phys_to_table(space->pml4_phys);
    for (size_t i = 0; i < 256; i++) {
        uint64_t entry = pml4[i];
        if (entry & VMM_FLAG_PRESENT) {
            free_user_table(entry & PTE_ADDR_MASK, 3);
            pml4[i] = 0;
        }
    }

    pmm_free_page(space->pml4_phys);
    space->pml4_phys = 0;
    spin_unlock_irqrestore(&g_vmm_lock, irq_flags);

    kfree(space);
}

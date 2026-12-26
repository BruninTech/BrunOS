#ifndef BRUNOS_MM_PMM_H
#define BRUNOS_MM_PMM_H

#include <stddef.h>
#include <stdint.h>
#include "limine.h"

#define PAGE_SIZE 4096ULL

void pmm_init(const struct limine_memmap_response *memmap, uint64_t hhdm_offset);

uint64_t pmm_alloc_page(void);
uint64_t pmm_alloc_page_zeroed(void);
uint64_t pmm_alloc_page_low32(void);
uint64_t pmm_alloc_page_low32_zeroed(void);
uint64_t pmm_alloc_pages(size_t count);

void pmm_free_page(uint64_t phys);
void pmm_free_pages(uint64_t phys, size_t count);

uint64_t pmm_total_usable_pages(void);
uint64_t pmm_above_4g_pages(void);
uint64_t pmm_highest_phys(void);
uint64_t pmm_memmap_entries(void);
uint64_t pmm_free_page_count(void);
uint64_t pmm_used_page_count(void);
uint64_t pmm_hhdm_offset(void);
uint64_t pmm_bitmap_bytes(void);

#endif

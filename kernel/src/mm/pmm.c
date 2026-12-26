#include "mm/pmm.h"

#include <stdbool.h>
#include "arch/panic.h"
#include "arch/spinlock.h"
#include "lib/string.h"

static spinlock_t g_pmm_lock = SPINLOCK_INIT;
static uint8_t *g_bitmap = NULL;
static uint64_t g_bitmap_bytes = 0;
static uint64_t g_total_pages = 0;
static uint64_t g_usable_pages = 0;
static uint64_t g_above_4g_pages = 0;
static uint64_t g_highest_phys = 0;
static uint64_t g_memmap_entries = 0;
static uint64_t g_free_pages = 0;
static uint64_t g_next_hint = 1;
static uint64_t g_hhdm_offset = 0;

static inline uint64_t align_up(uint64_t val, uint64_t align) {
    return (val + align - 1ULL) & ~(align - 1ULL);
}

static inline uint64_t align_down(uint64_t val, uint64_t align) {
    return val & ~(align - 1ULL);
}

static inline void bitmap_set(uint64_t page) {
    g_bitmap[page >> 3] |= (uint8_t)(1u << (page & 7u));
}

static inline void bitmap_clear(uint64_t page) {
    g_bitmap[page >> 3] &= (uint8_t)~(1u << (page & 7u));
}

static inline bool bitmap_test(uint64_t page) {
    return (g_bitmap[page >> 3] & (uint8_t)(1u << (page & 7u))) != 0;
}

void pmm_init(const struct limine_memmap_response *memmap, uint64_t hhdm_offset) {
    if (memmap == NULL) {
        kernel_panic("PMM init failed: NULL memory map response");
    }

    g_hhdm_offset = hhdm_offset;
    g_memmap_entries = memmap->entry_count;

    uint64_t highest_usable = 0;
    for (uint64_t i = 0; i < memmap->entry_count; i++) {
        const struct limine_memmap_entry *e = memmap->entries[i];
        if (e->type == LIMINE_MEMMAP_USABLE && e->length > 0) {
            uint64_t end = e->base + e->length;
            if (end < e->base) {
                end = UINT64_MAX - PAGE_SIZE + 1ULL;
            }
            if (end > highest_usable) {
                highest_usable = end;
            }
        }
    }
    g_highest_phys = highest_usable;

    if (highest_usable <= PAGE_SIZE) {
        kernel_panic("PMM init failed: no usable RAM detected");
    }

    g_total_pages = align_up(highest_usable, PAGE_SIZE) / PAGE_SIZE;
    g_bitmap_bytes = (g_total_pages + 7ULL) / 8ULL;
    uint64_t bitmap_alloc_bytes = align_up(g_bitmap_bytes, PAGE_SIZE);

    uint64_t bitmap_phys = 0;
    for (uint64_t i = 0; i < memmap->entry_count; i++) {
        const struct limine_memmap_entry *e = memmap->entries[i];
        if (e->type != LIMINE_MEMMAP_USABLE) {
            continue;
        }
        uint64_t start = align_up(e->base, PAGE_SIZE);
        uint64_t end = align_down(e->base + e->length, PAGE_SIZE);
        if (start < PAGE_SIZE) {
            start = PAGE_SIZE;
        }
        if (end > start && (end - start) >= bitmap_alloc_bytes) {
            bitmap_phys = start;
            break;
        }
    }

    if (bitmap_phys == 0) {
        kernel_panic("PMM init failed: cannot place bitmap in usable RAM");
    }

    g_bitmap = (uint8_t *)(g_hhdm_offset + bitmap_phys);
    /* Mark every page used by default (bootloader, kernel, MMIO, holes). */
    memset(g_bitmap, 0xFF, (size_t)g_bitmap_bytes);

    g_usable_pages = 0;
    g_above_4g_pages = 0;
    g_free_pages = 0;

    /* Only mark strictly USABLE pages (>= PAGE_SIZE) as free. */
    for (uint64_t i = 0; i < memmap->entry_count; i++) {
        const struct limine_memmap_entry *e = memmap->entries[i];
        if (e->type != LIMINE_MEMMAP_USABLE || e->length == 0) {
            continue;
        }
        uint64_t end_raw = e->base + e->length;
        if (end_raw < e->base) end_raw = UINT64_MAX - PAGE_SIZE + 1ULL;
        uint64_t start = align_up(e->base, PAGE_SIZE);
        uint64_t end = align_down(end_raw, PAGE_SIZE);
        if (start < PAGE_SIZE) {
            start = PAGE_SIZE;
        }
        if (end <= start) {
            continue;
        }
        uint64_t first_page = start / PAGE_SIZE;
        uint64_t last_page = end / PAGE_SIZE;
        if (last_page > g_total_pages) {
            last_page = g_total_pages;
        }
        for (uint64_t p = first_page; p < last_page; p++) {
            if (bitmap_test(p)) {
                bitmap_clear(p);
                g_usable_pages++;
                g_free_pages++;
                if (p >= (0x100000000ULL / PAGE_SIZE)) {
                    g_above_4g_pages++;
                }
            }
        }
    }

    /* Reserve the bitmap's own physical pages. */
    uint64_t bm_first = bitmap_phys / PAGE_SIZE;
    uint64_t bm_count = bitmap_alloc_bytes / PAGE_SIZE;
    for (uint64_t i = 0; i < bm_count; i++) {
        uint64_t p = bm_first + i;
        if (!bitmap_test(p)) {
            bitmap_set(p);
            g_free_pages--;
        }
    }

    g_next_hint = 1;
}

uint64_t pmm_alloc_page(void) {
    uint64_t flags = spin_lock_irqsave(&g_pmm_lock);
    uint64_t result = 0;

    if (g_free_pages > 0) {
        for (uint64_t pass = 0; pass < 2 && result == 0; pass++) {
            uint64_t start = (pass == 0) ? g_next_hint : 1;
            uint64_t end   = (pass == 0) ? g_total_pages : g_next_hint;

            uint64_t p = start;
            while (p < end) {
                if ((p & 7ULL) == 0 && (p + 8ULL) <= end && g_bitmap[p >> 3] == 0xFF) {
                    p += 8ULL;
                    continue;
                }
                if (!bitmap_test(p)) {
                    bitmap_set(p);
                    g_free_pages--;
                    g_next_hint = (p + 1 < g_total_pages) ? (p + 1) : 1;
                    result = p * PAGE_SIZE;
                    break;
                }
                p++;
            }
        }
    }

    spin_unlock_irqrestore(&g_pmm_lock, flags);
    return result;
}

uint64_t pmm_alloc_page_zeroed(void) {
    uint64_t phys = pmm_alloc_page();
    if (phys == 0) {
        return 0;
    }
    memset((void *)(g_hhdm_offset + phys), 0, PAGE_SIZE);
    return phys;
}

uint64_t pmm_alloc_page_low32(void) {
    uint64_t flags = spin_lock_irqsave(&g_pmm_lock);
    uint64_t result = 0;
    uint64_t limit = 0x100000000ULL / PAGE_SIZE;
    if (limit > g_total_pages) limit = g_total_pages;

    if (g_free_pages > 0) {
        uint64_t p = 1;
        while (p < limit) {
            if ((p & 7ULL) == 0 && (p + 8ULL) <= limit && g_bitmap[p >> 3] == 0xFF) {
                p += 8ULL;
                continue;
            }
            if (!bitmap_test(p)) {
                bitmap_set(p);
                g_free_pages--;
                result = p * PAGE_SIZE;
                break;
            }
            p++;
        }
    }

    spin_unlock_irqrestore(&g_pmm_lock, flags);
    return result;
}

uint64_t pmm_alloc_page_low32_zeroed(void) {
    uint64_t phys = pmm_alloc_page_low32();
    if (phys == 0) {
        return 0;
    }
    memset((void *)(g_hhdm_offset + phys), 0, PAGE_SIZE);
    return phys;
}

uint64_t pmm_alloc_pages(size_t count) {
    if (count == 0) {
        return 0;
    }
    if (count == 1) {
        return pmm_alloc_page();
    }

    uint64_t flags = spin_lock_irqsave(&g_pmm_lock);
    uint64_t result = 0;

    if (g_free_pages >= count) {
        uint64_t run = 0;
        uint64_t run_start = 1;
        for (uint64_t p = 1; p < g_total_pages; p++) {
            if (!bitmap_test(p)) {
                if (run == 0) {
                    run_start = p;
                }
                run++;
                if (run == count) {
                    for (uint64_t i = 0; i < count; i++) {
                        bitmap_set(run_start + i);
                    }
                    g_free_pages -= count;
                    g_next_hint = (run_start + count < g_total_pages) ? (run_start + count) : 1;
                    result = run_start * PAGE_SIZE;
                    break;
                }
            } else {
                run = 0;
            }
        }
    }

    spin_unlock_irqrestore(&g_pmm_lock, flags);
    return result;
}

static void pmm_free_page_locked(uint64_t phys) {
    if (phys == 0 || (phys & (PAGE_SIZE - 1ULL)) != 0) {
        kernel_panic("PMM free failed: null or unaligned physical address");
    }
    uint64_t page = phys / PAGE_SIZE;
    if (page >= g_total_pages) {
        kernel_panic("PMM free failed: physical page out of range");
    }
    if (!bitmap_test(page)) {
        kernel_panic("PMM free failed: double free detected");
    }

    bitmap_clear(page);
    g_free_pages++;
    if (page < g_next_hint) {
        g_next_hint = page;
    }
}

void pmm_free_page(uint64_t phys) {
    uint64_t flags = spin_lock_irqsave(&g_pmm_lock);
    pmm_free_page_locked(phys);
    spin_unlock_irqrestore(&g_pmm_lock, flags);
}

void pmm_free_pages(uint64_t phys, size_t count) {
    uint64_t flags = spin_lock_irqsave(&g_pmm_lock);
    for (size_t i = 0; i < count; i++) {
        pmm_free_page_locked(phys + (uint64_t)i * PAGE_SIZE);
    }
    spin_unlock_irqrestore(&g_pmm_lock, flags);
}

uint64_t pmm_total_usable_pages(void) { return g_usable_pages; }
uint64_t pmm_above_4g_pages(void)     { return g_above_4g_pages; }
uint64_t pmm_highest_phys(void)       { return g_highest_phys; }
uint64_t pmm_memmap_entries(void)     { return g_memmap_entries; }
uint64_t pmm_free_page_count(void) {
    uint64_t flags = spin_lock_irqsave(&g_pmm_lock);
    uint64_t v = g_free_pages;
    spin_unlock_irqrestore(&g_pmm_lock, flags);
    return v;
}
uint64_t pmm_used_page_count(void) {
    uint64_t flags = spin_lock_irqsave(&g_pmm_lock);
    uint64_t v = g_usable_pages - g_free_pages;
    spin_unlock_irqrestore(&g_pmm_lock, flags);
    return v;
}
uint64_t pmm_hhdm_offset(void)        { return g_hhdm_offset; }
uint64_t pmm_bitmap_bytes(void)       { return g_bitmap_bytes; }

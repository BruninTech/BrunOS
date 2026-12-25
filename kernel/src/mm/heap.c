#include "mm/heap.h"

#include <stdbool.h>
#include <stdint.h>
#include "arch/panic.h"
#include "arch/spinlock.h"
#include "lib/string.h"
#include "mm/pmm.h"
#include "mm/vmm.h"

#define HEAP_MAGIC_USED 0x4252554E414C4C43ULL /* "BRUNALLC" */
#define HEAP_MAGIC_FREE 0x4252554E46524545ULL /* "BRUNFREE" */
#define HEAP_ALIGN      16ULL
#define HEAP_GROW_MIN   (64ULL * 1024ULL)

struct heap_block {
    uint64_t magic;
    size_t   size; /* Payload size in bytes (excluding header). */
    struct heap_block *prev;
    struct heap_block *next;
};

static spinlock_t g_heap_lock = SPINLOCK_INIT;
static struct heap_block *g_head = NULL;
static uint64_t g_heap_end = KHEAP_BASE;
static size_t g_initial_bytes = 0;
static size_t g_total_bytes = 0;
static size_t g_used_bytes = 0;
static size_t g_alloc_count = 0;

static inline size_t align_up_size(size_t val, size_t align) {
    return (val + align - 1u) & ~(align - 1u);
}

static bool heap_grow(size_t min_bytes) {
    size_t grow_bytes = (min_bytes < HEAP_GROW_MIN) ? HEAP_GROW_MIN : min_bytes;
    grow_bytes = align_up_size(grow_bytes, PAGE_SIZE);
    size_t page_count = grow_bytes / PAGE_SIZE;

    uint64_t map_start = g_heap_end;
    uint64_t flags = VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE | VMM_FLAG_NX;

    for (size_t i = 0; i < page_count; i++) {
        uint64_t phys = pmm_alloc_page();
        if (phys == 0 || !vmm_map_page(vmm_kernel_space(),
                                       map_start + (uint64_t)i * PAGE_SIZE,
                                       phys, flags)) {
            if (phys != 0) {
                pmm_free_page(phys);
            }
            for (size_t j = 0; j < i; j++) {
                uint64_t old_phys = 0;
                if (vmm_unmap_page(vmm_kernel_space(),
                                   map_start + (uint64_t)j * PAGE_SIZE, &old_phys)) {
                    pmm_free_page(old_phys);
                }
            }
            return false;
        }
    }

    g_heap_end += grow_bytes;
    g_total_bytes += grow_bytes;

    struct heap_block *new_blk = (struct heap_block *)(uintptr_t)map_start;
    new_blk->magic = HEAP_MAGIC_FREE;
    new_blk->size = grow_bytes - sizeof(struct heap_block);
    new_blk->prev = NULL;
    new_blk->next = NULL;

    if (g_head == NULL) {
        g_head = new_blk;
        return true;
    }

    struct heap_block *tail = g_head;
    while (tail->next != NULL) {
        tail = tail->next;
    }

    if (tail->magic == HEAP_MAGIC_FREE) {
        tail->size += grow_bytes;
    } else {
        tail->next = new_blk;
        new_blk->prev = tail;
    }
    return true;
}

static void heap_shrink_tail(void) {
    uint64_t min_end = KHEAP_BASE + g_initial_bytes;
    if (g_heap_end <= min_end || g_head == NULL) {
        return;
    }

    struct heap_block *tail = g_head;
    while (tail->next != NULL) {
        tail = tail->next;
    }

    if (tail->magic != HEAP_MAGIC_FREE) {
        return;
    }

    uint64_t min_tail_end = (uint64_t)(uintptr_t)tail + sizeof(struct heap_block) + HEAP_ALIGN;
    uint64_t keep_end = align_up_size((size_t)min_tail_end, PAGE_SIZE);
    if (keep_end < min_end) {
        keep_end = min_end;
    }
    if (keep_end >= g_heap_end) {
        return;
    }

    uint64_t reclaim_bytes = g_heap_end - keep_end;
    size_t page_count = (size_t)(reclaim_bytes / PAGE_SIZE);
    for (size_t i = 0; i < page_count; i++) {
        uint64_t virt = keep_end + (uint64_t)i * PAGE_SIZE;
        uint64_t phys = 0;
        if (!vmm_unmap_page(vmm_kernel_space(), virt, &phys)) {
            kernel_panic("Heap shrink failed: expected mapped tail page");
        }
        pmm_free_page(phys);
    }

    tail->size -= (size_t)reclaim_bytes;
    g_heap_end = keep_end;
    g_total_bytes -= (size_t)reclaim_bytes;
}

void heap_init(size_t initial_bytes) {
    if (initial_bytes < PAGE_SIZE) {
        initial_bytes = 256u * 1024u;
    }
    initial_bytes = align_up_size(initial_bytes, PAGE_SIZE);

    g_head = NULL;
    g_heap_end = KHEAP_BASE;
    g_initial_bytes = initial_bytes;
    g_total_bytes = 0;
    g_used_bytes = 0;
    g_alloc_count = 0;

    if (!heap_grow(initial_bytes)) {
        kernel_panic("Heap init failed: unable to map initial heap pages");
    }
}

static struct heap_block *find_fit(size_t req_size) {
    struct heap_block *cur = g_head;
    while (cur != NULL) {
        if (cur->magic != HEAP_MAGIC_FREE && cur->magic != HEAP_MAGIC_USED) {
            kernel_panic("Heap corruption detected during allocation");
        }
        if (cur->magic == HEAP_MAGIC_FREE && cur->size >= req_size) {
            return cur;
        }
        cur = cur->next;
    }
    return NULL;
}

static void *kmalloc_locked(size_t size) {
    if (size == 0) {
        return NULL;
    }

    size_t req_size = align_up_size(size, HEAP_ALIGN);
    struct heap_block *blk = find_fit(req_size);
    if (blk == NULL) {
        if (!heap_grow(req_size + sizeof(struct heap_block))) {
            return NULL;
        }
        blk = find_fit(req_size);
        if (blk == NULL) {
            return NULL;
        }
    }

    /* Split block if remainder can hold a header plus at least one aligned unit. */
    if (blk->size >= req_size + sizeof(struct heap_block) + HEAP_ALIGN) {
        uint8_t *next_addr = (uint8_t *)(blk + 1) + req_size;
        struct heap_block *rem = (struct heap_block *)next_addr;
        rem->magic = HEAP_MAGIC_FREE;
        rem->size = blk->size - req_size - sizeof(struct heap_block);
        rem->prev = blk;
        rem->next = blk->next;
        if (rem->next != NULL) {
            rem->next->prev = rem;
        }
        blk->next = rem;
        blk->size = req_size;
    }

    blk->magic = HEAP_MAGIC_USED;
    g_used_bytes += blk->size;
    g_alloc_count++;
    return (void *)(blk + 1);
}

static void kfree_locked(void *ptr) {
    if (ptr == NULL) {
        return;
    }

    uint64_t addr = (uint64_t)(uintptr_t)ptr;
    if (addr < KHEAP_BASE + sizeof(struct heap_block) || addr >= g_heap_end) {
        kernel_panic("kfree failed: pointer outside kernel heap bounds");
    }

    struct heap_block *blk = ((struct heap_block *)ptr) - 1;
    if (blk->magic == HEAP_MAGIC_FREE) {
        kernel_panic("kfree failed: double free detected");
    }
    if (blk->magic != HEAP_MAGIC_USED) {
        kernel_panic("kfree failed: corrupted block header");
    }

    blk->magic = HEAP_MAGIC_FREE;
    g_used_bytes -= blk->size;
    g_alloc_count--;

    /* Forward coalesce. */
    if (blk->next != NULL && blk->next->magic == HEAP_MAGIC_FREE) {
        struct heap_block *n = blk->next;
        blk->size += sizeof(struct heap_block) + n->size;
        blk->next = n->next;
        if (blk->next != NULL) {
            blk->next->prev = blk;
        }
    }

    /* Backward coalesce. */
    if (blk->prev != NULL && blk->prev->magic == HEAP_MAGIC_FREE) {
        struct heap_block *p = blk->prev;
        p->size += sizeof(struct heap_block) + blk->size;
        p->next = blk->next;
        if (p->next != NULL) {
            p->next->prev = p;
        }
    }

    heap_shrink_tail();
}

void *kmalloc(size_t size) {
    uint64_t flags = spin_lock_irqsave(&g_heap_lock);
    void *ptr = kmalloc_locked(size);
    spin_unlock_irqrestore(&g_heap_lock, flags);
    return ptr;
}

void *kcalloc(size_t nmemb, size_t size) {
    if (nmemb == 0 || size == 0) {
        return NULL;
    }
    if (nmemb > (SIZE_MAX / size)) {
        return NULL;
    }
    size_t total = nmemb * size;
    void *ptr = kmalloc(total);
    if (ptr != NULL) {
        memset(ptr, 0, total);
    }
    return ptr;
}

void *krealloc(void *ptr, size_t new_size) {
    if (ptr == NULL) {
        return kmalloc(new_size);
    }
    if (new_size == 0) {
        kfree(ptr);
        return NULL;
    }

    uint64_t flags = spin_lock_irqsave(&g_heap_lock);
    struct heap_block *blk = ((struct heap_block *)ptr) - 1;
    if (blk->magic != HEAP_MAGIC_USED) {
        kernel_panic("Heap corruption detected in krealloc");
    }

    size_t aligned_new = align_up_size(new_size, HEAP_ALIGN);
    if (aligned_new <= blk->size) {
        spin_unlock_irqrestore(&g_heap_lock, flags);
        return ptr;
    }

    void *new_ptr = kmalloc_locked(new_size);
    if (new_ptr != NULL) {
        memcpy(new_ptr, ptr, blk->size);
        kfree_locked(ptr);
    }
    spin_unlock_irqrestore(&g_heap_lock, flags);
    return new_ptr;
}

void kfree(void *ptr) {
    if (ptr == NULL) {
        return;
    }
    uint64_t flags = spin_lock_irqsave(&g_heap_lock);
    kfree_locked(ptr);
    spin_unlock_irqrestore(&g_heap_lock, flags);
}

size_t heap_total_bytes(void) {
    uint64_t flags = spin_lock_irqsave(&g_heap_lock);
    size_t v = g_total_bytes;
    spin_unlock_irqrestore(&g_heap_lock, flags);
    return v;
}

size_t heap_used_bytes(void) {
    uint64_t flags = spin_lock_irqsave(&g_heap_lock);
    size_t v = g_used_bytes;
    spin_unlock_irqrestore(&g_heap_lock, flags);
    return v;
}

size_t heap_alloc_count(void) {
    uint64_t flags = spin_lock_irqsave(&g_heap_lock);
    size_t v = g_alloc_count;
    spin_unlock_irqrestore(&g_heap_lock, flags);
    return v;
}

size_t heap_free_bytes(void) {
    uint64_t flags = spin_lock_irqsave(&g_heap_lock);
    size_t free_sum = 0;
    struct heap_block *cur = g_head;
    while (cur != NULL) {
        if (cur->magic == HEAP_MAGIC_FREE) {
            free_sum += cur->size;
        }
        cur = cur->next;
    }
    spin_unlock_irqrestore(&g_heap_lock, flags);
    return free_sum;
}

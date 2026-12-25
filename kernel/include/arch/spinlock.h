#ifndef BRUNOS_ARCH_SPINLOCK_H
#define BRUNOS_ARCH_SPINLOCK_H

#include <stdint.h>

typedef struct {
    volatile uint32_t locked;
} spinlock_t;

#define SPINLOCK_INIT { 0 }

static inline uint64_t irq_save_disable(void) {
    uint64_t flags;
    __asm__ volatile(
        "pushfq\n\t"
        "pop %0\n\t"
        "cli"
        : "=r"(flags)
        :
        : "memory"
    );
    return flags;
}

static inline void irq_restore(uint64_t flags) {
    __asm__ volatile(
        "push %0\n\t"
        "popfq"
        :
        : "r"(flags)
        : "memory", "cc"
    );
}

static inline uint64_t spin_lock_irqsave(spinlock_t *lock) {
    uint64_t flags = irq_save_disable();
    while (__sync_lock_test_and_set(&lock->locked, 1u) != 0u) {
        __asm__ volatile("pause");
    }
    return flags;
}

static inline void spin_unlock_irqrestore(spinlock_t *lock, uint64_t flags) {
    __sync_lock_release(&lock->locked);
    irq_restore(flags);
}

static inline void spin_force_unlock(spinlock_t *lock) {
    __sync_lock_release(&lock->locked);
}

#endif

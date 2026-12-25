#include "arch/fpu.h"

#include "lib/string.h"

static uint8_t g_fpu_template[FPU_STATE_SIZE] __attribute__((aligned(16)));

void fpu_init(void) {
    uint64_t cr0;
    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    cr0 &= ~((1ULL << 2) | (1ULL << 3)); /* Clear EM, TS */
    cr0 |= (1ULL << 1);                  /* Set MP */
    __asm__ volatile("mov %0, %%cr0" : : "r"(cr0) : "memory");

    uint64_t cr4;
    __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
    cr4 |= (1ULL << 9) | (1ULL << 10);   /* Set OSFXSR, OSXMMEXCPT */
    __asm__ volatile("mov %0, %%cr4" : : "r"(cr4) : "memory");

    uint32_t mxcsr = 0x1F80u; /* Mask all SIMD exceptions */
    __asm__ volatile(
        "fninit\n\t"
        "ldmxcsr %0"
        :
        : "m"(mxcsr)
        : "memory"
    );

    fpu_save(g_fpu_template);
}

void fpu_init_state(uint8_t state[FPU_STATE_SIZE]) {
    memcpy(state, g_fpu_template, FPU_STATE_SIZE);
}

void fpu_save(uint8_t state[FPU_STATE_SIZE]) {
    __asm__ volatile("fxsave (%0)" : : "r"(state) : "memory");
}

void fpu_restore(const uint8_t state[FPU_STATE_SIZE]) {
    __asm__ volatile("fxrstor (%0)" : : "r"(state) : "memory");
}

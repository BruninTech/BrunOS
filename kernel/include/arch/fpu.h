#ifndef BRUNOS_ARCH_FPU_H
#define BRUNOS_ARCH_FPU_H

#include <stdint.h>

#define FPU_STATE_SIZE 512u

void fpu_init(void);
void fpu_init_state(uint8_t state[FPU_STATE_SIZE]);
void fpu_save(uint8_t state[FPU_STATE_SIZE]);
void fpu_restore(const uint8_t state[FPU_STATE_SIZE]);

#endif

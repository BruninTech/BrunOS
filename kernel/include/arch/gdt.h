#ifndef BRUNOS_ARCH_GDT_H
#define BRUNOS_ARCH_GDT_H

#include <stdint.h>

/* Selectors ordered for future Ring 3 + SYSCALL/SYSRET compatibility. */
#define GDT_KERNEL_CODE 0x08
#define GDT_KERNEL_DATA 0x10
#define GDT_USER_DATA   0x18
#define GDT_USER_CODE   0x20
#define GDT_TSS         0x28

void gdt_init(void);
void gdt_set_rsp0(uint64_t rsp0);

#endif

#ifndef BRUNOS_ARCH_PANIC_H
#define BRUNOS_ARCH_PANIC_H

#include "arch/idt.h"

void panic_exception(const struct interrupt_frame *frame);
void user_handle_exception(const struct interrupt_frame *frame);
void kernel_panic(const char *message);

#endif

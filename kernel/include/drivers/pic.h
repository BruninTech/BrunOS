#ifndef BRUNOS_DRIVERS_PIC_H
#define BRUNOS_DRIVERS_PIC_H

#include <stdint.h>
#include "arch/idt.h"

#define PIC_MASTER_OFFSET 32
#define PIC_SLAVE_OFFSET  40
#define IRQ_VECTOR(irq)   ((uint8_t)(PIC_MASTER_OFFSET + (irq)))

void pic_init(void);
void pic_register_irq(uint8_t irq, isr_handler_t handler);
void pic_mask_irq(uint8_t irq);
void pic_unmask_irq(uint8_t irq);
void pic_send_eoi(uint8_t irq);
uint16_t pic_read_isr(void);
uint16_t pic_read_irr(void);
uint64_t pic_spurious_irq7_count(void);
uint64_t pic_spurious_irq15_count(void);

#endif

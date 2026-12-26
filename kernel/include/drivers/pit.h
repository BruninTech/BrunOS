#ifndef BRUNOS_DRIVERS_PIT_H
#define BRUNOS_DRIVERS_PIT_H

#include <stdint.h>

void pit_init(uint32_t freq_hz);
uint64_t pit_ticks(void);
uint64_t pit_uptime_ms(void);
uint32_t pit_frequency(void);
uint32_t pit_divisor(void);
void pit_sleep_ms(uint64_t ms);
/* Polling delay safe both before and after sti (never hangs on missing IRQs). */
void pit_delay_ms_poll(uint32_t ms);
void pit_delay_us_poll(uint32_t us);

#endif

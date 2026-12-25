#ifndef BRUNOS_DRIVERS_CONSOLE_H
#define BRUNOS_DRIVERS_CONSOLE_H

#include <stdint.h>

void console_init(uint64_t margin_x, uint64_t margin_y, uint32_t fg, uint32_t bg);
void console_set_color(uint32_t fg, uint32_t bg);
void console_putc(char c);
void console_puts(const char *s);
int console_ready(void);
void console_force_unlock(void);

#endif

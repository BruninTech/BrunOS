#ifndef BRUNOS_DRIVERS_SERIAL_H
#define BRUNOS_DRIVERS_SERIAL_H

void serial_init(void);
void serial_putc(char c);
void serial_puts(const char *s);
void serial_force_unlock(void);

#endif

#ifndef BRUNOS_LIB_KPRINTF_H
#define BRUNOS_LIB_KPRINTF_H

#include <stdarg.h>

void kprintf(const char *fmt, ...);
void kvprintf(const char *fmt, va_list ap);

#endif

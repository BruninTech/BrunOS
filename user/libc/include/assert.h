#ifndef BRUNOS_USER_ASSERT_H
#define BRUNOS_USER_ASSERT_H

#include <stdlib.h>

#ifdef NDEBUG
#define assert(expr) ((void)0)
#else
void __brunos_assert_fail(const char *expr, const char *file, int line) __attribute__((noreturn));
#define assert(expr) ((expr) ? (void)0 : __brunos_assert_fail(#expr, __FILE__, __LINE__))
#endif

#endif

#include "errno.h"
#include "stdio.h"
#include "stdlib.h"
#include "time.h"
#include "brunos/syscall.h"

int errno = 0;

void __brunos_assert_fail(const char *expr, const char *file, int line) {
    fprintf(stderr, "Assertion failed: %s (%s:%d)\n", expr, file, line);
    abort();
}

time_t time(time_t *t) {
    time_t secs = (time_t)(sys_uptime_ms() / 1000ULL);
    if (t != NULL) {
        *t = secs;
    }
    return secs;
}

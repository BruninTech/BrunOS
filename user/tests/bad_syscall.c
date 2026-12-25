#include <brunos/syscall.h>
#include <stdio.h>
#include <unistd.h>

int main(void) {
    int64_t r1 = sys_write(1, (const void *)0xFFFFFFFF80000000ULL, 16);  /* kernel addr */
    int64_t r2 = sys_write(1, (const void *)0x0000800000000000ULL, 16);  /* non-canonical/limit */
    int64_t r3 = sys_write(1, (const void *)0x00007FFFFFFFFF00ULL, 512); /* overflow across limit */
    int64_t r4 = sys_write(1, (const void *)0x0000000000001000ULL, 16);  /* unmapped user page */
    int64_t r5 = sys_write(1, (const void *)0, 16);                      /* NULL pointer */

    if (r1 != -BRUNOS_EFAULT || r2 != -BRUNOS_EFAULT || r3 != -BRUNOS_EFAULT ||
        r4 != -BRUNOS_EFAULT || r5 != -BRUNOS_EFAULT) {
        printf("[USER] bad_syscall: FAIL r=(%ld,%ld,%ld,%ld,%ld)\n", r1, r2, r3, r4, r5);
        return 1;
    }

    printf("[USER] bad_syscall (pid=%lu): all 5 invalid pointers rejected (-EFAULT)\n", getpid());
    return 0;
}

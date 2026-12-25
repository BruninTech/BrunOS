#include <brunos/fs.h>
#include <stdio.h>
#include <unistd.h>

int main(void) {
    int64_t fd1 = open("/initrd/README.txt", O_RDONLY);
    int64_t fd2 = open("/initrd/DOOM.WAD", O_RDONLY);
    int64_t fd3 = open("/tmp/crash_open.txt", O_CREAT | O_RDWR);

    if (fd1 < 3 || fd2 < 3 || fd3 < 3) {
        printf("[USER] fd_leak_crash: FAIL open (%ld, %ld, %ld)\n", fd1, fd2, fd3);
        return 1;
    }

    const char msg[] = "open-while-unlinked-and-crashing";
    if (write((int)fd3, msg, sizeof(msg) - 1) != (int64_t)(sizeof(msg) - 1)) {
        printf("[USER] fd_leak_crash: FAIL write\n");
        return 2;
    }

    /* Unlink while still open: kernel must free node/data on crash auto-close. */
    if (unlink("/tmp/crash_open.txt") != 0) {
        printf("[USER] fd_leak_crash: FAIL unlink\n");
        return 3;
    }

    printf("[USER] fd_leak_crash (pid=%lu): leaving fds %ld,%ld,%ld open and triggering #DE\n",
           getpid(), fd1, fd2, fd3);

    volatile int one = 1;
    volatile int zero = 0;
    volatile int boom = one / zero;
    (void)boom;
    return 4;
}

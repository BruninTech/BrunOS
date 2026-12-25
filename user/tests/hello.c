#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(void) {
    uint64_t pid = getpid();
    char *msg = (char *)malloc(64);
    if (!msg) {
        puts("[USER] hello: malloc failed");
        return 1;
    }
    strcpy(msg, "Hello from Ring 3 userspace!");
    printf("[USER] hello (pid=%lu): %s (heap=%p)\n", pid, msg, msg);
    free(msg);
    sleep_ms(20);
    return 0;
}

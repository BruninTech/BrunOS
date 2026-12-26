#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(void) {
    const char *ready = "stdin_echo ready\n";
    (void)write(1, ready, strlen(ready));

    char buf[128];
    size_t len = 0;
    while (len + 1 < sizeof(buf)) {
        char ch = 0;
        int64_t r = read(0, &ch, 1);
        if (r <= 0) {
            break;
        }
        if (ch == '\n' || ch == '\r') {
            (void)write(1, "\n", 1);
            break;
        }
        if (ch == 0x03) {
            (void)write(1, "^C\n", 3);
            return -130;
        }
        buf[len++] = ch;
        (void)write(1, &ch, 1);
    }
    buf[len] = '\0';

    char out[160];
    int n = snprintf(out, sizeof(out), "GOT: %s\n", buf);
    if (n > 0) {
        (void)write(1, out, (size_t)n);
    }
    return 0;
}

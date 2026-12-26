#include <stdint.h>
#include <stdio.h>

int main(void) {
    puts("[spin] running (press Ctrl+C to stop)...");
    volatile uint64_t counter = 0;
    for (;;) {
        counter++;
    }
    return 0;
}

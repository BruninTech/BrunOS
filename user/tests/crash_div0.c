#include <stdio.h>

int main(void) {
    puts("[USER] crash_div0: triggering divide-by-zero in Ring 3");
    __asm__ volatile(
        "xor %%rdx, %%rdx\n\t"
        "mov $1, %%rax\n\t"
        "xor %%rcx, %%rcx\n\t"
        "div %%rcx\n\t"
        : : : "rax", "rcx", "rdx"
    );
    return 0;
}

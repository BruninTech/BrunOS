#include <stdint.h>
#include <stdio.h>

int main(void) {
    puts("[USER] crash_kmem: attempting write to kernel memory from Ring 3");
    volatile uint64_t *kernel_ptr = (volatile uint64_t *)0xFFFFFFFF80000000ULL;
    *kernel_ptr = 0xDEADBEEFCAFEBABEULL;
    return 0;
}

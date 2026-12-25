#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv) {
    if (argc != 4 || argv == NULL) {
        printf("[USER] argv_echo: FAIL bad argc=%d\n", argc);
        return 1;
    }
    if (strcmp(argv[1], "hello") != 0 ||
        strcmp(argv[2], "brunos64") != 0 ||
        strcmp(argv[3], "--count=42") != 0) {
        printf("[USER] argv_echo: FAIL unexpected args (%s, %s, %s)\n",
               argv[1], argv[2], argv[3]);
        return 2;
    }

    printf("[USER] argv_echo (pid=%lu): argc=%d argv=[%s, %s, %s, %s]\n",
           getpid(), argc, argv[0], argv[1], argv[2], argv[3]);
    return 42;
}

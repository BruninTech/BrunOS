#include <stdio.h>
#include <unistd.h>

int main(void) {
    /* Nilakantha series for pi + live SSE2 registers across sleep/preemption. */
    double pi = 3.0;
    double sign = 1.0;
    double check = 123.456789;
    volatile double keep = 2.5;

    for (int i = 1; i <= 4000; i++) {
        double n = (double)(2 * i);
        double term = 4.0 / (n * (n + 1.0) * (n + 2.0));
        pi += sign * term;
        sign = -sign;
        check += 0.0001 * keep;
        if ((i % 400) == 0) {
            sleep_ms(2);
        }
    }

    double pi_err = pi - 3.14159265358979;
    if (pi_err < 0.0) pi_err = -pi_err;
    double check_err = check - (123.456789 + 4000.0 * 0.0001 * 2.5);
    if (check_err < 0.0) check_err = -check_err;

    printf("[USER] float_a (pid=%lu): pi=%.6f (err=%.6f) check=%.6f\n",
           getpid(), pi, pi_err, check);

    if (pi_err > 1e-6 || check_err > 1e-6) {
        puts("[USER] float_a: FPU/SSE corruption detected!");
        return 1;
    }
    return 0;
}

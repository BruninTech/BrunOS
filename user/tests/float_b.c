#include <stdio.h>
#include <unistd.h>

int main(void) {
    /* Taylor series for e = sum(1/k!) with distinct live SSE2 state. */
    double e = 1.0;
    double fact = 1.0;
    double acc = -987.654321;
    volatile double step = 1.75;

    for (int i = 1; i <= 20; i++) {
        fact *= (double)i;
        e += 1.0 / fact;
        acc += step * 3.0;
        sleep_ms(3);
    }

    /* Extra pure CPU-bound float loop to catch timer preemption mid-SSE math. */
    double s = 1.0;
    for (int i = 0; i < 50000; i++) {
        s = (s * 1.00001) + 0.000001;
        s = (s - 0.000001) / 1.00001;
    }

    double e_err = e - 2.71828182845904;
    if (e_err < 0.0) e_err = -e_err;
    double acc_err = acc - (-987.654321 + 20.0 * 1.75 * 3.0);
    if (acc_err < 0.0) acc_err = -acc_err;
    double s_err = s - 1.0;
    if (s_err < 0.0) s_err = -s_err;

    printf("[USER] float_b (pid=%lu): e=%.6f (err=%.6f) acc=%.6f s=%.6f\n",
           getpid(), e, e_err, acc, s);

    if (e_err > 1e-6 || acc_err > 1e-6 || s_err > 1e-4) {
        puts("[USER] float_b: FPU/SSE corruption detected!");
        return 1;
    }
    return 0;
}

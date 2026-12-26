#include "math.h"

double fabs(double x) {
    return (x < 0.0) ? -x : x;
}

double floor(double x) {
    long long i = (long long)x;
    if ((double)i > x) i--;
    return (double)i;
}

double ceil(double x) {
    long long i = (long long)x;
    if ((double)i < x) i++;
    return (double)i;
}

double sqrt(double x) {
    if (x <= 0.0) return 0.0;
    double g = (x >= 1.0) ? x : 1.0;
    for (int i = 0; i < 40; i++) {
        g = 0.5 * (g + x / g);
    }
    return g;
}

static double wrap_pi(double x) {
    const double two_pi = 6.28318530717958647692;
    const double pi     = 3.14159265358979323846;
    while (x > pi) x -= two_pi;
    while (x < -pi) x += two_pi;
    return x;
}

double sin(double x) {
    x = wrap_pi(x);
    double term = x;
    double sum = x;
    for (int n = 1; n < 10; n++) {
        term *= -x * x / (double)((2 * n) * (2 * n + 1));
        sum += term;
    }
    return sum;
}

double cos(double x) {
    return sin(x + 1.57079632679489661923);
}

double pow(double x, double y) {
    if (y == 0.0) return 1.0;
    int iy = (int)y;
    if ((double)iy == y) {
        double r = 1.0;
        double b = (iy < 0) ? (1.0 / x) : x;
        int e = (iy < 0) ? -iy : iy;
        while (e > 0) {
            if (e & 1) r *= b;
            b *= b;
            e >>= 1;
        }
        return r;
    }
    return 1.0;
}

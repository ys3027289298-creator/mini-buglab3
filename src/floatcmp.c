#include "floatcmp.h"

int price_eq(double a, double b) {
    /* 直接用 == 比浮点 */
    return a == b;
}

double sum_prices(const double *p, int n) {
    double s = 0;
    for (int i = 0; i < n; i++) s += p[i];
    return s;
}

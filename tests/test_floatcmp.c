#include <stdio.h>
#include "floatcmp.h"

int main(void) {
    setbuf(stdout, NULL);
    double a = 0.1 + 0.2;
    double b = 0.3;
    printf("floatcmp: a=%.17f b=%.17f eq=%d (expect 1)\n", a, b, price_eq(a, b));

    double p[10];
    for (int i = 0; i < 10; i++) p[i] = 0.1;
    printf("floatcmp: sum=%.17f (expect 1.0)\n", sum_prices(p, 10));
    return 0;
}

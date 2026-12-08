#include <stdio.h>
#include "flexarr.h"

int main(void) {
    setbuf(stdout, NULL);
    msg_t *m = msg_new(16);
    if (!m) { printf("flexarr: alloc failed\n"); return 1; }
    for (unsigned i = 0; i < 16; i++)
        if (msg_set(m, i, (int)i) != 0) { printf("flexarr: set %u failed\n", i); return 1; }
    long s = 0;
    if (msg_sum(m, 16, &s) != 0) { printf("flexarr: sum failed\n"); return 1; }
    printf("flexarr: n=%u sum=%ld\n", msg_len(m), s);
    /* 边界：n=1 时头部压满 */
    msg_t *one = msg_new(1);
    if (!one) { printf("flexarr: alloc 1 failed\n"); return 1; }
    if (msg_set(one, 0, 7) != 0) { printf("flexarr: set one failed\n"); return 1; }
    long s1 = 0;
    if (msg_sum(one, 1, &s1) != 0) { printf("flexarr: sum one failed\n"); return 1; }
    printf("flexarr: one sum=%ld\n", s1);
    msg_free(m);
    msg_free(one);
    return 0;
}

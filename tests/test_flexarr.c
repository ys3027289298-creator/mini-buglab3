#include <stdio.h>
#include <stdlib.h>
#include "flexarr.h"

int main(void) {
    setbuf(stdout, NULL);
    msg_t *m = msg_new(16);
    if (!m) { printf("flexarr: alloc failed\n"); return 1; }
    for (unsigned i = 0; i < 16; i++) msg_set(m, i, (int)i);
    printf("flexarr: n=%u sum=%ld\n", m->n, msg_sum(m));
    /* 边界：n=1 时头部压满 */
    msg_t *one = msg_new(1);
    msg_set(one, 0, 7);
    printf("flexarr: one sum=%ld\n", msg_sum(one));
    free(m);
    free(one);
    return 0;
}

#include <stdio.h>
#include <string.h>
#include "reentrant.h"

int main(void) {
    setbuf(stdout, NULL);
    printf("reentrant: itoa=%s\n", itoa_cached(42));
    printf("reentrant: pair=%s (expect 11|22)\n", pair_text(11, 22));
    const char *p = itoa_cached(1);
    const char *q = itoa_cached(2);
    printf("reentrant: same_ptr=%d p=%s q=%s\n", p == q, p, q);
    return 0;
}

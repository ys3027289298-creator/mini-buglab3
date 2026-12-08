#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "uninit.h"

int main(void) {
    setbuf(stdout, NULL);
    size_t n = 13;
    unsigned char *p = malloc(n);
    memset(p, 0xab, n);
    printf("uninit: sum=%lu\n", sum_bytes(p, n));
    free(p);
    return 0;
}

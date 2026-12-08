#include <stdio.h>
#include <string.h>
#include "offsetof2.h"

int main(void) {
    setbuf(stdout, NULL);
    unsigned char mem[64];
    memset(mem, 0, sizeof mem);
    big_t *b = (big_t *)mem;

    int *pa = get_a(mem);
    *pa = 17;
    printf("offsetof2: *(get_a)=%d  b->a=%d\n", *pa, b->a);

    long *pb = get_b(mem);
    *pb = 99;
    printf("offsetof2: *(get_b)=%ld  b->b=%ld\n", *pb, b->b);
    printf("offsetof2: real offsets a=%zu b=%zu\n",
           (size_t)((char *)&b->a - (char *)b), (size_t)((char *)&b->b - (char *)b));
    return 0;
}

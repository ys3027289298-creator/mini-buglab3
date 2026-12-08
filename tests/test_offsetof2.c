#include <stdio.h>
#include <string.h>
#include "offsetof2.h"
#include "serialize.h"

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
    printf("offsetof2: real offsets tag=%zu a=%zu b=%zu\n",
           (size_t)offsetof(big_t, tag), (size_t)offsetof(big_t, a),
           (size_t)offsetof(big_t, b));
    printf("offsetof2: sizeof=%zu (expect %u)\n", sizeof(big_t), BIG_PROTO_BYTES);
    return 0;
}

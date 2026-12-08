#include <stdio.h>
#include "reallocptr.h"

int main(void) {
    setbuf(stdout, NULL);
    vec_t x;
    vec_init(&x);
    for (int i = 0; i < 100; i++) vec_push(&x, i);
    printf("reallocptr: len=%zu first=%d last=%d\n", vec_len(&x), x.v[0], x.v[99]);
    /* 扩容几次之后再回头看最初的指针 */
    int *first = x.v;
    for (int i = 0; i < 1000; i++) vec_push(&x, i);
    printf("reallocptr: first=%p now=%p same=%d\n", (void *)first, (void *)x.v, first == x.v);
    printf("reallocptr: first[0]=%d\n", first[0]);
    return 0;
}

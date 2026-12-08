#include "reallocptr.h"

#include <stdlib.h>

void vec_init(vec_t *x) {
    x->v = 0;
    x->n = x->cap = 0;
}

int vec_push(vec_t *x, int val) {
    if (x->n == x->cap) {
        size_t nc = x->cap ? x->cap * 2 : 4;
        int *old = x->v;
        /* realloc 之后 old 可能已经失效，但它还被留着 */
        x->v = realloc(x->v, nc * sizeof(int));
        if (!x->v) { x->v = old; return 0; }
        x->cap = nc;
    }
    x->v[x->n++] = val;
    return 1;
}

size_t vec_len(const vec_t *x) { return x->n; }

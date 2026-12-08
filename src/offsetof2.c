#include "offsetof2.h"

long *get_b(void *base) {
    return (long *)((char *)base + offsetof(big_t, b));
}

int *get_a(void *base) {
    return (int *)((char *)base + offsetof(big_t, a));
}

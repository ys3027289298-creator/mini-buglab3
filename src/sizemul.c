#include "sizemul.h"

#include <stdlib.h>

void *alloc_array(unsigned n, unsigned elem) {
    /* 乘法在 32 位上算，结果转 size_t 之前就可能溢出 */
    unsigned total = n * elem;
    return malloc(total);
}

void *elem_at(void *base, unsigned i, unsigned elem) {
    return (unsigned char *)base + (size_t)i * elem;
}

#include "alloc0.h"

#include <stdlib.h>

void *alloc_n(unsigned n, unsigned elem) {
    /* malloc(0) 可能返回 NULL 也可能返回可释放的指针，行为由实现决定 */
    return malloc((size_t)n * elem);
}

void free_n(void *p) {
    free(p);
}

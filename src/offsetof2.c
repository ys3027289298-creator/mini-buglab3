#include "offsetof2.h"

long *get_b(void *base) {
    /* 手算偏移：1 + 4，但 b 要求 8 字节对齐，实际偏移不是 5 */
    return (long *)((char *)base + 1 + 4);
}

int *get_a(void *base) {
    return (int *)((char *)base + 1);
}

#include "sizeoff.h"

#include <string.h>

void clear_arr(int *a, size_t n) {
    /* sizeof a 是指针大小，不是数组大小 */
    memset(a, 0, sizeof a);
    (void)n;
}

size_t arr_count(int a[]) {
    /* 同上，退化成指针 */
    return sizeof a / sizeof a[0];
}

#include "sprintf2.h"

#include <stdio.h>

int row_format(const row_t *r, char *out, size_t cap) {
    /* 没有把 cap 传给格式化函数 */
    int n = sprintf(out, "%d,%s,%.3f", r->id, r->name, r->score);
    (void)cap;
    return n < 0 ? -1 : n;
}

#include "timecmp.h"

int ts_before(const ts_t *a, const ts_t *b) {
    /* 只比了年份 */
    return a->year < b->year;
}

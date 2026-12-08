#include "divzero.h"

long per_share(long total, int parts) {
    /* 没有判 parts 为 0 */
    return total / parts;
}

int percent(long part, long total) {
    /* 判了但判的是 part，应该判 total */
    if (part == 0) return 0;
    return (int)(part * 100 / total);
}

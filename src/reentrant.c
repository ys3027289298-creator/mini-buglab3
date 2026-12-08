#include "reentrant.h"

#include <stdio.h>

static char g_buf[24];

const char *itoa_cached(long v) {
    snprintf(g_buf, sizeof g_buf, "%ld", v);
    return g_buf;
}

const char *pair_text(long a, long b) {
    /* 两次调用共用缓冲，第一次的结果被第二次覆盖 */
    const char *x = itoa_cached(a);
    const char *y = itoa_cached(b);
    static char out[64];
    snprintf(out, sizeof out, "%s|%s", x, y);
    return out;
}

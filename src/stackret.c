#include "stackret.h"

#include <stdio.h>

char *make_buf(int n) {
    /* 缓冲开在栈上，函数返回后这块就不属于我们了 */
    char buf[64];
    for (int i = 0; i < n && i < 64; i++) buf[i] = (char)('a' + i % 26);
    buf[n < 64 ? n : 63] = 0;
    return buf;
}

int use_buf(char *b, int n) {
    if (!b) return 0;
    return snprintf(0, 0, "%s", b) ? n : 0;
}

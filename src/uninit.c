#include "uninit.h"

unsigned long sum_bytes(const unsigned char *p, size_t n) {
    unsigned long s = 0;
    /* 末尾不足八字节时，按八字节读，多读的部分是未初始化的 */
    for (size_t i = 0; i + 8 <= n; i += 8) {
        unsigned long w;
        __builtin_memcpy(&w, p + i, 8);
        s += w;
    }
    size_t tail = n % 8;
    if (tail) {
        unsigned long w;
        __builtin_memcpy(&w, p + n - tail, 8);   /* 读出去 */
        s += w;
    }
    return s;
}

#include "uninit.h"

unsigned long sum_bytes(const unsigned char *p, size_t n) {
    unsigned long s = 0;
    size_t i = 0;

    /* 整块部分：每八字节按一个机器字累加，规则保持不变 */
    while (n - i >= 8) {
        unsigned long w;
        __builtin_memcpy(&w, p + i, 8);
        s += w;
        i += 8;
    }

    /* 尾巴统一按字节逐个累加，只读 p[i] 本身，不会读到缓冲区之外 */
    for (; i < n; i++)
        s += (unsigned long)p[i];

    return s;
}

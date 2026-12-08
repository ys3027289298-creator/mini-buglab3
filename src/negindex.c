#include "negindex.h"

int tail_at(const int *v, size_t len, int n) {
    /* 空表无元素可取：直接返回，绝不解引用，避免 len-1 下溢 */
    if (len == 0)
        return 0;

    /*
     * 入口归一化：先在有符号域把序号夹到 [1, len]，再转无符号。
     * 负数和 0 在比较阶段就被挡住，不会经 (size_t) 回绕成极大下标。
     * len 超过 INT_MAX 时 (int)len 会截断，因此 n > (int)len 只可能
     * 为真，夹到 len 分支依然安全，不会漏判。
     */
    if (n < 1)
        n = 1;
    else if ((size_t)n > len)
        n = (int)len;

    /* n 此时落在 [1, len]，len - n 在无符号域不可能下溢 */
    return v[len - (size_t)n];
}

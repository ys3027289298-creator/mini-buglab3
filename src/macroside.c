#include "macroside.h"

static int g_pull;

/* 每次调用都从序列里取下一个，并递增计数 */
static int pull(const int *v, size_t n) {
    int x = (g_pull < (int)n) ? v[g_pull] : 0;
    g_pull++;
    return x;
}

int max_with_count(const int *v, size_t n, int *count) {
    if (n == 0) return 0;
    int best = v[0];
    for (size_t i = 1; i < n; i++) {
        /* 宏的参数有副作用，展开后 pull 被调用两次 */
        best = MAXV(best, pull(v + i, n - i));
        if (count) (*count)++;
    }
    return best;
}

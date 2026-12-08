#include "negindex.h"

int tail_at(const int *v, size_t len, int n) {
    /* n 从 1 开始，减 1 之后转 size_t，n 为 0 时变成极大值 */
    return v[len - (size_t)(n - 1) - 1];
}

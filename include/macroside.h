#include <stddef.h>
/* 取两个数里较大的 */
#define MAXV(a, b) ((a) > (b) ? (a) : (b))

/* 用 MAXV 求数组最大值，计数递增放在参数里 */
int max_with_count(const int *v, size_t n, int *count);

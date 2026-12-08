#include "freestack.h"

#include <stdlib.h>

char *make_temp(int n) {
    /* 小尺寸时用静态区，大尺寸用堆；但返回类型一样，调用方分不清该不该释放 */
    static char small[32];
    if (n <= 32) return small;
    return malloc((size_t)n);
}

void drop_temp(char *p) {
    /* 一律 free，静态区那个就被 free 了 */
    free(p);
}

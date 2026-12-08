#include <stddef.h>
typedef struct {
    char tag;
    int  a;
    long b;
} big_t;

/* 取字段 b 的地址 */
long *get_b(void *base);
/* 取字段 a 的地址 */
int *get_a(void *base);

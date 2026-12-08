#include <stddef.h>
typedef struct {
    int year, month, day, hour, minute, second;
} ts_t;

/* 判断 a 是否早于 b */
int ts_before(const ts_t *a, const ts_t *b);

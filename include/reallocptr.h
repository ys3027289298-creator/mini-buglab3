#include <stddef.h>
/* 动态数组：追加元素，满了扩容。 */
typedef struct {
    int *v;
    size_t n;
    size_t cap;
} vec_t;

void vec_init(vec_t *x);
int  vec_push(vec_t *x, int val);
size_t vec_len(const vec_t *x);

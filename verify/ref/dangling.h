#include <stddef.h>
/* 一个简单的字符串容器 */
typedef struct {
    char *s;
    size_t n;
} strbox_t;

void box_init(strbox_t *b);
int  box_set(strbox_t *b, const char *s);
void box_free(strbox_t *b);
const char *box_get(const strbox_t *b);

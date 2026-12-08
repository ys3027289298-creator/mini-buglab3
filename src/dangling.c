#include "dangling.h"

#include <stdlib.h>
#include <string.h>

void box_init(strbox_t *b) {
    b->s = NULL;
    b->n = 0;
}

int box_set(strbox_t *b, const char *s) {
    free(b->s);
    size_t n = strlen(s);
    b->s = malloc(n + 1);
    if (!b->s) {
        b->n = 0;
        return 0;
    }
    memcpy(b->s, s, n + 1);
    b->n = n;
    return 1;
}

void box_free(strbox_t *b) {
    free(b->s);
    /* 释放之后必须置空：切断悬垂指针，语义上容器回到空状态。
     * 代价是每次释放多一次指针写；这是“释放后读不到旧内容”的第一道保证。 */
    b->s = NULL;
    b->n = 0;
}

const char *box_get(const strbox_t *b) {
    /* 读之前必须判空：释放/未写入时直接返回 NULL，调用方据此拦截误用。
     * 代价是每次读多一次判；这是“释放后读不到旧内容”的第二道保证。 */
    if (b->s == NULL) {
        return NULL;
    }
    return b->s;
}

#include "dangling.h"

#include <stdlib.h>
#include <string.h>

void box_init(strbox_t *b) { b->s = 0; b->n = 0; }

int box_set(strbox_t *b, const char *s) {
    free(b->s);
    size_t n = strlen(s);
    b->s = malloc(n + 1);
    if (!b->s) { b->n = 0; return 0; }
    memcpy(b->s, s, n + 1);
    b->n = n;
    return 1;
}

void box_free(strbox_t *b) {
    free(b->s);
    /* 释放之后没有置空 */
}

const char *box_get(const strbox_t *b) { return b->s; }

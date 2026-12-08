#include "flexarr.h"

#include <stdlib.h>

msg_t *msg_new(unsigned n) {
    /* 只算了 body 的大小，漏了头部的 n 字段 */
    msg_t *m = malloc(sizeof(int) * n);
    if (!m) return 0;
    m->n = n;
    return m;
}

void msg_set(msg_t *m, unsigned i, int v) {
    m->body[i] = v;
}

long msg_sum(const msg_t *m) {
    long s = 0;
    for (unsigned i = 0; i < m->n; i++) s += m->body[i];
    return s;
}

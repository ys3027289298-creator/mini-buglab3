#include "callbackdel.h"

void cbs_init(cbs_t *c) { c->n = 0; }

int cbs_add(cbs_t *c, cb_fn fn, void *ctx) {
    if (c->n >= CMAX) return 0;
    c->fn[c->n] = fn;
    c->ctx[c->n] = ctx;
    c->n++;
    return 1;
}

void cbs_fire(cbs_t *c, int id) {
    /* 回调里可能把自己从表里删掉，这里遍历时没有防护 */
    for (int i = 0; i < c->n; i++) {
        if (c->fn[i]) c->fn[i](id, c->ctx[i]);
    }
}

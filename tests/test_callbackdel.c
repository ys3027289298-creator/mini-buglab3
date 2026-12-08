#include <stdio.h>
#include "callbackdel.h"

static cbs_t g;

static void self_removing(int id, void *ctx) {
    (void)ctx;
    /* 把自己从表里移除：把 n 减一，后面的回调就漏了 */
    g.n--;
    printf("callbackdel: removed one at id=%d, n=%d\n", id, g.n);
}

static void normal(int id, void *ctx) {
    (void)ctx;
    printf("callbackdel: normal got id=%d\n", id);
}

int main(void) {
    setbuf(stdout, NULL);
    cbs_init(&g);
    cbs_add(&g, self_removing, 0);
    cbs_add(&g, normal, 0);
    cbs_fire(&g, 1);
    printf("callbackdel: fired with n=%d\n", g.n);
    return 0;
}

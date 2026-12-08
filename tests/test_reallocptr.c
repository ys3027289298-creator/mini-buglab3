#include <stdio.h>
#include "reallocptr.h"

/*
 * 重做后的行为基线：追加/读出与原来一致，但不再缓存裸指针。
 * 搬家后旧地址可能失效，所有回头读都走 vec_get 现取 x->v。
 */
int main(void) {
    setbuf(stdout, NULL);
    vec_t x;
    vec_init(&x);
    for (int i = 0; i < 100; i++) vec_push(&x, i);

    int ok = 0;
    int first = vec_get(&x, 0, &ok);
    int last  = vec_get(&x, 99, &ok);
    printf("reallocptr: len=%zu first=%d last=%d\n",
           vec_len(&x), first, last);

    /* 记录搬家前地址，再触发若干次扩容；地址允许改变，数据不允许错 */
    int *before = x.v;
    for (int i = 0; i < 1000; i++) vec_push(&x, i);
    printf("reallocptr: before=%p now=%p moved=%d\n",
           (void *)before, (void *)x.v, before != x.v);

    /* 纪律：不碰 before，统一用 vec_get 从当前 x->v 读 */
    int v0 = vec_get(&x, 0, &ok);
    printf("reallocptr: [0]=%d ok=%d grows=%zu\n",
           v0, ok, vec_grows(&x));
    vec_free(&x);
    return 0;
}

/*
 * 验收结果 1/4：逐元素读值比对
 * 追加 300000 个元素，每个元素都通过 vec_get 逐一回读比对，
 * 同时校验顺序、长度与容量增长策略（4 起步翻倍）。
 */
#include <stdio.h>
#include <stdlib.h>
#include "reallocptr.h"

#define N 300000

int main(void) {
    setbuf(stdout, NULL);
    vec_t x;
    vec_init(&x);

    for (int i = 0; i < N; i++) {
        if (!vec_push(&x, i)) {
            printf("FAIL readback: push 失败于 i=%d\n", i);
            return 1;
        }
    }

    int fail = 0;
    if (vec_len(&x) != N) {
        printf("FAIL readback: len=%zu 期望 %d\n", vec_len(&x), N);
        fail = 1;
    }

    /* 逐元素读值比对，全部走 vec_get 现取地址，不缓存 int* */
    for (int i = 0; i < N; i++) {
        int ok = 0;
        int got = vec_get(&x, (size_t)i, &ok);
        if (!ok || got != i) {
            printf("FAIL readback: 下标 %d 读到 %d (ok=%d)，期望 %d\n",
                   i, got, ok, i);
            if (++fail >= 10) break;
        }
    }

    /* 容量必须是翻倍序列里第一个 >= N 的值：4*2^k */
    size_t expect_cap = 4;
    while (expect_cap < (size_t)N) expect_cap *= 2;
    if (vec_cap(&x) != expect_cap) {
        printf("FAIL readback: cap=%zu 期望 %zu\n", vec_cap(&x), expect_cap);
        fail = 1;
    }

    /* 越界读必须被拒绝，而不是读野指针 */
    int ok = 1;
    (void)vec_get(&x, N, &ok);
    if (ok) { printf("FAIL readback: 越界下标未被拒绝\n"); fail = 1; }

    if (!fail)
        printf("PASS readback: %d 个元素逐值比对全部正确，顺序不变，"
               "len=%zu cap=%zu grows=%zu\n",
               N, vec_len(&x), vec_cap(&x), vec_grows(&x));
    vec_free(&x);
    return fail ? 1 : 0;
}

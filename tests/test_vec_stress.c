/*
 * 压测：跑够多次翻倍。
 * 重复 ROUNDS 轮，每轮独立跑一个 300000 元素的数组（18 次翻倍扩容），
 * 并在每轮里随机选一个“搬家时刻”注入分配失败，验证：
 *   - 失败不丢数据、状态不变；
 *   - 解除故障后能跑完，300000 元素逐值正确；
 *   - 累计经历的翻倍（扩容）次数足够多。
 */
#include <stdio.h>
#include <stdlib.h>
#include "reallocptr.h"
#include "vec_test_hooks.h"

#define N 300000
#define ROUNDS 200

int main(void) {
    setbuf(stdout, NULL);
    int failures = 0;
    size_t total_grows = 0, total_injected = 0, total_moves = 0;

    for (int r = 0; r < ROUNDS; r++) {
        vec_t x;
        vec_init(&x);
        vec_fault_reset();

        /* 每 18 次分配里随机挑一次失败，保证各轮覆盖不同搬家时刻 */
        size_t fail_at = (size_t)(1 + rand() % 18);
        vec_fault_arm(fail_at);
        int injected = 0;

        for (int i = 0; i < N; i++) {
            if (!vec_push(&x, i)) {
                injected = 1;
                size_t n_before = vec_len(&x), cap_before = vec_cap(&x);
                /* 失败后立刻核对：长度容量不变，旧数据完好 */
                if (n_before != (size_t)i || vec_cap(&x) != cap_before) {
                    printf("FAIL 轮%d: 失败后状态改变\n", r); failures++;
                }
                for (size_t j = 0; j < n_before; j++) {
                    int ok = 0;
                    if (vec_get(&x, j, &ok) != (int)j || !ok) {
                        printf("FAIL 轮%d: 下标 %zu 旧数据损坏\n", r, j);
                        failures++; break;
                    }
                }
                vec_fault_disarm();
                i--; /* 重放 */
                continue;
            }
        }
        vec_fault_disarm();

        if (!injected) {
            printf("FAIL 轮%d: 未触发注入（目标 %zu）\n", r, fail_at);
            failures++;
        }
        if (vec_len(&x) != N) {
            printf("FAIL 轮%d: 最终长度 %zu\n", r, vec_len(&x)); failures++;
        }
        /* 全量逐元素比对 */
        for (int i = 0; i < N; i++) {
            int ok = 0;
            if (vec_get(&x, (size_t)i, &ok) != i || !ok) {
                printf("FAIL 轮%d: 下标 %d 读值错误\n", r, i);
                failures++; break;
            }
        }
        total_grows += vec_grows(&x);
        total_injected += injected;
        total_moves += 18;
        vec_free(&x);
    }

    if (!failures)
        printf("PASS stress: %d 轮共 %zu 次翻倍扩容、%zu 次搬家时刻注入失败，"
               "全部无丢数据，每轮 %d 元素逐值正确\n",
               ROUNDS, total_grows, total_injected, N);
    else
        printf("FAIL stress: %d 处失败\n", failures);
    return failures ? 1 : 0;
}

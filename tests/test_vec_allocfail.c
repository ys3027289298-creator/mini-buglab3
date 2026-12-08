/*
 * 验收结果 2/4：构造分配失败的丢数据检查
 * 用故障注入让 realloc 在“搬家那一刻”返回 NULL：
 *   - 对每一次扩容分别注入一次失败，验证旧指针不被覆盖、旧数据全可读；
 *   - 验证失败后重试可以成功，最终 300000 个元素一个不丢；
 *   - 验证连续失败期间数组状态始终不变。
 */
#include <stdio.h>
#include <stdlib.h>
#include "reallocptr.h"
#include "vec_test_hooks.h"

#define N 300000

/* 校验当前数组：长度等于 want，且 [0,want) 每个元素值等于其下标，
 * 容量不小于元素数。失败时刻和恢复时刻都用它。 */
static int check_intact(const vec_t *x, size_t want, size_t want_cap) {
    (void)want_cap;
    if (vec_len(x) != want) {
        printf("    FAIL 长度 %zu != %zu\n", vec_len(x), want);
        return 1;
    }
    if (vec_cap(x) < want) {
        printf("    FAIL 容量 %zu < 元素数 %zu\n", vec_cap(x), want);
        return 1;
    }
    for (size_t i = 0; i < want; i++) {
        int ok = 0;
        int v = vec_get(x, i, &ok);
        if (!ok || v != (int)i) {
            printf("    FAIL 下标 %zu 读到 %d(ok=%d)\n", i, v, ok);
            return 1;
        }
    }
    return 0;
}

/* 推到恰好装满当前容量，下一次 push 必然触发 realloc 搬家 */
static int fill_to_cap(vec_t *x) {
    while (vec_len(x) < vec_cap(x))
        if (!vec_push(x, (int)vec_len(x))) return 1;
    return 0;
}

int main(void) {
    setbuf(stdout, NULL);
    int failures = 0;

    /* ---- 场景 A：每一次扩容点分别失败一次（含首次分配） ---- */
    /* 300000 元素对应 4,8,...,262144 共 17 次底层分配调用 */
    size_t total_alloc_calls;
    {
        vec_t x;
        vec_init(&x);
        vec_fault_arm((size_t)-1);       /* 永不触发，只数调用次数 */
        for (int i = 0; i < N; i++)
            if (!vec_push(&x, i)) { printf("FAIL 预演 push 失败\n"); return 1; }
        total_alloc_calls = vec_alloc_call_count();
        vec_fault_disarm();
        vec_free(&x);
    }
    vec_fault_reset();

    for (size_t fail_call = 1; fail_call <= total_alloc_calls; fail_call++) {
        vec_t x;
        vec_init(&x);
        vec_fault_reset();
        vec_fault_arm(fail_call);

        size_t cap_before = 0, n_before = 0;
        int saw_failure = 0;
        for (int i = 0; i < N; i++) {
            int rc = vec_push(&x, i);
            if (!rc) {
                /* 失败这一刻：旧指针必须还在，旧数据一个不能丢 */
                saw_failure = 1;
                if (vec_len(&x) != n_before || vec_cap(&x) != cap_before) {
                    printf("FAIL 场景A 调用%zu: 失败后状态被改动 "
                           "n=%zu->%zu cap=%zu->%zu\n",
                           fail_call, n_before, vec_len(&x),
                           cap_before, vec_cap(&x));
                    failures++;
                }
                if (check_intact(&x, n_before, cap_before)) {
                    printf("FAIL 场景A 调用%zu: 失败后旧数据损坏/丢失\n",
                           fail_call);
                    failures++;
                }
                vec_fault_disarm();    /* 解除故障，后续重试应成功 */
                i--;                   /* 重放这一个元素 */
                continue;
            }
            n_before = vec_len(&x);
            cap_before = vec_cap(&x);
        }
        vec_fault_disarm();
        if (!saw_failure) {
            printf("FAIL 场景A 调用%zu: 故障未被触发\n", fail_call);
            failures++;
        }
        /* 失败恢复后全量数据仍须完整、顺序不变 */
        if (check_intact(&x, N, vec_cap(&x))) {
            printf("FAIL 场景A 调用%zu: 恢复后最终数据不完整\n", fail_call);
            failures++;
        }
        vec_free(&x);
    }

    /* ---- 场景 B：在装满边界上连续失败两次，第三次才成功 ---- */
    {
        vec_t x;
        vec_init(&x);
        vec_fault_reset();
        /* 先完成首次分配并装若干元素，保证失败时确有旧数据要保 */
        for (int i = 0; i < 4; i++)
            if (!vec_push(&x, i)) { printf("FAIL 场景B 预填充失败\n"); return 1; }
        if (fill_to_cap(&x)) { printf("FAIL 场景B 装填失败\n"); return 1; }
        size_t n0 = vec_len(&x), cap0 = vec_cap(&x);
        if (n0 == 0) { printf("FAIL 场景B: 预填充为空，无法检验保数据\n"); return 1; }

        vec_fault_arm(vec_alloc_call_count() + 1); /* 下一次分配失败 */
        if (vec_push(&x, 999001)) {
            printf("FAIL 场景B: 第一次故障未生效\n"); failures++;
        }
        if (check_intact(&x, n0, cap0)) {
            printf("FAIL 场景B: 第一次失败后丢数据\n"); failures++;
        }
        /* 第一次失败后计数已 +1，再次布防到新的“下一次分配” */
        vec_fault_arm(vec_alloc_call_count() + 1);
        if (vec_push(&x, 999001)) {
            printf("FAIL 场景B: 第二次故障未生效\n"); failures++;
        }
        if (check_intact(&x, n0, cap0)) {
            printf("FAIL 场景B: 连续失败后丢数据\n"); failures++;
        }
        vec_fault_disarm();
        if (!vec_push(&x, 999001)) {
            printf("FAIL 场景B: 解除故障后仍无法追加\n"); failures++;
        }
        if (vec_len(&x) != n0 + 1 || vec_cap(&x) != cap0 * 2) {
            printf("FAIL 场景B: 恢复后 n/cap 异常\n"); failures++;
        }
        /* 恢复后长度 n0+1：前 n0 个旧元素值仍等于各自下标，
         * 末位是重试成功的新元素，分开校验。 */
        for (size_t i = 0; i < n0; i++) {
            int ok = 0;
            if (vec_get(&x, i, &ok) != (int)i || !ok) {
                printf("FAIL 场景B: 恢复后旧数据下标 %zu 错误\n", i);
                failures++;
                break;
            }
        }
        {
            int ok = 0;
            if (vec_get(&x, n0, &ok) != 999001 || !ok) {
                printf("FAIL 场景B: 重试元素值错误\n"); failures++;
            }
        }
        vec_free(&x);
    }

    if (!failures)
        printf("PASS allocfail: 遍历 %zu 个搬家失败点 + 连续失败场景，"
               "旧指针均保留、%d 元素无丢失、重试后数据完整\n",
               total_alloc_calls, N);
    return failures ? 1 : 0;
}

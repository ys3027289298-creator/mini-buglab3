/*
 * 验收结果 4/4：扩容次数计数 + 单次追加 P99 延迟
 *  - 扩容次数必须不超过容量的对数（翻倍策略 => grows = log2(cap/4)+1）；
 *  - 记录每次 push 的纳秒耗时，输出 P50/P99/P999 与最大值，
 *    P99 预算 40ns；
 *  - 同时把每次扩容的序号、搬家前后容量、元素数打印出来供落库。
 */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "reallocptr.h"

#define N 300000
#define P99_BUDGET_NS 40.0

static int cmp_u64(const void *a, const void *b) {
    unsigned long long x = *(const unsigned long long *)a;
    unsigned long long y = *(const unsigned long long *)b;
    return (x > y) - (x < y);
}

static double now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

int main(void) {
    setbuf(stdout, NULL);
    vec_t x;
    vec_init(&x);

    unsigned long long *lat = malloc(sizeof(unsigned long long) * N);
    if (!lat) { printf("FAIL perf: 无法分配计时数组\n"); return 1; }

    size_t prev_grows = 0;
    puts("grow_seq,old_cap,new_cap,elements_at_move");
    for (int i = 0; i < N; i++) {
        double t0 = now_ns();
        int rc = vec_push(&x, i);
        double t1 = now_ns();
        if (!rc) { printf("FAIL perf: push 失败 i=%d\n", i); return 1; }
        lat[i] = (unsigned long long)(t1 - t0);

        if (vec_grows(&x) != prev_grows) {
            printf("%zu,%zu,%zu,%zu\n",
                   vec_grows(&x),
                   x.cap / 2 == 0 ? 0 : (x.cap / 2), /* 搬家前容量 */
                   x.cap, (size_t)i);                /* 搬家发生时的元素下标 */
            prev_grows = vec_grows(&x);
        }
    }

    qsort(lat, N, sizeof(*lat), cmp_u64);
    double p50  = (double)lat[(size_t)(N * 0.50)];
    double p99  = (double)lat[(size_t)(N * 0.99)];
    double p999 = (double)lat[(size_t)(N * 0.999)];
    double maxv = (double)lat[N - 1];

    /* 翻倍策略下扩容次数上界：不超过 log2(cap)，首容 4 */
    size_t cap = vec_cap(&x), log2cap = 0;
    for (size_t c = cap; c > 1; c >>= 1) log2cap++;
    size_t grows = vec_grows(&x);

    int fail = 0;
    printf("len=%zu cap=%zu grows=%zu log2(cap)=%zu\n",
           vec_len(&x), cap, grows, log2cap);
    printf("latency_ns p50=%.1f p99=%.1f p999=%.1f max=%.1f budget_p99=%.0f\n",
           p50, p99, p999, maxv, P99_BUDGET_NS);

    if (grows > log2cap) {
        printf("FAIL perf: 扩容 %zu 次超过 log2(cap)=%zu\n", grows, log2cap);
        fail = 1;
    }
    if (p99 > P99_BUDGET_NS) {
        printf("FAIL perf: P99=%.1fns 超过预算 %.0fns\n",
               p99, P99_BUDGET_NS);
        fail = 1;
    }
    if (!fail)
        printf("PASS perf: grows=%zu <= log2(cap)=%zu，P99=%.1fns <= 40ns\n",
               grows, log2cap, p99);

    free(lat);
    vec_free(&x);
    return fail;
}

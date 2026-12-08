#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "divzero.h"

/*
 * 验收三：单次分摊的分位数。
 * 预算 8 微秒/次，统计 P50/P95/P99，P99 超预算即判失败。
 */

#define N_SAMPLES 20000
#define BUDGET_NS 8000L /* 8 微秒 */

static long samples[N_SAMPLES];

static int cmp_long(const void *a, const void *b) {
    long x = *(const long *)a, y = *(const long *)b;
    return (x > y) - (x < y);
}

static long percentile(double p) {
    /* 样本已升序，p 为 0..1。 */
    size_t idx = (size_t)(p * (N_SAMPLES - 1) + 0.5);
    if (idx >= N_SAMPLES)
        idx = N_SAMPLES - 1;
    return samples[idx];
}

static long now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000000000L + ts.tv_nsec;
}

int main(void) {
    setbuf(stdout, NULL);

    settlement_entry_t entries[32];
    volatile long sink = 0;

    /* 热热身，把冷启动排除在样本外。 */
    for (int i = 0; i < 1000; i++) {
        sink += per_share(100000 + i, 32);
        split_settlement(100000 + i, 32, entries);
        sink += entries[0].share_amount;
    }

    /* 单次分摊 = 服务端算一次并把各份落进结算表。 */
    for (int i = 0; i < N_SAMPLES; i++) {
        long t0 = now_ns();
        split_settlement(100000 + (i % 977), 32, entries);
        long t1 = now_ns();
        samples[i] = t1 - t0;
        sink += entries[i % 32].share_amount;
    }
    qsort(samples, N_SAMPLES, sizeof(long), cmp_long);

    long p50 = percentile(0.50);
    long p95 = percentile(0.95);
    long p99 = percentile(0.99);
    printf("split_settlement(32 parts) ns/call: P50=%ld P95=%ld P99=%ld budget=%ld\n",
           p50, p95, p99, BUDGET_NS);

    /* 核心除法入口的单次开销一并报出来。 */
    long out;
    for (int i = 0; i < N_SAMPLES; i++) {
        long t0 = now_ns();
        safe_div(100000 + (i % 977), 32, &out);
        long t1 = now_ns();
        samples[i] = t1 - t0;
        sink += out;
    }
    qsort(samples, N_SAMPLES, sizeof(long), cmp_long);
    printf("safe_div single call      ns/call: P50=%ld P95=%ld P99=%ld\n",
           percentile(0.50), percentile(0.95), percentile(0.99));

    if (sink == 0xdeadbeef)
        printf("unreachable\n");

    if (p99 > BUDGET_NS) {
        printf("percentile: FAIL (P99 %ld ns > %ld ns)\n", p99, BUDGET_NS);
        return 1;
    }
    printf("percentile: PASS (P99 within 8us)\n");
    return 0;
}

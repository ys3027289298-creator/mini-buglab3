/*
 * 验收三：单次分配的分位数。
 * 只计 msg_new（头+数组一次分配）的耗时，clock_gettime 自身开销
 * 先标定后扣除。门槛：P99 <= 90ns。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "flexarr.h"

/* 90ns 门槛针对生产分配器；ASan 的检测分配器不在性能验收范围内 */
#ifndef __has_feature
#define __has_feature(x) 0
#endif
#if defined(__SANITIZE_ADDRESS__) || __has_feature(address_sanitizer)
int main(void) {
    printf("flexarr_perf: SKIP (asan build, perf gate applies to plain mode)\n");
    return 0;
}
#else

#define SAMPLES 200000
#define P99_LIMIT_NS 90.0

static long long now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000000ll + ts.tv_nsec;
}

static int cmp_ll(const void *a, const void *b) {
    long long x = *(const long long *)a, y = *(const long long *)b;
    return (x > y) - (x < y);
}

int main(void) {
    setbuf(stdout, NULL);
    long long *d = malloc(sizeof *d * SAMPLES);
    if (!d) { printf("perf: oom\n"); return 1; }

    /* 标定计时开销：空测 now_ns 往返 */
    long long cal = 0;
    for (int i = 0; i < 10000; i++) {
        long long t0 = now_ns();
        cal += now_ns() - t0;
    }
    cal /= 10000;

    /* 预热分配器 */
    for (int i = 0; i < 10000; i++) {
        msg_t *m = msg_new((unsigned)(i % MSG_MAX_N) + 1);
        msg_free(m);
    }

    for (int i = 0; i < SAMPLES; i++) {
        unsigned n = (unsigned)(i % MSG_MAX_N) + 1;
        long long t0 = now_ns();
        msg_t *m = msg_new(n);
        long long t1 = now_ns();
        if (!m) { printf("perf: alloc failed\n"); return 1; }
        d[i] = t1 - t0 - cal;
        if (d[i] < 0) d[i] = 0;
        msg_free(m);
    }

    qsort(d, SAMPLES, sizeof *d, cmp_ll);
    double p50 = (double)d[SAMPLES / 2];
    double p99 = (double)d[SAMPLES * 99 / 100];
    double p999 = (double)d[SAMPLES * 999 / 1000];
    printf("flexarr_perf: samples=%d clock_overhead=%lldns\n", SAMPLES, cal);
    printf("flexarr_perf: P50=%.0fns P99=%.0fns P99.9=%.0fns max=%lldns (limit P99<=%.0fns)\n",
           p50, p99, p999, d[SAMPLES - 1], P99_LIMIT_NS);

    int bad = p99 > P99_LIMIT_NS;
    printf("flexarr_perf: %s\n", bad ? "FAIL" : "PASS");
    free(d);
    return bad;
}
#endif

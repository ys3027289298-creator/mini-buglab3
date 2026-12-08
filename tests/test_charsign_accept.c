#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "charsign.h"

/* 修复后验收：
 *   DOMAIN  全值域 0..255 逐字节比，查表结果必须与表一致
 *   LATENCY 单次查表分位数（批测法：每批 256 次覆盖全值域，批均摊单次耗时），
 *           P99 不得超过 8ns
 * 输出按 DOMAIN:/LATENCY: 前缀分行，便于验收脚本拆分记录。 */

static int cmp_double(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static double now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

int main(void) {
    setbuf(stdout, NULL);

    /* 1. 全值域逐字节比 */
    int table[256];
    for (int i = 0; i < 256; i++) table[i] = i * 7 - 1000; /* 非平凡模式 */
    int mism = 0;
    for (int i = 0; i < 256; i++) {
        int got = table_lookup(table, (char)i);
        if (got != table[i]) {
            printf("DOMAIN: mismatch byte=0x%02X got=%d want=%d\n", i, got, table[i]);
            mism++;
        }
    }
    printf("DOMAIN: checked=256 mismatches=%d result=%s\n",
           mism, mism ? "FAIL" : "PASS");

    /* 2. 单次查表分位数 */
    enum { BATCH = 256, TRIALS = 20000 };
    static unsigned char idx[BATCH];
    static double samples[TRIALS];
    unsigned rng = 0x12345678u;
    volatile long sink = 0;
    for (int t = 0; t < TRIALS; t++) {
        for (int k = 0; k < BATCH; k++) { /* 每批覆盖全值域，顺序洗牌 */
            rng = rng * 1664525u + 1013904223u;
            idx[k] = (unsigned char)(k ^ (rng >> 24));
        }
        double t0 = now_ns();
        for (int k = 0; k < BATCH; k++)
            sink += table_lookup(table, (char)idx[k]);
        double t1 = now_ns();
        samples[t] = (t1 - t0) / BATCH;
    }
    qsort(samples, TRIALS, sizeof(double), cmp_double);
    double p50 = samples[TRIALS * 50 / 100];
    double p90 = samples[TRIALS * 90 / 100];
    double p95 = samples[TRIALS * 95 / 100];
    double p99 = samples[TRIALS * 99 / 100];
    double pmax = samples[TRIALS - 1];
    printf("LATENCY: trials=%d batch=%d p50=%.2fns p90=%.2fns p95=%.2fns p99=%.2fns max=%.2fns\n",
           TRIALS, BATCH, p50, p90, p95, p99, pmax);
#if defined(__SANITIZE_ADDRESS__)
    /* 8ns 上限针对生产（plain）构建；工具插桩构建只记录不判定 */
    printf("LATENCY: p99_limit=8ns result=SKIP_TOOL_BUILD (sink=%ld)\n", sink);
    return mism ? 1 : 0;
#else
    printf("LATENCY: p99_limit=8ns result=%s (sink=%ld)\n",
           p99 <= 8.0 ? "PASS" : "FAIL", sink);
    return mism || p99 > 8.0 ? 1 : 0;
#endif
}

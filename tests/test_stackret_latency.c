/*
 * 验收 4/4：单次拼装的分位数。
 * 指标：每次 make_buf 调用的 TSC 周期耗时，换算为纳秒，
 * 输出 min/p50/p90/p99/p99.9/max。预算：P99 <= 50 ns。
 * 计时原语在 ticks.c 中固定以 -O2 编译，与本翻译单元的 -O0/-O2 无关；
 * 每次采样都把 rdtscp 的空转开销从结果中扣除。
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sched.h>
#include "stackret.h"
#include "ticks.h"

#define SAMPLES 200000u
#define BUDGET_NS 50.0

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

static uint64_t quantile(const uint64_t *s, uint64_t n, double q) {
    /* 最近秩法，结果可复现、无插值歧义 */
    uint64_t idx = (uint64_t)(q * (double)n + 0.999999);
    if (idx == 0) idx = 1;
    if (idx > n) idx = n;
    return s[idx - 1];
}

static int run_case(int n, uint64_t overhead, double ghz,
                    double *out_p99_ns) {
    /* 调用方缓冲（栈），全程零分配 */
    char buf[64];

    uint64_t *raw = (uint64_t *)malloc(SAMPLES * sizeof *raw);
    uint64_t *adj = (uint64_t *)malloc(SAMPLES * sizeof *adj);
    if (!raw || !adj) { printf("LATENCY FAIL: oom\n"); return 1; }

    /* 预热：代码页、缓存、分支预测就位 */
    for (int i = 0; i < 10000; i++) make_buf(buf, sizeof buf, n);

    volatile size_t sink = 0;
    for (uint64_t i = 0; i < SAMPLES; i++) {
        uint64_t t0 = ticks_now();
        size_t w = make_buf(buf, sizeof buf, n);
        uint64_t t1 = ticks_now();
        sink += w;
        raw[i] = t1 - t0;
        adj[i] = (t1 - t0 > overhead) ? (t1 - t0 - overhead) : 0;
    }
    if (sink == 0xdeadbeef) printf("%zu", (size_t)sink); /* 防 DCE */

    qsort(adj, SAMPLES, sizeof *adj, cmp_u64);
    qsort(raw, SAMPLES, sizeof *raw, cmp_u64);

    double to_ns = ghz > 0 ? 1.0 / ghz : 0.0;
    struct { const char *name; double q; } qs[] = {
        { "min",   0.0001 },
        { "p50",   0.50 },
        { "p90",   0.90 },
        { "p99",   0.99 },
        { "p99.9", 0.999 },
        { "max",   1.0 },
    };

    printf("LATENCY n=%d samples=%u (cycles -> ns @ %.4f GHz, overhead=%llu cyc)\n",
           n, SAMPLES, ghz, (unsigned long long)overhead);
    double p99 = 0;
    for (unsigned k = 0; k < sizeof qs / sizeof qs[0]; k++) {
        uint64_t ca = quantile(adj, SAMPLES, qs[k].q);
        uint64_t cr = quantile(raw, SAMPLES, qs[k].q);
        printf("  %-6s %8llu cyc  %8.2f ns   (raw %8llu cyc / %7.2f ns)\n",
               qs[k].name,
               (unsigned long long)ca, ca * to_ns,
               (unsigned long long)cr, cr * to_ns);
        if (qs[k].q == 0.99) p99 = ca * to_ns;
    }
    *out_p99_ns = p99;

    free(raw);
    free(adj);
    return p99 <= BUDGET_NS ? 0 : 2;
}

int main(void) {
    setbuf(stdout, NULL);

    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(0, &set);
    if (sched_setaffinity(0, sizeof set, &set) != 0)
        printf("LATENCY: warn: cannot pin to CPU0, numbers may jitter\n");

    uint64_t freq = tsc_frequency_hz();
    if (freq == 0) { printf("LATENCY FAIL: TSC calibration failed\n"); return 1; }
    double ghz = (double)freq / 1e9;
    uint64_t overhead = ticks_overhead();
    printf("LATENCY: TSC=%llu Hz, rdtscp pair overhead=%llu cycles\n",
           (unsigned long long)freq, (unsigned long long)overhead);

    int rc = 0;
    double p99_8, p99_63;
    if (run_case(8, overhead, ghz, &p99_8) != 0) rc = 1;
    if (run_case(63, overhead, ghz, &p99_63) != 0) rc = 1;

    /* 机器可读行，供压测脚本跨 -O0/-O2 比对、落库 */
    printf("LATENCY RESULT p99_ns_n8=%.2f p99_ns_n63=%.2f budget_ns=%.0f verdict=%s\n",
           p99_8, p99_63, BUDGET_NS, rc == 0 ? "PASS" : "FAIL");
    if (rc == 0)
        printf("LATENCY PASS: P99 within %.0f ns for both fill sizes\n", BUDGET_NS);
    return rc;
}

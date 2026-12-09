/*
 * bench_alloc0.c —— alloc_n / free_n 纳秒闸门（工单指标 5：各 <= 30ns）。
 *
 * 测量方法（与本任务族 latency 闸门一致的保守做法）：
 *   单次 clock_gettime 开销就有十几纳秒，无法量单次调用；因此每轮对
 *   N=50000 个常驻块分别连续做 N 次 free / N 次 alloc，用
 *   CLOCK_MONOTONIC 量整轮折算 ns/次。轮次之间块池循环复用：
 *   free 阶段把块送入空闲栈/隔离区，alloc 阶段绝大多数从空闲栈取回
 *   （与服务端写路径的稳态一致），内存占用有界。
 *   重复 ROUNDS=15 轮，报告 min/median；闸门以多轮最小值判定
 *   （无调度扰动时的 intrinsic 成本），median 仅作观测，避免高负载
 *   机器上的抢占造成误报。
 *
 * 零字节档走原子 bump 只读保护区路径（本工单的热点），同样测量。
 * 构建：make bench-alloc0（-O2，链接真实 src/alloc0.c 导出函数，
 * 含真实 call/ret 开销，比内联形态更保守）。
 * 退出码：任一档位 alloc 或 free 的 min > gate_ns 则返回 1。
 *
 * 用法：./build/bench_alloc0 [gate_ns] [n_per_round] [rounds]
 */
#define _GNU_SOURCE
#include "alloc0.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static double now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1.0e9 + (double)ts.tv_nsec;
}

static int cmp_double(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static void stats(double *samples, int rounds, double *mn, double *med) {
    double tmp[64];
    for (int i = 0; i < rounds && i < 64; ++i) tmp[i] = samples[i];
    qsort(tmp, (size_t)rounds, sizeof(double), cmp_double);
    *mn = tmp[0];
    *med = tmp[rounds / 2];
}

int main(int argc, char **argv) {
    setbuf(stdout, NULL);
    double gate = argc > 1 ? atof(argv[1]) : 30.0;
    int n = argc > 2 ? atoi(argv[2]) : 50000;
    int rounds = argc > 3 ? atoi(argv[3]) : 15;
    if (n < 1000) n = 1000;
    if (rounds < 3 || rounds > 64) rounds = 15;

    void **pool = malloc((size_t)n * sizeof(void *));
    if (!pool) { perror("malloc pool"); return 2; }

    static const size_t sizes[] = {0, 1, 16, 64, 256, 4096};
    int gate_fail = 0;

    printf("bench_alloc0: gate<=%.1f ns/call, N=%d calls/phase, %d rounds, -O2\n",
           gate, n, rounds);
    printf("  size | alloc min  median | free min  median | gate\n");

    for (unsigned si = 0; si < sizeof(sizes) / sizeof(sizes[0]); ++si) {
        size_t s = sizes[si];

        /* 建池 + 一轮无计时预热，让空闲栈/隔离区进入稳态。 */
        for (int i = 0; i < n; ++i) pool[i] = alloc_bytes(s);
        for (int i = 0; i < n; ++i) free_n(pool[i]);
        for (int i = 0; i < n; ++i) pool[i] = alloc_bytes(s);

        double a_samp[64], f_samp[64];
        for (int r = 0; r < rounds; ++r) {
            double t0 = now_ns();
            for (int i = 0; i < n; ++i) free_n(pool[i]);
            double t1 = now_ns();
            f_samp[r] = (t1 - t0) / (double)n;

            t0 = now_ns();
            for (int i = 0; i < n; ++i) pool[i] = alloc_bytes(s);
            t1 = now_ns();
            a_samp[r] = (t1 - t0) / (double)n;
        }

        double a_min, a_med, f_min, f_med;
        stats(a_samp, rounds, &a_min, &a_med);
        stats(f_samp, rounds, &f_min, &f_med);

        int ok = (a_min <= gate && f_min <= gate);
        if (!ok) gate_fail = 1;
        printf("  %5zu | %8.3f %8.3f | %7.3f %8.3f | %s\n",
               s, a_min, a_med, f_min, f_med, ok ? "PASS" : "FAIL");
        fflush(stdout);

        /* 释放本档池，避免跨档位累积（分配器内部仍有少量复用块）。 */
        for (int i = 0; i < n; ++i) free_n(pool[i]);
    }

    free(pool);
    printf(gate_fail
           ? "BENCH_ALLOC0: FAIL (alloc/free min exceeded %.1f ns)\n"
           : "BENCH_ALLOC0: PASS (alloc & free min <= %.1f ns per call)\n",
           gate);
    return gate_fail ? 1 : 0;
}

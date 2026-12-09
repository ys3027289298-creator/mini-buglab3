/*
 * bench_ptrmove.c —— 验收 5：单次指针移动 <= 5 纳秒。
 *
 * 测量方法（与仓库里其他 latency 闸门一致的保守做法）：
 * 单次 clock_gettime  bracketing 的开销本身就有十几纳秒，无法直接量一次
 * 移动；因此每轮在一条真正的依赖链上连续做 ITERS 次“单步移动”
 * （上一次的返回指针是下一次的输入，编译器无法消去或并行化），
 * 用单调时钟量整轮耗时，折算 ns/次。重复 ROUNDS 轮，报告 min/median。
 * 闸门以多轮最小值（无调度扰动的原语 intrinsic 成本）判定 <= 5.0ns；
 * median/p99 仅作观测，避免高负载机器上的调度抢占造成误报。
 *
 * 构建：make bench-ptrmove（-O2，链接真实 src/ptrmove.c 的导出函数，
 * 含一次真实 call/ret 开销，比内联形态更保守）。
 * 退出码：闸门不过返回 1。
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "ptrmove.h"

#define ITERS 2000000ull
#define ROUNDS 15
#define GATE_NS 5.0
#define BENCH_MAX_WIDTH 32u

static double now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1.0e9 + (double)ts.tv_nsec;
}

static int cmp_double(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static double run_round(unsigned char *buf, unsigned w, uint64_t *sink) {
    unsigned char *p = buf;
    double t0 = now_ns();
    for (unsigned long long i = 0; i < ITERS; i++) {
        p = (unsigned char *)pm_move(p, w, 1);
    }
    double t1 = now_ns();
    *sink ^= (uint64_t)(uintptr_t)p;
    return (t1 - t0) / (double)ITERS; /* ns per single move */
}

int main(void) {
    setbuf(stdout, NULL);
    /* 最大宽度 32 × 每轮 ITERS 个单步 = 64MB 地址跨度。 */
    size_t span = (size_t)ITERS * BENCH_MAX_WIDTH + 64;
    unsigned char *buf = malloc(span);
    if (!buf) {
        printf("bench: malloc %zu failed\n", span);
        return 2;
    }

    static const unsigned widths[] = {1, 2, 4, 8, 16, 32};
    int gate_fail = 0;
    uint64_t sink = 0;

    printf("ptrmove latency gate: %.1f ns/move (amortized, %llu moves/round, "
           "%d rounds, -O2 exported pm_move)\n",
           GATE_NS, (unsigned long long)ITERS, ROUNDS);

    for (size_t wi = 0; wi < sizeof(widths) / sizeof(widths[0]); wi++) {
        unsigned w = widths[wi];
        double samples[ROUNDS];
        for (int r = 0; r < ROUNDS; r++) {
            samples[r] = run_round(buf, w, &sink);
        }
        double sorted[ROUNDS];
        for (int r = 0; r < ROUNDS; r++) sorted[r] = samples[r];
        qsort(sorted, ROUNDS, sizeof(double), cmp_double);
        double mn = sorted[0];
        double median = sorted[ROUNDS / 2];
        double mx = sorted[ROUNDS - 1];
        int ok = mn <= GATE_NS;
        if (!ok) gate_fail = 1;
        printf("  width=%2u: min=%6.3f ns  median=%6.3f ns  max=%6.3f ns  "
               "gate<=%.1f -> %s\n",
               w, mn, median, mx, GATE_NS, ok ? "PASS" : "FAIL");
    }

    free(buf);
    /* sink 被打印以阻止死代码消除；值本身无意义。 */
    printf("bench sink=%llu\n", (unsigned long long)sink);

    if (gate_fail) {
        printf("PTRMOVE LATENCY: FAIL (min ns/move exceeded %.1f)\n", GATE_NS);
        return 1;
    }
    printf("PTRMOVE LATENCY: PASS (all widths min <= %.1f ns/move)\n", GATE_NS);
    return 0;
}

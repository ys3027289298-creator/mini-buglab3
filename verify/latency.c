/*
 * 验收 4：单次编码延迟分位数（要求 P99 <= 15 ns，1000 万次无错误）。
 *
 * 测量方法（两路互相印证）：
 *  A. 逐次 RDTSCP：每轮用 rdtscp 包住一次真实 put_be32（独立编译单元，
 *     阻止内联），记录周期差。另测同构空调用得到读钟基线，按均值扣除，
 *     原始分位与校正分位同时给出，不做按分位对减（基线抖动远大于被测
 *     函数本身，按分位对减会把信号抹掉）。
 *  B. 批量壁钟：1000 万次 put_be32 用 CLOCK_MONOTONIC_RAW 整体计时，
 *     得到摊薄到每次的纳秒数，不含 rdtscp 开销，与 A 交叉验证。
 *  TSC 频率用 clock_gettime 标定。正确性在同一批输入上检查。
 */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>
#include "endian.h"

#define N 10000000u

static inline uint64_t rdtscp(void) {
    unsigned a, d;
    __asm__ volatile("rdtscp" : "=a"(a), "=d"(d) :: "rcx", "memory");
    return ((uint64_t)d << 32) | a;
}

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

static uint64_t quantile(const uint64_t *a, double q) {
    size_t i = (size_t)(q * (double)N);
    if (i >= N) i = N - 1;
    return a[i];
}

static double tsc_ghz(void) {
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    uint64_t c0 = rdtscp();
    struct timespec dura = {.tv_sec = 0, .tv_nsec = 100 * 1000 * 1000};
    nanosleep(&dura, NULL);
    uint64_t c1 = rdtscp();
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double sec = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
    return (double)(c1 - c0) / sec / 1e9;
}

static double now_sec(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC_RAW, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

int main(void) {
    setbuf(stdout, NULL);
    uint64_t *cyc = malloc((size_t)N * sizeof(uint64_t));
    uint64_t *base_cyc = malloc((size_t)N * sizeof(uint64_t));
    if (!cyc || !base_cyc) return 2;

    double ghz = tsc_ghz();
    uint8_t buf[4];
    uint64_t errors = 0;
    uint32_t s = 0x9e3779b9u;

    /* 1000 万次正确性（与延迟同一批 LCG 输入，错一次即不合格） */
    for (uint32_t i = 0; i < N; i++) {
        s = s * 1103515245u + 12345u;
        put_be32(buf, s);
        if (get_be32(buf) != s) errors++;
    }

    /* 基线：同构空调用，只含两次 rdtscp 的开销 */
    uint64_t base_sum = 0;
    for (uint32_t i = 0; i < N; i++) {
        uint64_t t0 = rdtscp();
        uint64_t t1 = rdtscp();
        base_cyc[i] = t1 - t0;
        base_sum += base_cyc[i];
    }
    uint64_t base_avg = base_sum / N;

    /* A. 逐次测量：每次一个真实 put_be32 */
    s = 0x9e3779b9u;
    uint64_t sum = 0;
    for (uint32_t i = 0; i < N; i++) {
        s = s * 1103515245u + 12345u;
        uint64_t t0 = rdtscp();
        put_be32(buf, s);
        uint64_t t1 = rdtscp();
        cyc[i] = t1 - t0;
        sum += cyc[i];
    }

    /* B. 批量壁钟：不含读钟开销的摊薄单次成本 */
    s = 0x9e3779b9u;
    double w0 = now_sec();
    for (uint32_t i = 0; i < N; i++) {
        s = s * 1103515245u + 12345u;
        put_be32(buf, s);
    }
    double w1 = now_sec();
    double wall_ns = (w1 - w0) * 1e9 / (double)N;
    /* 防止 buf 被优化，同时暴露一个可观测副作用 */
    if (buf[0] == 0xff && buf[1] == 0xff && buf[2] == 0xff && buf[3] == 0xff)
        fprintf(stderr, "marker\n");

    qsort(cyc, N, sizeof(uint64_t), cmp_u64);
    qsort(base_cyc, N, sizeof(uint64_t), cmp_u64);

    const double qs[] = {0.50, 0.90, 0.95, 0.99, 0.999};
    const char *names[] = {"P50", "P90", "P95", "P99", "P99.9"};
    double ns_raw[5], ns_corr[5];
    for (int k = 0; k < 5; k++) {
        uint64_t raw = quantile(cyc, qs[k]);
        uint64_t corr = raw > base_avg ? raw - base_avg : 0;
        ns_raw[k] = (double)raw / ghz;
        ns_corr[k] = (double)corr / ghz;
    }
    double avg_corr_ns = ((double)(sum / N) - (double)base_avg) / ghz;
    double base_ns = (double)base_avg / ghz;

    const char *outpath = getenv("VERIFY_OUT");
    FILE *f = outpath ? fopen(outpath, "w") : stdout;
    if (!f) { perror("fopen"); return 2; }
    fprintf(f, "验收4 单次编码延迟分位数\n");
    fprintf(f, "迭代次数: %u (每次一次真实 put_be32, 独立编译未内联)\n", N);
    fprintf(f, "TSC 频率: %.4f GHz\n", ghz);
    fprintf(f, "读钟基线: 均值 %.3f ns/次 (P50=%.3f P99=%.3f), 校正时按均值扣除\n",
            base_ns, (double)quantile(base_cyc, 0.50) / ghz,
            (double)quantile(base_cyc, 0.99) / ghz);
    fprintf(f, "A路 逐次RDTSCP:\n");
    fprintf(f, "%-7s %12s %12s\n", "分位", "原始(ns)", "扣均值基线(ns)");
    for (int k = 0; k < 5; k++)
        fprintf(f, "%-7s %12.3f %12.3f\n", names[k], ns_raw[k], ns_corr[k]);
    fprintf(f, "%-7s %12.3f %12s\n", "max",
            (double)cyc[N - 1] / ghz,
            cyc[N - 1] > base_avg ? "(见原始列)" : "0");
    fprintf(f, "均值(扣基线): %.3f ns\n", avg_corr_ns);
    fprintf(f, "B路 批量壁钟摊薄: %.3f ns/次 (无读钟开销, 与A路交叉验证)\n", wall_ns);
    fprintf(f, "正确性错误数: %llu\n", (unsigned long long)errors);
    int pass = (ns_corr[3] <= 15.0) && (wall_ns <= 15.0) && (errors == 0);
    fprintf(f, "判定线: A路P99(扣基线)<=15ns 实际%.3f; B路摊薄<=15ns 实际%.3f; 错误=0\n",
            ns_corr[3], wall_ns);
    fprintf(f, "结论: %s\n", pass ? "PASS" : "FAIL");
    if (f != stdout) fclose(f);
    return pass ? 0 : 1;
}

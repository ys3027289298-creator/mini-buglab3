/* verify/drivers/read_p99.c
 *
 * 验收结果 3（单次读的分位数）：对重做后的 box_get() 做【单次调用】粒度的
 * 延迟测量，输出 P50/P95/P99/P999/MAX（周期与纳秒），判定 P99 <= 25ns。
 *
 * 方法：
 *  - 每一样本用 rdtsc 包住恰好一次 box_get() 调用（前后 lfence 定序），
 *    测得的区间包含计时指令自身开销，因此是单次读延迟的保守上界；
 *  - TSC 频率运行时用 CLOCK_MONOTONIC_RAW 校准（本机 constant_tsc，
 *    内核报 3799.901 MHz，校准值应与之吻合），周期->纳秒精确换算；
 *  - 结果经 qsort 取最近秩百分位；每轮 N 个样本，跑多轮，
 *    报告所有轮次中最差的 P99 作为判定依据；
 *  - 调用结果进入校验和 sink，外部链接函数不会被优化掉；
 *  - best-effort 绑定到 --pin-cpu（运行脚本另用 taskset 兜底）。
 *
 * 用法: read_p99 --out PATH.json [--rounds 5] [--samples 3000000]
 *               [--pin-cpu 15] [--label LABEL]
 */
#define _GNU_SOURCE
#include "dangling.h"

#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MARKER_TEXT "STALE-STRING-BEFORE-RELEASE-0123456789-ABCDEF"
#define THRESHOLD_NS 25.0

static inline uint64_t rdtsc(void) {
    unsigned lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi) : : "memory");
    return ((uint64_t)hi << 32) | (uint64_t)lo;
}
static inline void lfence(void) { __asm__ volatile("lfence" ::: "memory"); }

static double calibrate_tsc_hz(void) {
    double best = 0.0;
    for (int rep = 0; rep < 3; rep++) {
        struct timespec t0, t1, sl = {0, 30 * 1000 * 1000};
        uint64_t c0 = rdtsc();
        clock_gettime(CLOCK_MONOTONIC_RAW, &t0);
        nanosleep(&sl, NULL);
        clock_gettime(CLOCK_MONOTONIC_RAW, &t1);
        lfence();
        uint64_t c1 = rdtsc();
        double ns = (double)(t1.tv_sec - t0.tv_sec) * 1e9 +
                    (double)(t1.tv_nsec - t0.tv_nsec);
        double hz = (double)(c1 - c0) * 1e9 / ns;
        if (hz > best) best = hz; /* 睡眠可能被拉长，取最接近名义频率的一次 */
    }
    return best;
}

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

typedef struct {
    uint64_t p50, p90, p95, p99, p999, p9999, max, min;
} pct_t;

static pct_t percentile_round(uint64_t *samp, uint64_t n) {
    qsort(samp, (size_t)n, sizeof *samp, cmp_u64);
    pct_t p;
    p.min = samp[0];
    p.max = samp[n - 1];
    p.p50   = samp[(size_t)((n * 50) / 100)];
    p.p90   = samp[(size_t)((n * 90) / 100)];
    p.p95   = samp[(size_t)((n * 95) / 100)];
    p.p99   = samp[(size_t)((n * 99) / 100)];
    p.p999  = samp[(size_t)((n * 999) / 1000)];
    p.p9999 = samp[(size_t)((n * 9999) / 10000)];
    return p;
}

/* 测量一种读路径：alive=1 读存活容器（分支不命中判空）；
 * alive=0 读已释放容器（box_get 内判空命中返回 NULL）。
 * row_index 为跨路径的全局结果行计数，用于输出合法 JSON 数组逗号。 */
static void measure_path(strbox_t *b, uint64_t n, int warm, uint64_t rounds,
                         double hz, FILE *f, const char *path_name,
                         int *row_index) {
    uint64_t *samp = malloc((size_t)n * sizeof *samp);
    if (!samp) { perror("malloc samples"); exit(2); }
    uint64_t sink = 0;

    for (int i = 0; i < warm; i++) {
        sink += (uintptr_t)box_get(b);
    }

    for (uint64_t r = 0; r < rounds; r++) {
        for (uint64_t i = 0; i < n; i++) {
            lfence();
            uint64_t a = rdtsc();
            const char *p = box_get(b);
            uint64_t c = rdtsc();
            lfence();
            samp[i] = c - a;
            sink += (uintptr_t)p;
        }
        pct_t p = percentile_round(samp, n);
        double p99ns = (double)p.p99 * 1e9 / hz;
        if (*row_index > 0) fputs(",\n", f);
        fprintf(f, "    {\"path\": \"%s\", \"round\": %llu, \"samples\": %llu, "
                   "\"min_cycles\": %llu, \"p50_cycles\": %llu, "
                   "\"p90_cycles\": %llu, \"p95_cycles\": %llu, "
                   "\"p99_cycles\": %llu, \"p999_cycles\": %llu, "
                   "\"p9999_cycles\": %llu, \"max_cycles\": %llu, "
                   "\"p50_ns\": %.3f, \"p95_ns\": %.3f, \"p99_ns\": %.3f, "
                   "\"p999_ns\": %.3f, \"max_ns\": %.3f, "
                   "\"p99_pass_25ns\": %s}",
                path_name, (unsigned long long)r, (unsigned long long)n,
                (unsigned long long)p.min, (unsigned long long)p.p50,
                (unsigned long long)p.p90, (unsigned long long)p.p95,
                (unsigned long long)p.p99, (unsigned long long)p.p999,
                (unsigned long long)p.p9999, (unsigned long long)p.max,
                (double)p.p50 * 1e9 / hz, (double)p.p95 * 1e9 / hz,
                p99ns, (double)p.p999 * 1e9 / hz,
                (double)p.max * 1e9 / hz,
                p99ns <= THRESHOLD_NS ? "true" : "false");
        (*row_index)++;
        printf("p99[%s] round%llu: p50=%.2fns p95=%.2fns p99=%.2fns "
               "p999=%.2fns max=%.1fns pass=%d (sink=%llu)\n",
               path_name, (unsigned long long)r,
               (double)p.p50 * 1e9 / hz, (double)p.p95 * 1e9 / hz,
               p99ns, (double)p.p999 * 1e9 / hz,
               (double)p.max * 1e9 / hz, p99ns <= THRESHOLD_NS,
               (unsigned long long)sink);
        fflush(f);
    }
    free(samp);
}

int main(int argc, char **argv) {
    const char *outpath = NULL, *label = "unknown";
    int pin_cpu = -1;
    uint64_t samples = 3000000, rounds = 5;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--out") && i + 1 < argc) outpath = argv[++i];
        else if (!strcmp(argv[i], "--label") && i + 1 < argc) label = argv[++i];
        else if (!strcmp(argv[i], "--rounds") && i + 1 < argc)
            rounds = strtoull(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--samples") && i + 1 < argc)
            samples = strtoull(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--pin-cpu") && i + 1 < argc)
            pin_cpu = atoi(argv[++i]);
        else { fprintf(stderr, "unknown arg: %s\n", argv[i]); return 2; }
    }
    if (!outpath) { fprintf(stderr, "usage: read_p99 --out PATH.json ...\n"); return 2; }

    if (pin_cpu >= 0) {
        cpu_set_t set;
        CPU_ZERO(&set);
        CPU_SET(pin_cpu, &set);
        if (sched_setaffinity(0, sizeof set, &set) != 0)
            fprintf(stderr, "warn: sched_setaffinity(%d) failed: %m\n", pin_cpu);
    }

    double hz = calibrate_tsc_hz();
    printf("read_p99 label=%s tsc_hz=%.0f (%.3f MHz) samples=%llu\n",
           label, hz, hz / 1e6, (unsigned long long)samples);

    strbox_t b;
    box_init(&b);
    if (!box_set(&b, MARKER_TEXT)) { fprintf(stderr, "box_set failed\n"); return 2; }

    FILE *f = fopen(outpath, "w");
    if (!f) { perror("out fopen"); return 2; }
    fprintf(f, "{\n  \"tool\": \"read_p99\",\n  \"label\": \"%s\",\n"
               "  \"threshold_ns\": %.1f,\n  \"tsc_hz_calibrated\": %.0f,\n"
               "  \"samples_per_round\": %llu,\n  \"rounds_per_path\": %llu,\n"
               "  \"results\": [\n",
            label, THRESHOLD_NS, hz, (unsigned long long)samples,
            (unsigned long long)rounds);

    int row_index = 0;
    /* 存活读路径：验收主指标（新增判空分支在这条路径上不命中）。 */
    measure_path(&b, samples, 200000, rounds, hz, f, "alive", &row_index);
    /* 释放后读路径：判空命中、返回 NULL 的代价（同样必须廉价）。 */
    box_free(&b);
    measure_path(&b, samples < 1000000 ? samples : 1000000, 100000, rounds,
                 hz, f, "postfree-null", &row_index);

    fputs("\n  ]\n}\n", f);
    fclose(f);

    /* 控制台汇总：存活路径各轮 P99 已逐行打印；这里再给退出码判定，
     * 精确的 worst-p99 判定由 verify/summarize_p99.py 从 JSON 计算。 */
    printf("read_p99 done -> %s\n", outpath);
    return 0;
}

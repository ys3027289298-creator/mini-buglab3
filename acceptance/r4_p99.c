/*
 * 验收 R4：单次格式化的分位数（硬线 P99 <= 6000 ns）。
 * 用真实样本语料循环作为输入分布，对“一次 row_format 调用”单独计时
 * （clock_gettime(CLOCK_MONOTONIC) 只包住函数调用），预热后测量
 * R4_ITERS（默认 2,000,000）次，输出 P50/P95/P99/P999/Max/均值。
 * 编译优化级别由构建脚本决定（官方结果用与 Makefile 一致的 -g 无 -O；
 * 另出 -O2 对照）。
 * 用法: r4_p99 [iters] [cap]
 * 退出码: 0=P99 <= 6000ns; 1=越线。
 */
#define _POSIX_C_SOURCE 200809L
#include "sprintf2.h"
#include "acc.h"

#define LIMIT_NS 6000.0

static volatile long long g_sink; /* 防止调用被优化掉 */

int main(int argc, char **argv) {
    setbuf(stdout, NULL);
    const char *path = "acceptance/samples/real_rows.tsv";
    int iters = argc > 1 ? atoi(argv[1]) : 2000000;
    size_t cap = argc > 2 ? (size_t)atoi(argv[2]) : 256;

    acc_sample_t *samples = NULL;
    int ns = acc_load_tsv(path, &samples);
    if (ns < 0) {
        /* 允许从 acceptance/build 目录运行时回退到仓库相对路径 */
        ns = acc_load_tsv("../samples/real_rows.tsv", &samples);
    }
    if (ns <= 0) return 2;

    row_t *rows = malloc((size_t)ns * sizeof(*rows));
    for (int i = 0; i < ns; ++i)
        rows[i] = (row_t){samples[i].id, samples[i].name, samples[i].score};

    char *buf = malloc(cap);
    double *dt = malloc((size_t)iters * sizeof(*dt));

    /* 预热：覆盖所有样本与指令/缓存状态。 */
    for (int i = 0; i < 200000; ++i) {
        int r = row_format(&rows[i % ns], buf, cap);
        g_sink += r;
    }

    for (int i = 0; i < iters; ++i) {
        const row_t *r = &rows[i % ns];
        double t0 = acc_now_ns();
        int n = row_format(r, buf, cap);
        double t1 = acc_now_ns();
        dt[i] = t1 - t0;
        g_sink += n;
    }

    double p50, p95, p99, p999, mx, mean;
    acc_quantiles(dt, iters, &p50, &p95, &p99, &p999, &mx, &mean);

    int gate = p99 <= LIMIT_NS;
    printf("R4 config: iters=%d samples=%d cap=%zu sink=%lld\n",
           iters, ns, cap, (long long)g_sink);
    printf("R4 quantiles (ns): p50=%.1f p90=%.1f p95=%.1f p99=%.1f p999=%.1f max=%.1f mean=%.1f\n",
           p50, dt[(int)(iters * 0.90)], p95, p99, p999, mx, mean);
    printf("R4_SUMMARY iters=%d cap=%zu p50_ns=%.1f p95_ns=%.1f p99_ns=%.1f p999_ns=%.1f max_ns=%.1f mean_ns=%.1f limit_ns=%.0f gate=%s\n",
           iters, cap, p50, p95, p99, p999, mx, mean, LIMIT_NS, gate ? "PASS" : "FAIL");
    printf("RESULT %s (R4 single-format P99 <= 6us)\n", gate ? "PASS" : "FAIL");

    free(dt); free(buf); free(rows); free(samples);
    return gate ? 0 : 1;
}

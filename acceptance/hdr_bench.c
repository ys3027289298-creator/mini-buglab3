/*
 * hdr_bench.c —— 数据集 4：一千万次 hdr8_pack 的延迟分位数。
 *
 * 两种测量：
 *   1) per_call_instrumented：每次拼装前后各取一次 CLOCK_MONOTONIC，
 *      记录 N 个（默认 10,000,000）单次延迟样本（含计时器本身开销），
 *      排序后给 min/p1/p5/p50/p90/p95/p99/p999/p9999/max/mean。
 *      验收阈值：P99 <= 20 ms（20,000,000 ns）。
 *   2) batch_tight_loop：不逐次计时，5 轮每轮 N 次紧循环拼装，给总耗时
 *      与均摊 ns/次 —— 这才是显式位移编解码本身的成本，用于对照
 *      “单次拼装允许到 20 ns”的预算。
 *
 * 用法：hdr_bench <output.json> [n_calls]
 * 退出码：0 两项检查都通过；1 否则。
 */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>

#include "bitfield.h"

#ifndef HDR8_BENCH_N_DEFAULT
#define HDR8_BENCH_N_DEFAULT 10000000u
#endif

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a;
    uint64_t y = *(const uint64_t *)b;
    if (x < y) return -1;
    if (x > y) return 1;
    return 0;
}

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

/* 最近秩分位数：q 为 0..100；样本已升序。 */
static uint64_t percentile(const uint64_t *sorted, size_t n, double q) {
    if (n == 0) return 0;
    size_t rank = (size_t)(q * (double)n / 100.0);
    if (rank == 0) rank = 1;
    if (rank > n) rank = n;
    return sorted[rank - 1];
}

int main(int argc, char **argv) {
    const char *out_path = (argc > 1) ? argv[1] : "dataset4.json";
    unsigned long n = (argc > 2) ? strtoul(argv[2], NULL, 10)
                                 : HDR8_BENCH_N_DEFAULT;
    if (n < 1000) {
        fprintf(stderr, "bench: n too small\n");
        return 2;
    }

    uint64_t *samples = (uint64_t *)malloc((size_t)n * sizeof(uint64_t));
    if (!samples) {
        fprintf(stderr, "bench: out of memory for %lu samples\n", n);
        return 2;
    }

    /* 预热：覆盖所有输入组合，稳定指令/分支预测 */
    volatile uint64_t sink = 0;
    for (unsigned long i = 0; i < 200000u; ++i) {
        uint8_t b = 0;
        unsigned ver = (unsigned)(i & 0xFul);
        unsigned type = (unsigned)((i >> 4) & 0xFul);
        hdr8_status_t st = hdr8_pack(ver, type, &b);
        sink += (uint64_t)b + (uint64_t)st;
    }

    /* ---- 逐次计时采样 ---- */
    uint64_t sum = 0;
    for (unsigned long i = 0; i < n; ++i) {
        unsigned ver = (unsigned)(i & 0xFul);
        unsigned type = (unsigned)((i >> 4) & 0xFul);
        uint8_t b = 0;
        uint64_t t0 = now_ns();
        hdr8_status_t st = hdr8_pack(ver, type, &b);
        uint64_t t1 = now_ns();
        uint64_t dt = t1 - t0;
        samples[i] = dt;
        sum += dt;
        sink += (uint64_t)b + (uint64_t)st;
    }

    qsort(samples, (size_t)n, sizeof(uint64_t), cmp_u64);

    uint64_t p1   = percentile(samples, (size_t)n, 1.0);
    uint64_t p5   = percentile(samples, (size_t)n, 5.0);
    uint64_t p50  = percentile(samples, (size_t)n, 50.0);
    uint64_t p90  = percentile(samples, (size_t)n, 90.0);
    uint64_t p95  = percentile(samples, (size_t)n, 95.0);
    uint64_t p99  = percentile(samples, (size_t)n, 99.0);
    uint64_t p999 = percentile(samples, (size_t)n, 99.9);
    uint64_t p9999 = percentile(samples, (size_t)n, 99.99);
    uint64_t mn = samples[0];
    uint64_t mx = samples[n - 1];
    double mean_ns = (double)sum / (double)n;

    /* ---- 紧循环批量计时（不逐次插桩），5 轮 ---- */
    enum { ROUNDS = 5 };
    uint64_t round_ns[ROUNDS];
    double ns_per_call[ROUNDS];
    for (int r = 0; r < ROUNDS; ++r) {
        uint64_t t0 = now_ns();
        for (unsigned long i = 0; i < n; ++i) {
            uint8_t b = 0;
            unsigned ver = (unsigned)(i & 0xFul);
            unsigned type = (unsigned)((i >> 4) & 0xFul);
            hdr8_status_t st = hdr8_pack(ver, type, &b);
            sink += (uint64_t)b + (uint64_t)st;
        }
        uint64_t t1 = now_ns();
        round_ns[r] = t1 - t0;
        ns_per_call[r] = (double)round_ns[r] / (double)n;
    }
    double best_ns_per_call = ns_per_call[0];
    for (int r = 1; r < ROUNDS; ++r) {
        if (ns_per_call[r] < best_ns_per_call) best_ns_per_call = ns_per_call[r];
    }
    double median_ns_per_call;
    {
        double tmp[ROUNDS];
        for (int r = 0; r < ROUNDS; ++r) tmp[r] = ns_per_call[r];
        for (int i = 0; i < ROUNDS; ++i)
            for (int j = i + 1; j < ROUNDS; ++j)
                if (tmp[j] < tmp[i]) { double x = tmp[i]; tmp[i] = tmp[j]; tmp[j] = x; }
        median_ns_per_call = tmp[ROUNDS / 2];
    }

    const uint64_t p99_limit_ns = 20000000ull; /* 20 ms */
    const double single_call_budget_ns = 20.0;
    int p99_pass = (p99 <= p99_limit_ns);
    int budget_pass = (best_ns_per_call <= single_call_budget_ns);

    FILE *f = fopen(out_path, "w");
    if (!f) {
        perror("open benchmark output");
        free(samples);
        return 2;
    }

    time_t now = time(NULL);
    char tbuf[32];
    struct tm tmv;
    gmtime_r(&now, &tmv);
    strftime(tbuf, sizeof(tbuf), "%Y-%m-%dT%H:%M:%SZ", &tmv);

    fprintf(f,
        "{\n"
        "  \"dataset\": \"dataset4_bench_10m_quantiles\",\n"
        "  \"tool\": \"acceptance/hdr_bench.c\",\n"
        "  \"n_calls\": %lu,\n"
        "  \"timestamp_utc\": \"%s\",\n"
        "  \"measurement\": {\n"
        "    \"per_call_timer\": \"clock_gettime(CLOCK_MONOTONIC) around each call; samples include timer overhead\",\n"
        "    \"timer_overhead_note\": \"two vDSO clock_gettime calls are included in each sample\",\n"
        "    \"min_ns\": %llu,\n"
        "    \"p1_ns\": %llu,\n"
        "    \"p5_ns\": %llu,\n"
        "    \"p50_ns\": %llu,\n"
        "    \"p90_ns\": %llu,\n"
        "    \"p95_ns\": %llu,\n"
        "    \"p99_ns\": %llu,\n"
        "    \"p999_ns\": %llu,\n"
        "    \"p9999_ns\": %llu,\n"
        "    \"max_ns\": %llu,\n"
        "    \"mean_ns\": %.3f\n"
        "  },\n"
        "  \"batch_tight_loop\": {\n"
        "    \"rounds\": %d,\n"
        "    \"round_total_ns\": [",
        n, tbuf,
        (unsigned long long)mn, (unsigned long long)p1,
        (unsigned long long)p5, (unsigned long long)p50,
        (unsigned long long)p90, (unsigned long long)p95,
        (unsigned long long)p99, (unsigned long long)p999,
        (unsigned long long)p9999, (unsigned long long)mx, mean_ns,
        ROUNDS);
    for (int r = 0; r < ROUNDS; ++r) {
        fprintf(f, "%s%llu", r ? ", " : "", (unsigned long long)round_ns[r]);
    }
    fprintf(f, "],\n    \"ns_per_call\": [");
    for (int r = 0; r < ROUNDS; ++r) {
        fprintf(f, "%s%.3f", r ? ", " : "", ns_per_call[r]);
    }
    fprintf(f, "],\n"
               "    \"best_ns_per_call\": %.3f,\n"
               "    \"median_ns_per_call\": %.3f\n"
               "  },\n"
               "  \"limits\": {\n"
               "    \"p99_max_ns\": %llu,\n"
               "    \"p99_max_ms\": 20.0,\n"
               "    \"single_call_budget_ns\": 20.0\n"
               "  },\n"
               "  \"checks\": {\n"
               "    \"p99_le_20ms\": %s,\n"
               "    \"best_batch_ns_per_call_le_20ns\": %s\n"
               "  },\n"
               "  \"sink_checksum\": %llu\n"
               "}\n",
        best_ns_per_call, median_ns_per_call,
        (unsigned long long)p99_limit_ns,
        p99_pass ? "true" : "false",
        budget_pass ? "true" : "false",
        (unsigned long long)sink);
    fclose(f);

    printf("bench: n=%lu p50=%llu ns p99=%llu ns (limit %llu) p99_pass=%d; "
           "batch best=%.3f ns/call budget_pass=%d; sink=%llu\n",
           n, (unsigned long long)p50, (unsigned long long)p99,
           (unsigned long long)p99_limit_ns, p99_pass,
           best_ns_per_call, budget_pass, (unsigned long long)sink);

    free(samples);
    return (p99_pass && budget_pass) ? 0 : 1;
}

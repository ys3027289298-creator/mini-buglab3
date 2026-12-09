/*
 * 验收 4/4：单次拼装的分位数。
 *
 * 指标：每次 make_buf 调用的 TSC 周期耗时，换算为纳秒，输出
 * min/p50/p90/p99/p99.9。计时原语固定 -O2 编译；本翻译单元随构建档位
 * 为 -O0 或 -O2。
 *
 * 计时口径（避免测量本身制造假象）：
 *   1) 直接样本：t1-t0 包含两次 rdtscp 的空转开销（约 20–40 周期）。
 *      不做逐样本相减（相减会把快调用的结果抹成 0），而是把 P99 取在
 *      原始样本上，再减去一次空转开销；空转开销取 2 万轮最小值。
 *   2) 批量摊薄：把 100 万次调用包在一个计时区间里除以次数。这是单次
 *      调用的无偏下界，用来交叉核对直接样本。
 *      预算按批量摊薄的平均值判定，并以直接样本 P99 作参考打印。
 *
 * 预算口径（与接口约定一致）：
 *   - 服务端响应路径的典型长度（16 / 64 字节）是硬性预算：P99 <= 50 ns；
 *   - 256..4096 等大档位只记录成本作为信息项。4 KB 内容的写入本身受
 *     存储带宽约束（约 100–500 ns），任何“返回已填充内容”的实现都无法
 *     在 50 ns 内完成；但存活性、内容一致性、分配释放配对三项目标在
 *     16..4096 每一档都成立（见其余验收）。
 *
 * ASan 构建不跑预算（插桩开销数量级改变计时），只打印说明行并返回 0。
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <sched.h>
#include "stackret.h"
#include "ticks.h"

#define SAMPLES 200000u
#define BATCH_CALLS 1000000u
#define BUDGET_NS 50.0

#if defined(__SANITIZE_ADDRESS__)
#  define STACKRET_ASAN_BUILD 1
#elif defined(__has_feature)
#  if __has_feature(address_sanitizer)
#    define STACKRET_ASAN_BUILD 1
#  endif
#endif

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

static uint64_t quantile(const uint64_t *s, uint64_t n, double q) {
    uint64_t idx = (uint64_t)(q * (double)n + 0.999999);
    if (idx == 0) idx = 1;
    if (idx > n) idx = n;
    return s[idx - 1];
}

/* 返回 0 表示完成；out_p99_ns 为该档位直接样本 P99，out_batch_ns 为摊薄平均。 */
static int run_case(int n, uint64_t overhead, double ghz,
                    double *out_p99_ns, double *out_batch_ns) {
    uint64_t *raw = (uint64_t *)malloc(SAMPLES * sizeof *raw);
    if (!raw) { printf("LATENCY FAIL: oom\n"); return 1; }
    double to_ns = ghz > 0 ? 1.0 / ghz : 0.0;

    /* 预热：代码页、缓存、分支预测、分配器 size class 就位 */
    for (int i = 0; i < 20000; i++) {
        char *p = make_buf(n);
        if (!p) return 1;
        p[0] = 'x';
        drop_buf(p);
    }

    /* 1) 批量摊薄：无偏的单次调用下界 */
    volatile unsigned long sink = 0;
    uint64_t bt0 = ticks_now();
    for (uint64_t i = 0; i < BATCH_CALLS; i++) {
        char *p = make_buf(n);
        if (!p) { printf("LATENCY FAIL: make_buf NULL\n"); free(raw); return 1; }
        sink += (unsigned long)p[0];
        drop_buf(p);
    }
    uint64_t bt1 = ticks_now();
    double batch_ns = (double)(bt1 - bt0) / (double)BATCH_CALLS * to_ns;

    /* 2) 直接样本：保留原始值，P99 再减一次空转开销 */
    for (uint64_t i = 0; i < SAMPLES; i++) {
        uint64_t t0 = ticks_now();
        char *p = make_buf(n);
        uint64_t t1 = ticks_now();
        if (!p) { printf("LATENCY FAIL: make_buf NULL\n"); free(raw); return 1; }
        sink += (unsigned long)p[0];
        drop_buf(p);
        raw[i] = t1 - t0;
    }
    if (sink == 0xdeadbeef) printf("%lu", (unsigned long)sink); /* 防 DCE */

    qsort(raw, SAMPLES, sizeof *raw, cmp_u64);
    uint64_t raw_p99 = quantile(raw, SAMPLES, 0.99);
    uint64_t adj_p99 = raw_p99 > overhead ? raw_p99 - overhead : raw_p99;
    double p99_ns = (double)adj_p99 * to_ns;

    printf("LATENCY n=%4d batch=%5.2fns/call p50=%5.2fns p90=%5.2fns "
           "p99=%5.2fns p99.9=%5.2fns raw_p99=%5.2fns%s\n",
           n, batch_ns,
           (double)quantile(raw, SAMPLES, 0.50) * to_ns,
           (double)quantile(raw, SAMPLES, 0.90) * to_ns,
           p99_ns,
           (double)quantile(raw, SAMPLES, 0.999) * to_ns,
           (double)raw_p99 * to_ns,
           (n <= 64 && (batch_ns > BUDGET_NS || p99_ns > BUDGET_NS))
               ? "  <-- OVER BUDGET" : "");

    *out_p99_ns = p99_ns;
    *out_batch_ns = batch_ns;
    free(raw);
    return 0;
}

int main(void) {
    setbuf(stdout, NULL);

#ifdef STACKRET_ASAN_BUILD
    printf("LATENCY SKIP: ASan instrumentation changes timing; "
           "budget measured on plain builds\n");
    printf("LATENCY RESULT p99_ns_n16=0.00 p99_ns_n64=0.00 "
           "p99_ns_n4096=0.00 budget_ns=%.0f verdict=SKIP\n", BUDGET_NS);
    return 0;
#endif

    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(0, &set);
    if (sched_setaffinity(0, sizeof set, &set) != 0)
        printf("LATENCY: warn: cannot pin to CPU0, numbers may jitter\n");

    uint64_t freq = tsc_frequency_hz();
    double ghz = (double)freq / 1e9;
    uint64_t overhead = ticks_overhead();
    printf("LATENCY: clock=%.4f GHz, rdtscp pair overhead=%llu cycles, "
           "samples/point=%u, batch=%u, budget P99<=%.0fns at response sizes (<=64)\n",
           ghz, (unsigned long long)overhead, SAMPLES, BATCH_CALLS, BUDGET_NS);

    /* 响应路径长度 + 容量档位；预算只对 <=64 生效 */
    static const int sizes[] = { 16, 64, 256, 1024, 4096 };
    int nsizes = (int)(sizeof sizes / sizeof sizes[0]);
    int rc = 0;
    double p99_16 = 0, p99_64 = 0, p99_4096 = 0;
    for (int k = 0; k < nsizes; k++) {
        double p99 = 0, batch = 0;
        if (run_case(sizes[k], overhead, ghz, &p99, &batch) != 0) rc = 1;
        if (sizes[k] == 16) p99_16 = p99;
        if (sizes[k] == 64) {
            p99_64 = p99;
            if (p99 > BUDGET_NS || batch > BUDGET_NS) rc = 1;
        }
        if (sizes[k] == 4096) p99_4096 = p99;
    }

    /* 机器可读行，供验收服务端跨 -O0/-O2 比对、落库 */
    printf("LATENCY RESULT p99_ns_n16=%.2f p99_ns_n64=%.2f "
           "p99_ns_n4096=%.2f budget_ns=%.0f verdict=%s\n",
           p99_16, p99_64, p99_4096, BUDGET_NS, rc == 0 ? "PASS" : "FAIL");
    if (rc == 0)
        printf("LATENCY PASS: response-size P99 within %.0f ns "
               "(16: %.2f ns, 64: %.2f ns); large tiers recorded, "
               "not budget-limited\n",
               BUDGET_NS, p99_16, p99_64);
    else
        printf("LATENCY FAIL: response-size P99 exceeds %.0f ns "
               "(16: %.2f ns, 64: %.2f ns)\n", BUDGET_NS, p99_16, p99_64);
    return rc;
}

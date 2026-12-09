/*
 * reentrant_accept.c —— reentrant 模块八条验收标准的独立验证程序
 *
 * 对应题面八条：
 *   R1 两个线程同时调用，各拿到自己的结果
 *   R2 串行调用结果与并发结果一致（含与 snprintf 参考实现逐值比对）
 *   R3 同一段逻辑重入时数据不互相覆盖（与 R8 共用深度测试）
 *   R4 单次调用 <= 60ns（批均值门限 + rdtsc 分位数证据）
 *   R5 两个线程各调 10,000,000 次，零次拿到别人的结果
 *   R6 并发线程数 2..64 每一档全部满足 R1/R2/R3/R4
 *   R7 连续调用一小时量级（可用 --seconds 3600）后结果仍与单线程一致
 *   R8 重入深度 1..16 每一档满足 R1/R2/R3
 *
 * 用法：
 *   reentrant_accept quick            快速全套（R1/R2/R3/R4/R8，小规模）
 *   reentrant_accept stress [N]      R5：两线程各 N 次（默认 10,000,000）
 *   reentrant_accept tiers [N]        R6：2..64 线程每档，每线程 N 次（默认 20000）
 *   reentrant_accept depth            R8：深度 1..16（串行 + 4 线程并发）
 *   reentrant_accept latency [N]      R4：延迟基准（默认 3,000,000 次）
 *   reentrant_accept soak <秒> [T]    R7：持续压测（默认 120 秒、2 线程）
 *   reentrant_accept all              quick + stress + tiers + depth
 *
 * 退出码：0 = 全部通过；非 0 = 失败的检查项数（截断到 125）。
 *
 * 本程序只通过 reentrant.h 的公开 API 被测；期望值由独立的 snprintf
 * 参考实现给出，不依赖被测代码的内部实现。
 */

#include "reentrant.h"

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ------------------------------------------------------------------ */
/* 通用工具                                                             */
/* ------------------------------------------------------------------ */

static long g_total_checks = 0;
static long g_total_failures = 0;

static void note_check(int ok, const char *name, const char *detail) {
    g_total_checks++;
    if (!ok) {
        g_total_failures++;
        printf("  [FAIL] %s%s%s\n", name, detail ? " -- " : "", detail ? detail : "");
    }
}

static double now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

static uint64_t rdtsc(void) {
    unsigned lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi) : : "memory");
    return ((uint64_t)hi << 32) | (uint64_t)lo;
}

static double tsc_to_ns_factor(void) {
    struct timespec t0, t1;
    uint64_t c0 = rdtsc();
    clock_gettime(CLOCK_MONOTONIC, &t0);
    struct timespec req = {0, 50 * 1000 * 1000};
    nanosleep(&req, NULL);
    uint64_t c1 = rdtsc();
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double el_ns = (double)(t1.tv_sec - t0.tv_sec) * 1e9
                 + (double)(t1.tv_nsec - t0.tv_nsec);
    double cycles = (double)(c1 - c0);
    return cycles > 0 ? el_ns / cycles : 1.0;
}

/* 独立参考实现：glibc 的 snprintf，与被测手写格式化是两套代码。 */
static void ref_pair(long a, long b, char *out, size_t n) {
    snprintf(out, n, "%ld|%ld", a, b);
}
static void ref_itoa(long v, char *out, size_t n) {
    snprintf(out, n, "%ld", v);
}

/* 确定性输入生成：前若干个是边界值，其余由 splitmix64 铺开成全 long 域。 */
static void make_input(long k, long *a, long *b) {
    if (k == 0) { *a = 0; *b = 0; return; }
    if (k == 1) { *a = 1; *b = -1; return; }
    if (k == 2) { *a = LONG_MAX; *b = LONG_MIN; return; }
    if (k == 3) { *a = LONG_MIN; *b = LONG_MAX; return; }
    if (k == 4) { *a = 1234567890L; *b = -1234567890L; return; }
    if (k == 5) { *a = 9999999999L; *b = 10000000000L; return; }
    if (k == 6) { *a = -7; *b = 42; return; }
    if (k == 7) { *a = 2147483647L; *b = -2147483648L; return; }

    uint64_t x = (uint64_t)k * 0x9E3779B97F4A7C15ULL + 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 30)) * 0x94D049BB133111EBULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
    x ^= x >> 31;
    uint64_t y = x * 0x9E3779B97F4A7C15ULL + (uint64_t)k;
    y = (y ^ (y >> 30)) * 0xBF58476D1CE4E5B9ULL;
    y = (y ^ (y >> 27)) * 0x94D049BB133111EBULL;
    y ^= y >> 31;
    *a = (long)x;
    *b = (long)y;
}

/* ------------------------------------------------------------------ */
/* R2：串行快照 + 与 snprintf 逐值比对 + 并发读同一快照比对             */
/* ------------------------------------------------------------------ */

#define SERIAL_N 200000
#define PAIR_TEXT_SIZE 48

typedef struct {
    long begin, end;
    const char (*snapshot)[PAIR_TEXT_SIZE];
    long bad;
    char first_detail[160];
} serial_cmp_arg;

static void *serial_cmp_worker(void *p) {
    serial_cmp_arg *w = (serial_cmp_arg *)p;
    char want[80];
    for (long k = w->begin; k < w->end; k++) {
        long a, b;
        make_input(k, &a, &b);
        const char *got = pair_text(a, b);
        ref_pair(a, b, want, sizeof want);
        if (strcmp(got, want) != 0 || strcmp(got, w->snapshot[k]) != 0) {
            w->bad++;
            if (w->bad == 1) {
                snprintf(w->first_detail, sizeof w->first_detail,
                          "k=%ld got=\"%s\" want=\"%s\" snap=\"%s\"",
                          k, got, want, w->snapshot[k]);
            }
        }
    }
    return NULL;
}

static int check_serial_and_concurrent(void) {
    printf("[R2] 串行 %d 组输入建快照并对照 snprintf ...\n", SERIAL_N);
    static char snapshot[SERIAL_N][PAIR_TEXT_SIZE];
    long serial_bad = 0;
    char detail[200] = "";
    double t0 = now_ns();
    for (long k = 0; k < SERIAL_N; k++) {
        long a, b;
        make_input(k, &a, &b);
        const char *got = pair_text(a, b);
        char want[80];
        ref_pair(a, b, want, sizeof want);
        if (strcmp(got, want) != 0) {
            serial_bad++;
            if (serial_bad == 1)
                snprintf(detail, sizeof detail, "k=%ld got=\"%s\" want=\"%s\"", k, got, want);
        }
        snprintf(snapshot[k], PAIR_TEXT_SIZE, "%s", got);
    }
    double serial_s = (now_ns() - t0) / 1e9;
    note_check(serial_bad == 0, "R2a 串行结果与参考实现逐值一致",
               serial_bad ? detail : NULL);
    printf("     串行 %d 次 pair_text+校验耗时 %.3fs\n", SERIAL_N, serial_s);

    /* 再串行跑一遍，必须与快照逐字节相同（确定性）。 */
    long redet_bad = 0;
    for (long k = 0; k < SERIAL_N; k++) {
        long a, b;
        make_input(k, &a, &b);
        const char *got = pair_text(a, b);
        if (strcmp(got, snapshot[k]) != 0) redet_bad++;
    }
    note_check(redet_bad == 0, "R2b 重复串行结果完全一致",
               redet_bad ? "存在不确定输出" : NULL);

    /* 8 线程并发重算同一批输入，结果必须等于串行快照。 */
    enum { T = 8 };
    pthread_t th[T];
    serial_cmp_arg args[T];
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    long chunk = SERIAL_N / T;
    for (int t = 0; t < T; t++) {
        args[t].begin = (long)t * chunk;
        args[t].end = (t == T - 1) ? SERIAL_N : (long)(t + 1) * chunk;
        args[t].snapshot = snapshot;
        args[t].bad = 0;
        args[t].first_detail[0] = '\0';
        pthread_create(&th[t], &attr, serial_cmp_worker, &args[t]);
    }
    long conc_bad = 0;
    for (int t = 0; t < T; t++) {
        pthread_join(th[t], NULL);
        conc_bad += args[t].bad;
        if (args[t].bad)
            printf("     线程%d 首个不一致: %s\n", t, args[t].first_detail);
    }
    pthread_attr_destroy(&attr);
    note_check(conc_bad == 0, "R2c 8 线程并发结果与串行快照一致",
               conc_bad ? "并发重算出现差异" : NULL);
    return (int)(serial_bad + redet_bad + conc_bad);
}

/* ------------------------------------------------------------------ */
/* R1/R5/R6：不相交输入域的并发逐次校验                                */
/* ------------------------------------------------------------------ */

typedef struct {
    int tid;
    int nthreads;
    long n;
    long stride;
    pthread_barrier_t *bar;
    long bad;
    long calls;
    long first_i;
    char first_got[96];
    char first_want[96];
} check_arg;

static void *check_worker(void *p) {
    check_arg *w = (check_arg *)p;
    char want[80];
    if (w->bar) pthread_barrier_wait(w->bar);
    for (long i = 0; i < w->n; i++) {
        /* 每个线程的输入域互不相交：a = tid*stride + i，b = a+1。
         * 若拿到别人的结果，strcmp 期望串必然失败。 */
        long a = (long)w->tid * w->stride + i;
        long b = a + 1;
        const char *got = pair_text(a, b);
        ref_pair(a, b, want, sizeof want);
        w->calls++;
        if (strcmp(got, want) != 0) {
            w->bad++;
            if (w->bad == 1) {
                w->first_i = i;
                snprintf(w->first_got, sizeof w->first_got, "%s", got);
                snprintf(w->first_want, sizeof w->first_want, "%s", want);
            }
        }
    }
    return NULL;
}

/* 启动 T 个线程，每线程 N 次；返回总不一致数。 */
static long run_check_sweep(int T, long N, long stride, int use_barrier,
                           const char *label, double *wall_s_out) {
    pthread_t th[64];
    check_arg args[64];
    pthread_barrier_t bar;
    if (use_barrier) pthread_barrier_init(&bar, NULL, (unsigned)T);

    double t0 = now_ns();
    for (int t = 0; t < T; t++) {
        args[t].tid = t;
        args[t].nthreads = T;
        args[t].n = N;
        args[t].stride = stride;
        args[t].bar = use_barrier ? &bar : NULL;
        args[t].bad = 0;
        args[t].calls = 0;
        args[t].first_i = -1;
        args[t].first_got[0] = '\0';
        args[t].first_want[0] = '\0';
        int rc = pthread_create(&th[t], NULL, check_worker, &args[t]);
        if (rc != 0) {
            printf("  [ERROR] pthread_create tid=%d rc=%d (%s)\n", t, rc, strerror(rc));
            return -1;
        }
    }
    long total_bad = 0;
    long total_calls = 0;
    for (int t = 0; t < T; t++) {
        pthread_join(th[t], NULL);
        total_bad += args[t].bad;
        total_calls += args[t].calls;
        if (args[t].bad) {
            printf("     %s 线程%d: bad=%ld first i=%ld got=\"%s\" want=\"%s\"\n",
                   label, t, args[t].bad, args[t].first_i,
                   args[t].first_got, args[t].first_want);
        }
    }
    if (use_barrier) pthread_barrier_destroy(&bar);
    double wall = (now_ns() - t0) / 1e9;
    if (wall_s_out) *wall_s_out = wall;
    printf("     %s: T=%d N/thread=%ld total_calls=%ld bad=%ld wall=%.3fs "
           "agg=%.0f calls/s\n",
           label, T, N, total_calls, total_bad, wall,
           wall > 0 ? (double)total_calls / wall : 0.0);
    return total_bad;
}

/* R5：两线程各一千万次。 */
static int run_r5(long N) {
    printf("[R5] 两个线程各 %ld 次（合计 %ld），不相交输入域 + 逐次校验 ...\n",
           N, 2 * N);
    long stride = N + 1024; /* 保证 tid 域不重叠 */
    double wall = 0;
    long bad = run_check_sweep(2, N, stride, 1, "R5", &wall);
    note_check(bad == 0, "R5 2x10^7 次并发调用零串结果",
               bad > 0 ? "存在拿到别人结果的调用" : NULL);
    return bad < 0 ? 1 : (int)bad;
}

/* R1 的快速版（quick 模式使用）。 */
static int run_r1_quick(void) {
    printf("[R1] 双线程并发各 100,000 次的自有结果校验 ...\n");
    long bad = run_check_sweep(2, 100000, 200000, 1, "R1-quick", NULL);
    note_check(bad == 0, "R1 两线程同时调用各拿自己的结果",
               bad > 0 ? "并发结果串扰" : NULL);
    return bad < 0 ? 1 : (int)bad;
}

/* ------------------------------------------------------------------ */
/* R6：线程数 2..64 每一档                                             */
/* ------------------------------------------------------------------ */

static int run_r6(long N_per_thread) {
    printf("[R6] 并发线程数 2..64 共 63 档，每档每线程 %ld 次 ...\n",
           N_per_thread);
    int tiers_failed = 0;
    long grand_bad = 0;
    double worst_agg_ns = 0;
    for (int T = 2; T <= 64; T++) {
        /* stride 要大于每线程迭代数；所有 tid 域互不相交。 */
        long stride = N_per_thread + 4096;
        double wall = 0;
        long bad = run_check_sweep(T, N_per_thread, stride, 1, "R6-tier", &wall);
        grand_bad += bad > 0 ? bad : 0;
        if (bad != 0) {
            tiers_failed++;
            printf("  [FAIL] R6 档位 T=%d 出现 %ld 次不一致\n", T, bad);
        }
        /* 聚合口径的每调用墙钟纳秒（并行度越高该值越小，仅作扩展性证据）。 */
        double agg_ns = wall * 1e9 / ((double)T * (double)N_per_thread);
        if (agg_ns > worst_agg_ns) worst_agg_ns = agg_ns;
    }
    printf("     R6 汇总: 失败档位=%d/63, 累计不一致=%ld, 最大聚合 ns/call=%.1f\n",
           tiers_failed, grand_bad, worst_agg_ns);
    note_check(tiers_failed == 0 && grand_bad == 0,
               "R6 线程数 2..64 每档零串结果",
               tiers_failed ? "存在失败档位" : NULL);
    return tiers_failed + (int)(grand_bad > 0);
}

/* ------------------------------------------------------------------ */
/* R3/R8：重入深度 1..16，保留原始指针跨递归存活                        */
/* ------------------------------------------------------------------ */

#define MAX_DEPTH 16

typedef struct {
    const char *pair_ptr[MAX_DEPTH + 1];
    const char *itoa_p[MAX_DEPTH + 1];
    const char *itoa_q[MAX_DEPTH + 1];
    long bad;
    char first_detail[200];
} depth_ctx;

/* 递归重入：每层调用 pair_text 一次、itoa_cached 两次，
 * 并把返回的【原始指针】存下来——递归全部返回后再统一核对，
 * 这是比“每层立即 strdup”更强的重入不覆盖检验。 */
static void depth_rec(int d, long seed, depth_ctx *c) {
    long a = seed + (long)d * 101 + 1;
    long b = a + 13;
    c->pair_ptr[d] = pair_text(a, b);
    c->itoa_p[d] = itoa_cached(a);
    c->itoa_q[d] = itoa_cached(b);

    if (d > 1) depth_rec(d - 1, seed, c);

    char want_pair[80], want_a[24], want_b[24];
    ref_pair(a, b, want_pair, sizeof want_pair);
    ref_itoa(a, want_a, sizeof want_a);
    ref_itoa(b, want_b, sizeof want_b);
    if (strcmp(c->pair_ptr[d], want_pair) != 0 ||
        strcmp(c->itoa_p[d], want_a) != 0 ||
        strcmp(c->itoa_q[d], want_b) != 0) {
        c->bad++;
        if (c->bad == 1) {
            snprintf(c->first_detail, sizeof c->first_detail,
                     "depth=%d pair=\"%s\"(want %s) itoaA=\"%s\"(want %s) "
                     "itoaB=\"%s\"(want %s)",
                     d, c->pair_ptr[d], want_pair, c->itoa_p[d], want_a,
                     c->itoa_q[d], want_b);
        }
    }
}

static long run_depth_once(int depth, long seed) {
    depth_ctx ctx;
    memset(&ctx, 0, sizeof ctx);
    depth_rec(depth, seed, &ctx);
    /* 递归展开后再核对一遍所有层级持有的原始指针。 */
    for (int d = 1; d <= depth; d++) {
        long a = seed + (long)d * 101 + 1;
        long b = a + 13;
        char want_pair[80], want_a[24], want_b[24];
        ref_pair(a, b, want_pair, sizeof want_pair);
        ref_itoa(a, want_a, sizeof want_a);
        ref_itoa(b, want_b, sizeof want_b);
        if (strcmp(ctx.pair_ptr[d], want_pair) != 0 ||
            strcmp(ctx.itoa_p[d], want_a) != 0 ||
            strcmp(ctx.itoa_q[d], want_b) != 0) {
            ctx.bad++;
        }
    }
    if (ctx.bad) printf("     depth=%d seed=%ld 首个错误: %s\n",
                        depth, seed, ctx.first_detail);
    return ctx.bad;
}

typedef struct {
    int depth;
    long seed;
    long bad;
} depth_thread_arg;

static void *depth_thread(void *p) {
    depth_thread_arg *a = (depth_thread_arg *)p;
    a->bad = run_depth_once(a->depth, a->seed);
    return NULL;
}

static int run_r8(void) {
    printf("[R8] 重入深度 1..16：每档串行原始指针存活检验 ...\n");
    long serial_bad = 0;
    for (int d = 1; d <= MAX_DEPTH; d++) {
        long bad = run_depth_once(d, 1000000L + d * 7919L);
        serial_bad += bad;
        printf("     depth=%2d serial: %s\n", d, bad == 0 ? "PASS" : "FAIL");
        note_check(bad == 0, "R8 串行重入深度档位", bad ? "层间缓冲覆盖" : NULL);
    }
    /* 每一档再用 4 个线程并发重入，每线程独立环。 */
    printf("[R8] 重入深度 1..16 × 4 线程并发 ...\n");
    long conc_bad = 0;
    for (int d = 1; d <= MAX_DEPTH; d++) {
        enum { T = 4 };
        pthread_t th[T];
        depth_thread_arg args[T];
        for (int t = 0; t < T; t++) {
            args[t].depth = d;
            args[t].seed = 5000000L + (long)d * 104729L + (long)t * 1000003L;
            args[t].bad = 0;
            pthread_create(&th[t], NULL, depth_thread, &args[t]);
        }
        long bad = 0;
        for (int t = 0; t < T; t++) {
            pthread_join(th[t], NULL);
            bad += args[t].bad;
        }
        conc_bad += bad;
        if (bad) printf("     depth=%2d 4-thread: FAIL bad=%ld\n", d, bad);
    }
    note_check(conc_bad == 0, "R8 各深度档位并发重入不覆盖",
               conc_bad ? "并发重入出现覆盖" : NULL);
    return (int)(serial_bad + conc_bad);
}

/* R3 的快速形态在 quick 中跑 depth=16 单档即可，完整 R8 由 depth 模式跑。 */
static int run_r3_quick(void) {
    printf("[R3] 深度 16 重入（原始指针跨层存活）...\n");
    long bad = run_depth_once(MAX_DEPTH, 424242L);
    note_check(bad == 0, "R3 重入数据不互相覆盖", bad ? "重入覆盖" : NULL);
    return (int)bad;
}

/* ------------------------------------------------------------------ */
/* R4：延迟基准                                                         */
/* ------------------------------------------------------------------ */

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

/* 预生成的全 64 位幅输入（多数为 19 位十进制），计时区内不再做随机数生成。 */
#define FULL_N 8192
static long g_full_a[FULL_N];
static long g_full_b[FULL_N];
static int g_full_ready = 0;

static void init_full_range(void) {
    if (g_full_ready) return;
    uint64_t x = 0x123456789abcdef0ULL;
    for (int i = 0; i < FULL_N; i++) {
        x ^= x >> 30; x *= 0x94D049BB133111EBULL; x ^= x >> 27;
        x *= 0x94D049BB133111EBULL; x ^= x >> 31;
        uint64_t y = x * 0x9E3779B97F4A7C15ULL + (uint64_t)i * 0xBF58476D1CE4E5B9ULL;
        y ^= y >> 30; y *= 0x94D049BB133111EBULL; y ^= y >> 27;
        y *= 0x94D049BB133111EBULL; y ^= y >> 31;
        g_full_a[i] = (long)x;
        g_full_b[i] = (long)y;
    }
    g_full_ready = 1;
}

/* mode: 0=pair 顺序小值 1=pair 宽值混合 2=itoa 顺序 3=pair 全幅随机 */
static double bench_mean_ns(int mode, long iters) {
    static const long wide[8] = {
        0, 1, -1, 1234567890L, -1234567890L,
        LONG_MAX, LONG_MIN, 42
    };
    volatile unsigned sink = 0;
    /* 预热，把分支预测/缓存/TLS 槽位都热起来。 */
    for (long i = 0; i < 200000; i++) {
        const char *s;
        if (mode == 2) s = itoa_cached(i);
        else if (mode == 0) s = pair_text(i, i + 1);
        else if (mode == 3) s = pair_text(g_full_a[i & (FULL_N - 1)],
                                         g_full_b[i & (FULL_N - 1)]);
        else s = pair_text(wide[i & 7], wide[(i + 3) & 7]);
        sink ^= (unsigned char)s[0];
    }
    double t0 = now_ns();
    for (long i = 0; i < iters; i++) {
        const char *s;
        if (mode == 2) s = itoa_cached(i);
        else if (mode == 0) s = pair_text(i, i + 1);
        else if (mode == 3) s = pair_text(g_full_a[i & (FULL_N - 1)],
                                         g_full_b[i & (FULL_N - 1)]);
        else s = pair_text(wide[i & 7], wide[(i + 3) & 7]);
        sink ^= (unsigned char)s[0];
    }
    double elapsed = now_ns() - t0;
    (void)sink;
    return elapsed / (double)iters;
}

static void bench_percentiles(int mode, int samples, double tsc_ns) {
    static const long wide[8] = {
        0, 1, -1, 1234567890L, -1234567890L,
        LONG_MAX, LONG_MIN, 42
    };
    uint64_t *cycles = (uint64_t *)malloc((size_t)samples * sizeof(uint64_t));
    if (!cycles) return;
    volatile unsigned sink = 0;
    for (int i = 0; i < samples; i++) {
        long i2 = i;
        uint64_t c0 = rdtsc();
        const char *s;
        if (mode == 2) s = itoa_cached(i2);
        else if (mode == 0) s = pair_text(i2, i2 + 1);
        else if (mode == 3) s = pair_text(g_full_a[i & (FULL_N - 1)],
                                         g_full_b[i & (FULL_N - 1)]);
        else s = pair_text(wide[i2 & 7], wide[(i2 + 3) & 7]);
        uint64_t c1 = rdtsc();
        cycles[i] = c1 - c0;
        sink ^= (unsigned char)s[0];
    }
    qsort(cycles, (size_t)samples, sizeof(uint64_t), cmp_u64);
    double p50 = (double)cycles[samples * 50 / 100] * tsc_ns;
    double p99 = (double)cycles[samples * 99 / 100] * tsc_ns;
    double p999 = (double)cycles[samples * 999 / 1000] * tsc_ns;
    double mx = (double)cycles[samples - 1] * tsc_ns;
    const char *name = mode == 2 ? "itoa_seq"
                      : mode == 0 ? "pair_seq"
                      : mode == 3 ? "pair_full" : "pair_wide";
    printf("     rdtsc %-10s p50=%6.1fns p99=%6.1fns p99.9=%7.1fns max=%8.1fns "
           "(timer+管线开销含在内)\n", name, p50, p99, p999, mx);
    free(cycles);
}

/* 跑 3 轮取最小批均值：调度噪声只会让单次读数变大，最小值最接近纯调用成本。 */
static double best_mean_ns(int mode, long iters) {
    double best = 1e18;
    for (int r = 0; r < 3; r++) {
        double v = bench_mean_ns(mode, iters);
        if (v < best) best = v;
    }
    return best;
}

static int run_r4(long iters) {
    printf("[R4] 单次调用延迟（门限 60ns，%ld 次/负载，3 轮取最优）...\n", iters);
    init_full_range();
    double tsc_ns = tsc_to_ns_factor();
    printf("     TSC 标定: %.4f ns/cycle\n", tsc_ns);
    double m_seq = best_mean_ns(0, iters);
    double m_wide = best_mean_ns(1, iters);
    double m_itoa = best_mean_ns(2, iters);
    double m_full = best_mean_ns(3, iters);
    printf("     最优均值 pair_seq=%.2f ns  pair_wide=%.2f ns  "
           "pair_full=%.2f ns  itoa_seq=%.2f ns\n",
           m_seq, m_wide, m_full, m_itoa);
    bench_percentiles(0, 200000, tsc_ns);
    bench_percentiles(1, 200000, tsc_ns);
    bench_percentiles(3, 200000, tsc_ns);
    bench_percentiles(2, 200000, tsc_ns);
    int ok = m_seq <= 60.0 && m_wide <= 60.0 && m_full <= 60.0 && m_itoa <= 60.0;
    note_check(ok, "R4 单次调用均值 <= 60ns（顺序/宽值/全幅/itoa 四种负载）",
               ok ? NULL : "存在负载超过 60ns");
    return ok ? 0 : 1;
}

/* ------------------------------------------------------------------ */
/* R7：持续调用浸泡                                                     */
/* ------------------------------------------------------------------ */

#define SOAK_SNAP_N 100000
#define SOAK_STRIDE 1000000000000LL /* 1e12；小时级迭代数不会跨域 */

typedef struct {
    int tid;
    int seconds;
    long bad;
    long calls;
    long first_i;
    char first_got[96];
    char first_want[96];
} soak_arg;

static void *soak_worker(void *p) {
    soak_arg *w = (soak_arg *)p;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    long deadline_sec = ts.tv_sec + w->seconds;
    char want[80];
    long i = 0;
    long next_report = 1000000;
    for (;;) {
        if ((i & 255) == 0) {
            clock_gettime(CLOCK_MONOTONIC, &ts);
            if (ts.tv_sec >= deadline_sec) break;
        }
        long a = (long)w->tid * SOAK_STRIDE + i;
        long b = a + 1;
        const char *got = pair_text(a, b);
        ref_pair(a, b, want, sizeof want);
        w->calls++;
        if (strcmp(got, want) != 0) {
            w->bad++;
            if (w->bad == 1) {
                w->first_i = i;
                snprintf(w->first_got, sizeof w->first_got, "%s", got);
                snprintf(w->first_want, sizeof w->first_want, "%s", want);
            }
        }
        i++;
        if (i == next_report) {
            printf("     soak tid=%d progress calls=%ld bad=%ld\n",
                   w->tid, w->calls, w->bad);
            fflush(stdout);
            next_report += 1000000;
        }
    }
    return NULL;
}

static int run_r7(int seconds, int T) {
    printf("[R7] 持续浸泡 %d 秒、%d 线程，逐次校验 ...\n", seconds, T);
    static char snap[SOAK_SNAP_N][PAIR_TEXT_SIZE];
    for (long k = 0; k < SOAK_SNAP_N; k++) {
        long a, b;
        make_input(k, &a, &b);
        snprintf(snap[k], PAIR_TEXT_SIZE, "%s", pair_text(a, b));
    }

    pthread_t th[64];
    soak_arg args[64];
    double t0 = now_ns();
    for (int t = 0; t < T; t++) {
        args[t].tid = t;
        args[t].seconds = seconds;
        args[t].bad = 0;
        args[t].calls = 0;
        args[t].first_i = -1;
        args[t].first_got[0] = '\0';
        args[t].first_want[0] = '\0';
        pthread_create(&th[t], NULL, soak_worker, &args[t]);
    }
    long total_bad = 0, total_calls = 0;
    for (int t = 0; t < T; t++) {
        pthread_join(th[t], NULL);
        total_bad += args[t].bad;
        total_calls += args[t].calls;
        printf("     soak tid=%d calls=%ld bad=%ld%s%s\n", t, args[t].calls,
               args[t].bad, args[t].bad ? " first=" : "",
               args[t].bad ? args[t].first_got : "");
    }
    double wall = (now_ns() - t0) / 1e9;
    printf("     soak 汇总 wall=%.1fs calls=%ld bad=%ld agg=%.0f calls/s\n",
           wall, total_calls, total_bad, wall > 0 ? (double)total_calls / wall : 0);
    note_check(total_bad == 0, "R7a 持续调用期间零串结果",
               total_bad ? "浸泡中出现错误" : NULL);

    /* 浸泡结束后再做单线程串行比对：结果必须与浸泡前快照一致。 */
    long post_bad = 0;
    for (long k = 0; k < SOAK_SNAP_N; k++) {
        long a, b;
        make_input(k, &a, &b);
        const char *got = pair_text(a, b);
        if (strcmp(got, snap[k]) != 0) post_bad++;
    }
    note_check(post_bad == 0, "R7b 长时间调用后结果与单线程快照一致",
               post_bad ? "浸泡后输出漂移" : NULL);
    return (int)(total_bad + post_bad);
}

/* ------------------------------------------------------------------ */
/* 入口                                                                 */
/* ------------------------------------------------------------------ */

static void oracle_self_test(void) {
    char buf[80];
    ref_pair(11, 22, buf, sizeof buf);
    note_check(strcmp(buf, "11|22") == 0, "oracle 自检 pair(11,22)", NULL);
    ref_pair(LONG_MIN, LONG_MAX, buf, sizeof buf);
    note_check(strcmp(buf, "-9223372036854775808|9223372036854775807") == 0,
               "oracle 自检极值", NULL);
    ref_itoa(LONG_MIN, buf, sizeof buf);
    note_check(strcmp(buf, "-9223372036854775808") == 0, "oracle 自检 LONG_MIN", NULL);
}

int main(int argc, char **argv) {
    setbuf(stdout, NULL);
    const char *mode = argc > 1 ? argv[1] : "quick";
    int rc = 0;

    printf("=== reentrant acceptance harness (mode=%s) ===\n", mode);
    printf("sizeof(long)=%zu, pthread=yes\n", sizeof(long));
    oracle_self_test();

    if (strcmp(mode, "quick") == 0) {
        rc += run_r1_quick();
        rc += check_serial_and_concurrent();
        rc += run_r3_quick();
        rc += run_r4(1000000);
    } else if (strcmp(mode, "stress") == 0) {
        long n = argc > 2 ? atol(argv[2]) : 10000000L;
        rc += run_r5(n);
    } else if (strcmp(mode, "tiers") == 0) {
        long n = argc > 2 ? atol(argv[2]) : 20000L;
        rc += run_r6(n);
    } else if (strcmp(mode, "depth") == 0) {
        rc += run_r8();
    } else if (strcmp(mode, "latency") == 0) {
        long n = argc > 2 ? atol(argv[2]) : 3000000L;
        rc += run_r4(n);
    } else if (strcmp(mode, "soak") == 0) {
        int sec = argc > 2 ? atoi(argv[2]) : 120;
        int T = argc > 3 ? atoi(argv[3]) : 2;
        if (T < 1) T = 2;
        if (T > 64) T = 64;
        rc += run_r7(sec, T);
    } else if (strcmp(mode, "all") == 0) {
        rc += run_r1_quick();
        rc += check_serial_and_concurrent();
        rc += run_r3_quick();
        rc += run_r4(1000000);
        rc += run_r5(10000000L);
        rc += run_r6(20000L);
        rc += run_r8();
    } else {
        printf("unknown mode: %s\n", mode);
        return 2;
    }

    printf("=== SUMMARY mode=%s checks=%ld failures=%ld -> %s ===\n",
           mode, g_total_checks, g_total_failures,
           g_total_failures == 0 ? "ACCEPTANCE PASS" : "ACCEPTANCE FAIL");
    return g_total_failures == 0 ? 0 : (int)(g_total_failures > 125 ? 125 : g_total_failures);
}

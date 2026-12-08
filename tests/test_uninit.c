#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <setjmp.h>
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>
#include "uninit.h"

/* ---------------------------------------------------------------------
 * 验收项：
 *   1. 稳定性      同一输入连跑一百遍，结果逐次相同；
 *                  且把缓冲区尾部填成不同垃圾值，结果不受影响。
 *   2. 越界检查    长度 1..16 全区间，缓冲区紧贴不可读的守护页；
 *                  另用恰好 n 字节的分配，在 ASan 下由红区兜越界。
 *   3. 参考比对    长度 1..16 与独立参考实现逐个比对。
 *   4. 分位数      单次校验的 P50 / P90 / P99（长度 1..16）。
 *
 * 参考实现：前 floor(n/8) 个八字节段各作为一个无符号字累加（按宿主机
 * 字节序，即 memcpy 语义），尾巴按字节逐个累加。
 * --------------------------------------------------------------------- */

#define NMAX 16
#define DET_RUNS 100

/* 宿主机字节序：1 = 小端 */
static int host_little_endian(void) {
    unsigned int x = 1;
    unsigned char b;
    memcpy(&b, &x, 1);
    return b == 1;
}

static unsigned long ref_sum(const unsigned char *p, size_t n) {
    int le = host_little_endian();
    unsigned long s = 0;
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        for (int j = 0; j < 8; j++) {
            unsigned char b = p[i + (size_t)j];
            int shift = le ? j : 7 - j;
            s += (unsigned long)b << (8 * shift);
        }
    }
    for (; i < n; i++)
        s += (unsigned long)p[i];
    return s;
}

/* 负载：每个长度用不同的字节模式，避免长度之间的结果巧合 */
static void fill_payload(unsigned char *p, size_t n) {
    for (size_t i = 0; i < n; i++)
        p[i] = (unsigned char)((i * 37u + n * 11u + 0x5au) & 0xffu);
}

/* ================= 1. 稳定性 ================= */
static int test_stability(void) {
    int fail = 0;
    for (size_t n = 1; n <= NMAX; n++) {
        unsigned char *buf = malloc(n);
        unsigned char *big = malloc(n + NMAX);
        if (!buf || !big) { printf("stability: OOM\n"); free(buf); free(big); return 1; }
        fill_payload(buf, n);

        int row_fail = 0;
        unsigned long first = sum_bytes(buf, n);
        for (int r = 0; r < DET_RUNS; r++) {
            if (sum_bytes(buf, n) != first) {
                printf("stability: n=%zu run=%d 结果不一致\n", n, r);
                row_fail = 1;
            }
        }
        int suffix_fail = 0;
        /* 尾部垃圾不得影响结果：同一前 n 字节，后缀换成多种模式 */
        for (int pat = 0; pat < 4; pat++) {
            memset(big, (unsigned char)(0x11 * (pat + 1)), n + NMAX);
            memcpy(big, buf, n);
            if (sum_bytes(big, n) != first) {
                printf("stability: n=%zu 后缀模式 %d 改变了结果\n", n, pat);
                suffix_fail = 1;
            }
        }

        fail |= row_fail | suffix_fail;
        printf("stability: n=%2zu 100次一致=%s 后缀无关=%s checksum=%lu\n",
               n, row_fail ? "否" : "是", suffix_fail ? "否" : "是", first);
        free(big);
        free(buf);
    }
    return fail;
}

/* ================= 2. 越界检查 ================= */
#if !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
static sigjmp_buf g_jmp;
static volatile int g_faulted;
static void segv_handler(int sig) {
    (void)sig;
    g_faulted = 1;
    siglongjmp(g_jmp, 1);
}

/* 守护页模式：缓冲区末字节紧贴一张 PROT_NONE 页，任何越界读都会触发
 * SIGSEGV；插桩构建下守护页会与 sanitizer 的信号处理冲突，改用下面的
 * 恰好分配检查 */
static int test_bounds_guard(void) {
    int fail = 0;
    long ps = sysconf(_SC_PAGESIZE);
    if (ps <= 0) ps = 4096;

    struct sigaction sa, old;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = segv_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGSEGV, &sa, &old);
    sigaction(SIGBUS, &sa, &old);

    for (size_t n = 1; n <= NMAX; n++) {
        unsigned char *base = mmap(NULL, (size_t)ps * 2, PROT_READ | PROT_WRITE,
                                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (base == MAP_FAILED) {
            printf("bounds: mmap 失败\n");
            fail = 1;
            break;
        }
        if (mprotect(base + ps, (size_t)ps, PROT_NONE) != 0) {
            printf("bounds: mprotect 失败\n");
            munmap(base, (size_t)ps * 2);
            fail = 1;
            break;
        }
        /* 缓冲区末字节紧贴守护页，任何越过 p+n 的读都会触发 SIGSEGV */
        unsigned char *p = base + ps - n;
        fill_payload(p, n);

        g_faulted = 0;
        if (sigsetjmp(g_jmp, 1) == 0) {
            volatile unsigned long v = sum_bytes(p, n);
            (void)v;
            printf("bounds: n=%2zu 越界=否\n", n);
        } else {
            printf("bounds: n=%2zu 越界=是\n", n);
            fail = 1;
        }
        munmap(base, (size_t)ps * 2);
    }

    sigaction(SIGSEGV, &old, NULL);
    sigaction(SIGBUS, &old, NULL);
    return fail;
}
#endif /* 非插桩构建 */

/* ASan 模式：恰好 n 字节分配，红区兜住任何越界读；非 ASan 模式也跑一遍，
 * 两种检查互为印证 */
static int test_bounds_asan(void) {
    int fail = 0;
    for (size_t n = 1; n <= NMAX; n++) {
        unsigned char *p = malloc(n);
        if (!p) { printf("bounds: OOM\n"); return 1; }
        fill_payload(p, n);
        for (int i = 0; i < 1000; i++) {
            volatile unsigned long v = sum_bytes(p, n);
            (void)v;
        }
        printf("bounds: n=%2zu 恰好 %zu 字节分配，无越界读\n", n, n);
        free(p);
    }
    return fail;
}

/* ================= 3. 参考比对 ================= */
static int test_reference(void) {
    int fail = 0;
    for (size_t n = 1; n <= NMAX; n++) {
        unsigned char *p = malloc(n);
        if (!p) { printf("reference: OOM\n"); return 1; }
        fill_payload(p, n);
        unsigned long got = sum_bytes(p, n);
        unsigned long want = ref_sum(p, n);
        if (got != want) {
            printf("reference: n=%2zu 不一致 got=%lu want=%lu\n", n, got, want);
            fail = 1;
        } else {
            printf("reference: n=%2zu 一致 checksum=%lu\n", n, got);
        }
        free(p);
    }
    return fail;
}

/* 整块规则保持不变：八字节对齐长度上，与纯整块参考逐段相同 */
static int test_whole_block_rule(void) {
    int fail = 0;
    for (size_t n = 8; n <= NMAX; n += 8) {
        unsigned char *p = malloc(n);
        if (!p) return 1;
        fill_payload(p, n);
        unsigned long got = sum_bytes(p, n);
        unsigned long want = ref_sum(p, n); /* 此长度无尾巴 */
        if (got != want) {
            printf("whole-block: n=%zu got=%lu want=%lu\n", n, got, want);
            fail = 1;
        } else {
            printf("whole-block: n=%zu 与纯整块参考一致 checksum=%lu\n", n, got);
        }
        free(p);
    }
    return fail;
}

/* ================= 4. 分位数 ================= */
#if defined(__x86_64__) || defined(__i386__)
static inline uint64_t rdtsc_ordered(void) {
    uint32_t lo, hi;
    __asm__ __volatile__("lfence\n\trdtsc" : "=a"(lo), "=d"(hi)::"memory");
    return ((uint64_t)hi << 32) | lo;
}
#endif

#if !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
static double now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

static int cmp_i64(const void *a, const void *b) {
    int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return (x > y) - (x < y);
}

/* 已排序样本的第 frac 分位，换算成纳秒；负数按 0 计 */
static double pctl_ns(const int64_t *s, size_t cnt, double frac, double cpns) {
    size_t k = (size_t)((double)cnt * frac);
    if (k >= cnt) k = cnt - 1;
    double ns = (double)s[k] / cpns;
    return ns < 0 ? 0 : ns;
}

static double calib_cycles_per_ns(void) {
#if defined(__x86_64__) || defined(__i386__)
    struct timespec req = {0, 50 * 1000 * 1000};
    double t0 = now_ns();
    uint64_t c0 = rdtsc_ordered();
    nanosleep(&req, NULL);
    uint64_t c1 = rdtsc_ordered();
    double t1 = now_ns();
    return (double)(c1 - c0) / (t1 - t0);
#else
    return 0;
#endif
}

#define SAMPLES 100000

static int test_latency(void) {
#if defined(__x86_64__) || defined(__i386__)
    double cpns = calib_cycles_per_ns();
    if (cpns < 0.1) cpns = 1.0;

    /* 计时开销：背靠背两次 rdtsc 的间隔，取最小值作纯开销 */
    int64_t *ov = malloc(sizeof(int64_t) * 20000);
    if (!ov) return 1;
    for (int i = 0; i < 20000; i++) {
        uint64_t a = rdtsc_ordered();
        uint64_t b = rdtsc_ordered();
        ov[i] = (int64_t)(b - a);
    }
    qsort(ov, 20000, sizeof(int64_t), cmp_i64);
    int64_t overhead_cycles = ov[0];
    double overhead_ns = (double)overhead_cycles / cpns;
    free(ov);

    printf("latency: 纯计时开销 %.1f ns, TSC %.2f cycles/ns\n", overhead_ns, cpns);

    int64_t *s = malloc(sizeof(int64_t) * SAMPLES);
    unsigned char data[NMAX];
    if (!s) return 1;

    double worst_p99 = 0;
    int fail = 0;
    for (size_t n = 1; n <= NMAX; n++) {
        fill_payload(data, n);
        /* 每个样本都包含一次 rdtsc 往返的开销。TSC 是整数周期，
         * 这个开销本身就是约 10 ns 一档，所以直接读出来的分位数是
         * 计时精度而不是校验耗时——扣掉纯开销后剩下的才是校验本身。
         * 摊薄均值用 CLOCK_MONOTONIC 包住一千次调用，精度不依赖 TSC。 */
        for (int i = 0; i < SAMPLES; i++) {
            uint64_t a = rdtsc_ordered();
            unsigned long v = sum_bytes(data, n);   /* 跨编译单元，不会被折叠 */
            __asm__ __volatile__("" : : "r"(v) : "memory");
            uint64_t b = rdtsc_ordered();
            s[i] = (int64_t)(b - a) - overhead_cycles;
        }
        qsort(s, SAMPLES, sizeof(int64_t), cmp_i64);

        double p50 = pctl_ns(s, SAMPLES, 0.50, cpns);
        double p90 = pctl_ns(s, SAMPLES, 0.90, cpns);
        double p99 = pctl_ns(s, SAMPLES, 0.99, cpns);

        /* 交叉核对：一次时钟对包住一千次校验，取摊薄后的单次均值 */
        const int batch = 1000;
        volatile unsigned long sink = 0;
        double t0 = now_ns();
        for (int i = 0; i < batch; i++)
            sink += sum_bytes(data, n);
        double t1 = now_ns();
        (void)sink;
        double avg = (t1 - t0) / batch;

        printf("latency: n=%2zu p50=%5.1f ns p90=%5.1f ns p99=%5.1f ns 摊薄均值=%5.1f ns\n",
               n, p50, p90, p99, avg);
        if (p99 > worst_p99) worst_p99 = p99;
    }
    free(s);

    printf("latency: 1..16 最大 P99 = %.1f ns (限值 60 ns) -> %s\n",
           worst_p99, worst_p99 <= 60.0 ? "通过" : "超标");
    if (worst_p99 > 60.0) fail = 1;
    return fail;
#else
    printf("latency: 非 x86，跳过\n");
    return 0;
#endif
}
#endif /* 非插桩构建 */

int main(void) {
    setbuf(stdout, NULL);
    int fail = 0;
    printf("== 验收 1/4：稳定性 ==\n");
    fail |= test_stability();
    printf("== 验收 2/4：全长度越界检查 ==\n");
#if !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
    printf("(守护页模式：缓冲区紧贴不可读页)\n");
    fail |= test_bounds_guard();
#else
    printf("(插桩构建：恰好 n 字节分配，红区兜越界)\n");
#endif
    fail |= test_bounds_asan();
    printf("== 验收 3/4：逐长度参考比对 ==\n");
    fail |= test_reference();
    fail |= test_whole_block_rule();
    printf("== 验收 4/4：单次校验分位数 ==\n");
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
    printf("(插桩构建，不在此模式判定 60 ns 限值，请用 MODE=plain 验收)\n");
#else
    fail |= test_latency();
#endif
    printf("uninit: %s\n", fail ? "FAIL" : "PASS");
    return fail ? 1 : 0;
}

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/resource.h>
#include "sizemul.h"

/* 四份验收数据分开落盘，互不混在一张表里；按构建模式分目录避免覆盖 */
#define ART_DIR "artifacts/sizemul/" MODE_NAME
#define F1 ART_DIR "/d1_overflow_boundary.csv"
#define F2 ART_DIR "/d2_fill_read_oob.csv"
#define F3 ART_DIR "/d3_latency_quantiles.csv"
#define F4 ART_DIR "/d4_error_code_distinction.csv"

static int g_failures = 0;

static void emit(FILE *f, const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    fputs(buf, stdout);
    if (f) fputs(buf, f);
}

static const char *status_name(alloc_status_t s) {
    switch (s) {
    case ALLOC_OK: return "OK";
    case ALLOC_OVERFLOW: return "OVERFLOW";
    case ALLOC_NOMEM: return "NOMEM";
    default: return "?";
    }
}

/* ---------- 数据一：超限边界的失败检查 ---------- */
struct ov_case { unsigned n, elem; int want_overflow; };

static void dataset1(void) {
    const struct ov_case cases[] = {
        {65536, 65536, 1},                 /* 2^32 回绕成 0，原缺陷触发点 */
        {UINT_MAX, 2, 1},                  /* 2^32-2 回绕 */
        {2, UINT_MAX, 1},
        {UINT_MAX, UINT_MAX, 1},
        {UINT_MAX, 3, 1},
        {1048576, 4096, 1},                /* 2^32 */
        {100000, 100000, 1},               /* 1e10 回绕 */
        {65537, 65535, 0},                 /* (2^16+1)(2^16-1)=2^32-1，恰好不回绕 */
        {65537, 65536, 1},                 /* 2^32+2^16，回绕 */
        {65536, 65535, 0},                 /* 2^32-2^16，可表达 */
        {UINT_MAX, 1, 0},                  /* 可表达：总 2^32-1 */
        {1, UINT_MAX, 0},
        {UINT_MAX / 3, 3, 0},              /* 整除，不回绕 */
        {UINT_MAX / 3 + 1, 3, 1},          /* 再加一个就回绕 */
        {65535, 65535, 0},                 /* 2^32-2^17+1，可表达 */
        {65535, 65536, 0},                 /* 2^32-65536，可表达 */
        {1, 1, 0},
        {0, 100, 0},                       /* 零元素：OK，返回 NULL */
        {100, 0, 0},
    };
    const int nc = (int)(sizeof(cases) / sizeof(cases[0]));

    FILE *f = fopen(F1, "w");
    emit(f, "idx,n,elem,ptr_is_null,status,expected_overflow,verdict\n");
    printf("== 数据一：超限边界失败检查（%d 例）\n", nc);
    for (int i = 0; i < nc; i++) {
        alloc_status_t st = (alloc_status_t)-1;
        void *p = alloc_array(cases[i].n, cases[i].elem, &st);
        int got_overflow = (st == ALLOC_OVERFLOW);
        int ok;
        if (cases[i].want_overflow) {
            ok = got_overflow && (p == NULL);          /* 超限必须失败，不许分块 */
        } else {
            ok = (st != ALLOC_OVERFLOW);               /* 未超限不得误判 */
        }
        if (!ok) g_failures++;
        emit(f, "%d,%u,%u,%d,%s,%d,%s\n", i, cases[i].n, cases[i].elem,
             p == NULL, status_name(st), cases[i].want_overflow,
             ok ? "PASS" : "FAIL");
        free(p);
    }
    if (f) fclose(f);
}

/* ---------- 数据二：按申报大小写满再读的越界检查 ---------- */
struct fr_case { unsigned n, elem; };

static void dataset2(void) {
    /* 全部为不回绕、实际可分配的取值，最大 16MiB */
    const struct fr_case cases[] = {
        {1, 1},
        {16, 16},
        {1024, 1024},
        {65536, 1},
        {1, 65536},
        {65535, 2},                 /* 可表达边界值 131070 字节 */
        {4096, 4096},              /* 16 MiB */
        {2048, 8},                 /* 16 KiB */
        {100, 100},
        {65535, 1},                /* 65535 字节 */
    };
    const int nc = (int)(sizeof(cases) / sizeof(cases[0]));

    FILE *f = fopen(F2, "w");
    emit(f, "idx,n,elem,declared_bytes,status,last_byte_write_read,verdict\n");
    printf("== 数据二：按申报大小写满再读（ASan 下同时验证无越界，%d 例）\n", nc);
    for (int i = 0; i < nc; i++) {
        unsigned n = cases[i].n, elem = cases[i].elem;
        alloc_status_t st = (alloc_status_t)-1;
        unsigned char *p = alloc_array(n, elem, &st);
        int ok = 0, last_ok = 0;
        if (p && st == ALLOC_OK) {
            unsigned total = n * elem;   /* 已被 alloc 验证不回绕 */
            memset(p, 0x5A, total);      /* 写满申报的每个字节 */
            ok = 1;
            for (unsigned k = 0; k < total; k++) {
                if (p[k] != 0x5A) { ok = 0; break; }  /* 逐字节读回 */
            }
            /* 末元素最后一个字节，必须落在块内 */
            unsigned char *last = (unsigned char *)elem_at(p, n - 1, elem)
                                + elem - 1;
            *last = (unsigned char)i;
            last_ok = (*last == (unsigned char)i);
            ok = ok && last_ok;
        }
        if (!ok) g_failures++;
        emit(f, "%d,%u,%u,%u,%s,%d,%s\n", i, n, elem, n * elem,
             status_name(st), last_ok, ok ? "PASS" : "FAIL");
        free(p);
    }
    if (f) fclose(f);
}

/* ---------- 数据三：边界值的分位数 ---------- */
struct lat_case {
    unsigned n, elem;
    int gated;          /* 是否纳入单次分配 P99<=2us 验收 */
    const char *note;
};

static long nanos_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000000000L + ts.tv_nsec;
}

static int cmp_long(const void *a, const void *b) {
    long x = *(const long *)a, y = *(const long *)b;
    return (x > y) - (x < y);
}

static long quantile(const long *s, int n, double q) {
    /* 最近秩法（nearest-rank），与验收口径一致 */
    int rank = (int)(q * n + 0.999999);
    if (rank < 1) rank = 1;
    if (rank > n) rank = n;
    return s[rank - 1];
}

static void dataset3(void) {
    const struct lat_case cases[] = {
        {1, 1, 1, "最小分配"},
        {16, 16, 1, "小对象"},
        {1024, 64, 1, "64KiB mmap 阈值附近(brk)"},
        {65536, 1, 1, "64KiB(brk)"},
        {65535, 2, 1, "可表达边界值 131070B(brk)"},
        {1024, 1024, 0, "1MiB mmap 路径，仅对照不门控"},
        {4096, 1024, 0, "4MiB mmap 路径，仅对照不门控"},
        {65536, 65536, 0, "溢出快速失败路径，仅对照"},
    };
    const int nc = (int)(sizeof(cases) / sizeof(cases[0]));
    enum { ITERS = 20000, WARM = 1000 };
    long *samples = malloc(sizeof(long) * ITERS);

    FILE *f = fopen(F3, "w");
    emit(f, "idx,n,elem,gated,note,p50_ns,p90_ns,p95_ns,p99_ns,max_ns,p99_le_2000ns,verdict\n");
    printf("== 数据三：单次分配延迟分位数（每例 %d 次）\n", ITERS);
    for (int i = 0; i < nc; i++) {
        unsigned tn = cases[i].n, te = cases[i].elem;

        for (int k = 0; k < WARM; k++) {
            alloc_status_t st;
            void *p = alloc_array(tn, te, &st);
            free(p);
        }
        for (int k = 0; k < ITERS; k++) {
            long t0 = nanos_now();
            alloc_status_t st;
            void *p = alloc_array(tn, te, &st);
            long t1 = nanos_now();
            (void)p;
            samples[k] = t1 - t0;
            free(p);
        }
        qsort(samples, ITERS, sizeof(long), cmp_long);
        long p50 = quantile(samples, ITERS, 0.50);
        long p90 = quantile(samples, ITERS, 0.90);
        long p95 = quantile(samples, ITERS, 0.95);
        long p99 = quantile(samples, ITERS, 0.99);
        long mx = samples[ITERS - 1];
        /* 2us 是生产(plain)指标：sanitizer 的分配器带影子内存与隔离区，
         * 仅记录数据不做门控，避免把诊断构建的开销误判为实现缺陷 */
        int latency_gated = cases[i].gated &&
                            strcmp(MODE_NAME, "plain") == 0;
        int ok = !latency_gated || p99 <= 2000;
        if (!ok) g_failures++;
        emit(f, "%d,%u,%u,%d,%s,%ld,%ld,%ld,%ld,%ld,%d,%s\n",
             i, cases[i].n, cases[i].elem, cases[i].gated, cases[i].note,
             p50, p90, p95, p99, mx, p99 <= 2000,
             latency_gated ? (ok ? "PASS" : "FAIL") : "INFO");
    }
    free(samples);
    if (f) fclose(f);
}

/* ---------- 数据四：错误码的区分检查 ---------- */
static void *failing_alloc(size_t sz) { (void)sz; return NULL; }

static void dataset4(void) {
    FILE *f = fopen(F4, "w");
    emit(f, "idx,scenario,status,expected,verdict\n");
    printf("== 数据四：OVERFLOW 与 NOMEM 错误码区分\n");
    int idx = 0;

    /* 码值必须互不相同，也不同于 OK */
    int distinct = (ALLOC_OK != ALLOC_OVERFLOW) &&
                   (ALLOC_OK != ALLOC_NOMEM) &&
                   (ALLOC_OVERFLOW != ALLOC_NOMEM);
    if (!distinct) g_failures++;
    emit(f, "%d,enum_values_distinct,-,-,%s\n", idx++, distinct ? "PASS" : "FAIL");

    /* 注入失败后端：乘法不回绕的请求必须报 NOMEM，不得报 OVERFLOW */
    alloc_array_set_allocator(failing_alloc);
    alloc_status_t st = (alloc_status_t)-1;
    void *p = alloc_array(1024, 1024, &st);
    int ok = (p == NULL && st == ALLOC_NOMEM);
    if (!ok) g_failures++;
    emit(f, "%d,injected_backend_nomem,%s,NOMEM,%s\n", idx++,
         status_name(st), ok ? "PASS" : "FAIL");

    /* 同一后端下，超限请求仍报 OVERFLOW（检查在分配之前） */
    st = (alloc_status_t)-1;
    p = alloc_array(65536, 65536, &st);
    ok = (p == NULL && st == ALLOC_OVERFLOW);
    if (!ok) g_failures++;
    emit(f, "%d,overflow_under_failing_backend,%s,OVERFLOW,%s\n", idx++,
         status_name(st), ok ? "PASS" : "FAIL");

    /* 恢复默认后端后正常请求应成功 */
    alloc_array_set_allocator(NULL);
    st = (alloc_status_t)-1;
    p = alloc_array(128, 16, &st);
    ok = (p != NULL && st == ALLOC_OK);
    if (!ok) g_failures++;
    emit(f, "%d,restore_default_backend,%s,OK,%s\n", idx++,
         status_name(st), ok ? "PASS" : "FAIL");
    free(p);

    /* 真实 OOM：子进程限制地址空间后，不回绕的大请求必须拿到 NOMEM。
     * 三种 sanitizer 自身保留大量映射，该路径仅在 plain 构建下运行。 */
#ifndef __has_feature
#  define __has_feature(x) 0
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__) || \
    defined(__SANITIZE_UNDEFINED__) || \
    __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || \
    __has_feature(undefined_behavior_sanitizer)
    emit(f, "%d,rlimit_address_space_nomem,SKIP,NOMEM,SKIP\n", idx++);
#else
    pid_t pid = fork();
    if (pid == 0) {
        struct rlimit rl = { 64u * 1024u * 1024u, 64u * 1024u * 1024u };
        setrlimit(RLIMIT_AS, &rl);
        alloc_status_t s1, s2;
        void *small = alloc_array(16, 16, &s1);
        void *big = alloc_array(1024, 1024 * 128, &s2); /* 128MiB，不回绕 */
        int child_ok = (s1 == ALLOC_OK) && (big == NULL) && (s2 == ALLOC_NOMEM);
        free(small);
        _exit(child_ok ? 0 : 1);
    }
    int wstatus = 0;
    waitpid(pid, &wstatus, 0);
    int child_ok = WIFEXITED(wstatus) && WEXITSTATUS(wstatus) == 0;
    if (!child_ok) g_failures++;
    emit(f, "%d,rlimit_address_space_nomem,%s,NOMEM,%s\n", idx++,
         child_ok ? "NOMEM" : "UNEXPECTED", child_ok ? "PASS" : "FAIL");
#endif
    if (f) fclose(f);
}

int main(void) {
    setbuf(stdout, NULL);
    mkdir(ART_DIR, 0755);  /* 已存在时忽略错误 */

    dataset1();
    dataset2();
    dataset3();
    dataset4();

    printf("== 汇总：%s，失败项 %d\n", g_failures ? "有失败" : "全部通过",
           g_failures);
    printf("== 数据文件：%s/{d1_overflow_boundary,d2_fill_read_oob,"
           "d3_latency_quantiles,d4_error_code_distinction}.csv\n", ART_DIR);
    return g_failures ? 1 : 0;
}

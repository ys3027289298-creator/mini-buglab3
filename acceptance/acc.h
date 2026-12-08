/* 验收套件共用小工具：单调时钟计时、TSV 真实样本加载、结果计数。 */
#ifndef ACC_H
#define ACC_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <errno.h>

/* 共享头里的工具函数并非每个驱动都用到；GCC 下静默 -Wunused-function。 */
#if defined(__GNUC__)
#define ACC_UNUSED __attribute__((unused))
#else
#define ACC_UNUSED
#endif

static ACC_UNUSED double acc_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

typedef struct {
    int id;
    char name[512];
    double score;
} acc_sample_t;

/*
 * 加载 TSV：每行 `id<TAB>name<TAB>score`；
 * 以 '#' 开头的行和空行跳过；name 允许 UTF-8 与除 TAB/NUL 外的任意字节。
 * 返回加载条数；*out 为 malloc 数组（调用方 free）。
 */
static ACC_UNUSED int acc_load_tsv(const char *path, acc_sample_t **out) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "acc: cannot open samples '%s': %s\n", path, strerror(errno));
        return -1;
    }
    size_t cap = 256, n = 0;
    acc_sample_t *arr = malloc(cap * sizeof(*arr));
    if (!arr) { fclose(f); return -1; }
    char line[2048];
    while (fgets(line, sizeof line, f)) {
        char *nl = strpbrk(line, "\r\n");
        if (nl) *nl = '\0';
        if (line[0] == '\0' || line[0] == '#') continue;
        char *t1 = strchr(line, '\t');
        if (!t1) continue;
        *t1 = '\0';
        char *t2 = strchr(t1 + 1, '\t');
        if (!t2) continue;
        *t2 = '\0';
        acc_sample_t s;
        s.id = (int)strtol(line, NULL, 10);
        strncpy(s.name, t1 + 1, sizeof s.name - 1);
        s.name[sizeof s.name - 1] = '\0';
        s.score = strtod(t2 + 1, NULL);
        if (n == cap) {
            cap *= 2;
            acc_sample_t *na = realloc(arr, cap * sizeof(*arr));
            if (!na) { free(arr); fclose(f); return -1; }
            arr = na;
        }
        arr[n++] = s;
    }
    fclose(f);
    *out = arr;
    return (int)n;
}

/* 确定性 xorshift64，供差分/压测复现。 */
typedef struct { uint64_t s; } acc_rng_t;
static ACC_UNUSED uint64_t acc_rand(acc_rng_t *r) {
    uint64_t x = r->s;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    r->s = x;
    return x;
}

static ACC_UNUSED int acc_double_cmp(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

/* 打印分位数（输入为纳秒 double 数组，会被 qsort 排序）。 */
static ACC_UNUSED void acc_quantiles(double *a, int n, double *p50, double *p95,
                          double *p99, double *p999, double *mx, double *mean) {
    qsort(a, (size_t)n, sizeof(double), acc_double_cmp);
    *p50  = a[n / 2];
    *p95  = a[(int)(n * 0.95)];
    *p99  = a[(int)(n * 0.99)];
    *p999 = a[(int)((long long)n * 0.999)];
    *mx   = a[n - 1];
    double sum = 0;
    for (int i = 0; i < n; ++i) sum += a[i];
    *mean = sum / n;
}

#endif /* ACC_H */

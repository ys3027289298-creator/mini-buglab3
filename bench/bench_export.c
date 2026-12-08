#define _GNU_SOURCE
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "shortio.h"
#include "legacy_shortio.h"

static uint64_t ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

/* 最近秩百分位，返回一个真实样本值。 */
static uint64_t pct(const uint64_t *v, size_t n, double p) {
    size_t idx = (size_t)(p * (double)n);
    if (idx >= n) idx = n - 1;
    return v[idx];
}

/* 导出单位：4 KiB 记录，连续写 10 000 次。
 * old / new 分进程跑（参数 old|new），避免同进程缓存和分支预测互相污染。 */
int main(int argc, char **argv) {
    const size_t rec = 4096;
    const char *which = argc > 1 ? argv[1] : "new";
    int rounds = argc > 3 ? atoi(argv[3]) : 10000;
    const char *path = argv[2];
    int legacy = strcmp(which, "legacy") == 0;

    unsigned char *buf = malloc(rec);
    if (!buf) return 1;
    for (size_t i = 0; i < rec; i++) buf[i] = (unsigned char)(i * 7u + 3u);

    uint64_t *t = malloc(sizeof(uint64_t) * (size_t)rounds);
    if (!t) return 1;

    /* 预热，避免首次调用把缺页等一次性成本算进统计。 */
    for (int i = 0; i < 200; i++) {
        if (legacy) legacy_write_all(STDOUT_FILENO, buf, 0);
        else { size_t d = 0; write_all(STDOUT_FILENO, buf, 0, &d); }
    }

    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (fd < 0) { perror("open"); return 1; }
    for (int i = 0; i < rounds; i++) {
        uint64_t a = ns();
        if (legacy) {
            long w = legacy_write_all(fd, buf, rec);
            if (w != (long)rec) { fprintf(stderr, "legacy short write\n"); return 1; }
        } else {
            size_t done = 0;
            long w = write_all(fd, buf, rec, &done);
            if (w != (long)rec || done != rec) { fprintf(stderr, "write_all short write\n"); return 1; }
        }
        t[i] = ns() - a;
    }
    close(fd);
    unlink(path);
    qsort(t, (size_t)rounds, sizeof(uint64_t), cmp_u64);

    printf("bench_export: impl=%s rounds=%d record=%zu p50=%lluns p90=%lluns p99=%lluns max=%lluns\n",
           legacy ? "legacy" : "write_all", rounds, rec,
           (unsigned long long)pct(t, (size_t)rounds, .50),
           (unsigned long long)pct(t, (size_t)rounds, .90),
           (unsigned long long)pct(t, (size_t)rounds, .99),
           (unsigned long long)t[rounds - 1]);

    /* 阈值判定：导出 p99 不超过 12 ms。 */
    uint64_t p99 = pct(t, (size_t)rounds, .99);
    int ok = p99 <= 12000000ull;
    /* 额外开销：同样 4 KiB 写进 /dev/null，只比较函数体本身。
     * delta_p50_ns = 新实现 p50 - 旧实现 p50（同进程交替测量，相互做对照）。 */
    const char *devnull = "/dev/null";
    int fdn = open(devnull, O_WRONLY);
    uint64_t *ta = malloc(sizeof(uint64_t) * (size_t)rounds);
    uint64_t *tb = malloc(sizeof(uint64_t) * (size_t)rounds);
    if (fdn >= 0 && ta && tb) {
        for (int i = 0; i < rounds; i++) {
            uint64_t x = ns();
            long w = legacy_write_all(fdn, buf, rec);
            ta[i] = ns() - x;
            x = ns();
            size_t d = 0;
            w = write_all(fdn, buf, rec, &d);
            tb[i] = ns() - x;
            if (w != (long)rec || d != rec) { fprintf(stderr, "devnull short\n"); return 1; }
        }
        qsort(ta, (size_t)rounds, sizeof(uint64_t), cmp_u64);
        qsort(tb, (size_t)rounds, sizeof(uint64_t), cmp_u64);
        long long dp50 = (long long)pct(tb, (size_t)rounds, .50) - (long long)pct(ta, (size_t)rounds, .50);
        long long dp90 = (long long)pct(tb, (size_t)rounds, .90) - (long long)pct(ta, (size_t)rounds, .90);
        printf("BENCH_OVERHEAD devnull_p50_new=%llu devnull_p50_legacy=%llu devnull_p99_new=%llu devnull_p99_legacy=%llu delta_p50_ns=%lld delta_p99_ns=%lld\n",
               (unsigned long long)pct(tb, (size_t)rounds, .50),
               (unsigned long long)pct(ta, (size_t)rounds, .50),
               (unsigned long long)pct(tb, (size_t)rounds, .99),
               (unsigned long long)pct(ta, (size_t)rounds, .99), dp50,
               (long long)pct(tb, (size_t)rounds, .99) - (long long)pct(ta, (size_t)rounds, .99));
        close(fdn);
    }
    free(ta);
    free(tb);

    uint64_t p999 = pct(t, (size_t)rounds, .999);
    printf("BENCH impl=%s p50_ns=%llu p99_ns=%llu p999_ns=%llu p99_ok=%s\n",
           legacy ? "legacy" : "write_all",
           (unsigned long long)pct(t, (size_t)rounds, .50),
           (unsigned long long)p99, (unsigned long long)p999, ok ? "yes" : "NO");

    free(t);
    free(buf);
    return 0;
}

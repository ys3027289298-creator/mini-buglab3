/* 批读一万个文件的耗时对比。
 *
 * 固定同一批文件、同一台机器，分别链接旧实现与新实现，重复 R 次批读，
 * 输出每次批读耗时并统计 P50 / P99 / max。判定线：P99 <= 45 ms。
 *
 * NEW_API 宏选择接口：旧实现 read_many(paths, n, buf, sz)；
 * 新实现 read_many(paths, n, buf, sz, &stats)。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include "fdleak.h"

#define NFILES 10000
#define REPS 200
#define WARMUP 10

static double now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

static int cmp_double(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static void make_files(const char *dir, char **paths, char *storage) {
    for (int i = 0; i < NFILES; i++) {
        paths[i] = storage + i * 128;      /* 每格 128 字节 */
        snprintf(paths[i], 128, "%s/cfg_%05d", dir, i);
        int fd = open(paths[i], O_CREAT | O_WRONLY | O_TRUNC, 0644);
        if (fd < 0) { perror("create"); exit(1); }
        ssize_t w = write(fd, "enabled=true\nthreads=4\n", 23);
        (void)w;
        close(fd);
    }
    (void)storage;
}

int main(int argc, char **argv) {
    setbuf(stdout, NULL);
    const char *dir = argc > 1 ? argv[1] : "/tmp/buglab_bench";
    static char path_storage[NFILES][128];
    static char *paths[NFILES];
    make_files(dir, paths, (char *)path_storage);
    /* 建文件产生的脏页会在计时期间回写，制造长尾；先落盘并静置 */
    sync();
    usleep(300000);
    static char buf[256];

    /* 预热：把文件第一次进页缓存的开销排除在计时之外，旧/新同等待遇 */
    for (int r = 0; r < WARMUP; r++) {
#ifdef NEW_API
        read_many_stats_t st0;
        (void)read_many((const char **)paths, NFILES, buf, sizeof buf, &st0);
#else
        (void)read_many((const char **)paths, NFILES, buf, sizeof buf);
#endif
    }

    double times[REPS];
    for (int r = 0; r < REPS; r++) {
        double t0 = now_ms();
#ifdef NEW_API
        read_many_stats_t st;
        (void)read_many((const char **)paths, NFILES, buf, sizeof buf, &st);
#else
        (void)read_many((const char **)paths, NFILES, buf, sizeof buf);
#endif
        times[r] = now_ms() - t0;
    }
    qsort(times, REPS, sizeof(double), cmp_double);
    /* 最近秩法 P99：第 ceil(0.99*REPS) 个（1 起），样本数足够时排除极个别长尾 */
    int p99_rank = (int)(REPS * 0.99);
    if (p99_rank < 1) p99_rank = 1;
    if (p99_rank > REPS) p99_rank = REPS;
    printf("files=%d reps=%d p50=%.3fms p99=%.3fms max=%.3fms min=%.3fms\n",
           NFILES, REPS, times[REPS / 2], times[p99_rank - 1], times[REPS - 1], times[0]);
    printf("series_ms");
    for (int i = 0; i < REPS; i++) printf(" %.3f", times[i]);
    printf("\n");
    return 0;
}

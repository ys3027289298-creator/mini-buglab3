/* 生命周期逐次打开开销：统一句柄相对原生 open/read/close 的代价。
 *
 * 线上口径 2000 req/s、每请求 1~3 个配置；这里直接测每条路径的每文件开销，
 * 同一进程内交替跑，文件系统与页缓存影响对两者相同，差值即句柄分配代价。
 * 判定：每文件开销增量 <= 500ns（对应 45ms/10000 文件 = 4500ns 预算的 11%）。
 */
#define _DEFAULT_SOURCE
#include "fdlife.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define NFILES 10000
#define ROUNDS 12
#define WARMUP 3

static double now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e9 + (double)t.tv_nsec;
}

static int cmp_double(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static double median(double *v, int n) {
    qsort(v, (size_t)n, sizeof(double), cmp_double);
    return n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2;
}

/* 原生路径：open + read + close */
static void pass_raw(char **paths, char *buf, size_t n) {
    for (int i = 0; i < NFILES; i++) {
        int fd = open(paths[i], O_RDONLY);
        if (fd < 0) continue;
        ssize_t got = read(fd, buf, n);
        (void)got;
        close(fd);
    }
}

/* 生命周期路径：每次打开多一次句柄分配，关闭由生命周期负责 */
static void pass_lifecycle(char **paths, char *buf, size_t n) {
    for (int i = 0; i < NFILES; i++) {
        fdh_t h = fdlife_open_ro(paths[i], "bench");
        if (h == FDH_INVALID) continue;
        (void)fdlife_read(h, buf, n);
        fdlife_close(h);
    }
}

int main(int argc, char **argv) {
    const char *dir = argc > 1 ? argv[1] : "/tmp/buglab_life";
    static char storage[NFILES][128];
    static char *paths[NFILES];
    for (int i = 0; i < NFILES; i++) {
        paths[i] = storage[i];
        snprintf(paths[i], 128, "%s/lf_%05d", dir, i);
        int fd = open(paths[i], O_CREAT | O_WRONLY | O_TRUNC, 0644);
        if (fd < 0) { perror("create"); return 1; }
        ssize_t w = write(fd, "k=v\n", 4);
        (void)w;
        close(fd);
    }
    sync();
    usleep(200000);

    char buf[64];
    double raw_ms[ROUNDS], life_ms[ROUNDS];
    fdlife_init();

    for (int r = 0; r < WARMUP; r++) {
        pass_raw(paths, buf, sizeof buf);
        pass_lifecycle(paths, buf, sizeof buf);
    }
    for (int r = 0; r < ROUNDS; r++) {
        double t0 = now_ns();
        pass_raw(paths, buf, sizeof buf);
        raw_ms[r] = (now_ns() - t0) / 1e6;
        t0 = now_ns();
        pass_lifecycle(paths, buf, sizeof buf);
        life_ms[r] = (now_ns() - t0) / 1e6;
    }

    double r50 = median(raw_ms, ROUNDS);
    double l50 = median(life_ms, ROUNDS);
    double r_min = raw_ms[0], l_min = life_ms[0];
    for (int r = 1; r < ROUNDS; r++) {
        if (raw_ms[r] < r_min) r_min = raw_ms[r];
        if (life_ms[r] < l_min) l_min = life_ms[r];
    }
    double delta_ns = (l50 - r50) * 1e6 / NFILES;
    printf("files=%d rounds=%d\n", NFILES, ROUNDS);
    printf("raw_median_ms=%.3f lifecycle_median_ms=%.3f\n", r50, l50);
    printf("raw_min_ms=%.3f lifecycle_min_ms=%.3f\n", r_min, l_min);
    printf("per_file_delta_ns=%.1f\n", delta_ns);
    printf("criterion: per_file_delta_ns <= 500 : %s\n", delta_ns <= 500 ? "PASS" : "FAIL");
    printf("criterion: lifecycle_median_ms <= 45 : %s\n", l50 <= 45 ? "PASS" : "FAIL");
    return 0;
}

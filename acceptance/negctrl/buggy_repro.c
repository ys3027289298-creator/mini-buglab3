/*
 * buggy_repro.c —— 负面对照：逐字保留修复前的 reentrant.c 实现
 * （进程级全局缓冲 + pair_text 两次调用共用缓冲），用与正式验收
 * 相同的“不相交输入域 + snprintf 期望串”方法跑两线程，
 * 预期必须观测到大量不一致/串结果。
 *
 * 作用：证明 acceptance/reentrant_accept.c 的检查对该缺陷敏感，
 * 而不是“怎么跑都通过”的橡皮图章。
 *
 * 构建：gcc -O2 -I../../include buggy_repro.c -lpthread -o buggy_repro
 * 运行：./buggy_repro [每线程次数，默认 2000000]
 * 退出码恒为 0（它是演示/对照程序；run.sh 会检查碰撞数 > 0）。
 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ---- 以下两个函数与修复前 src/reentrant.c 完全一致 ---- */
static char g_buf[24];

const char *itoa_cached_bug(long v) {
    snprintf(g_buf, sizeof g_buf, "%ld", v);
    return g_buf;
}

const char *pair_text_bug(long a, long b) {
    /* 两次调用共用缓冲，第一次的结果被第二次覆盖 */
    const char *x = itoa_cached_bug(a);
    const char *y = itoa_cached_bug(b);
    static char out[64];
    snprintf(out, sizeof out, "%s|%s", x, y);
    return out;
}
/* ---- 旧实现结束 ---- */

typedef struct {
    int tid;
    long n;
    long stride;
    pthread_barrier_t *bar;
    long bad;
    long same_pair; /* 两次字段相同（"b|b" 型）的次数 */
} arg_t;

static void *worker(void *p) {
    arg_t *w = (arg_t *)p;
    char want[80];
    pthread_barrier_wait(w->bar);
    for (long i = 0; i < w->n; i++) {
        long a = (long)w->tid * w->stride + i;
        long b = a + 1;
        const char *got = pair_text_bug(a, b);
        snprintf(want, sizeof want, "%ld|%ld", a, b);
        if (strcmp(got, want) != 0) w->bad++;
        /* 形如 "X|X"：两个字段一样，正是题面“两次返回同一个值”的特征 */
        if (got[0] != '\0') {
            const char *bar = strchr(got, '|');
            if (bar && strcmp(got, bar + 1) == 0) w->same_pair++;
        }
    }
    return NULL;
}

int main(int argc, char **argv) {
    setbuf(stdout, NULL);
    long n = argc > 1 ? atol(argv[1]) : 2000000L;
    enum { T = 2 };
    pthread_t th[T];
    arg_t args[T];
    pthread_barrier_t bar;
    pthread_barrier_init(&bar, NULL, T);
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int t = 0; t < T; t++) {
        args[t].tid = t;
        args[t].n = n;
        args[t].stride = n + 1024;
        args[t].bar = &bar;
        args[t].bad = 0;
        args[t].same_pair = 0;
        pthread_create(&th[t], NULL, worker, &args[t]);
    }
    long bad = 0, same = 0;
    for (int t = 0; t < T; t++) {
        pthread_join(th[t], NULL);
        bad += args[t].bad;
        same += args[t].same_pair;
        printf("negctrl thread%d: calls=%ld bad=%ld same_field_pair=%ld\n",
               t, n, args[t].bad, args[t].same_pair);
    }
    pthread_barrier_destroy(&bar);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double wall = (double)(t1.tv_sec - t0.tv_sec)
                + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
    printf("negctrl SUMMARY: total_calls=%ld mismatches=%ld same_value_pairs=%ld wall=%.2fs\n",
           2 * n, bad, same, wall);
    if (bad > 0)
        printf("negctrl RESULT: BUG REPRODUCED (验收检查对缺陷敏感)\n");
    else
        printf("negctrl RESULT: no mismatch (对照未复现，需检查 harness)\n");
    return 0;
}

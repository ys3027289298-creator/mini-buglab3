/*
 * cbs_util.h —— callbackdel 验收驱动共用的小工具：
 * 失败计数、CHECK 宏、门控、CPU 亲和、延迟统计。
 * 只被 acceptance/ 下的单个驱动 .c 包含（每个驱动一个编译单元）。
 */
#ifndef CBS_UTIL_H
#define CBS_UTIL_H

#define _GNU_SOURCE

#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "callbackdel.h"

static _Atomic int g_failures = 0;
static _Atomic uint64_t g_log_seq = 0;

#define RECORD_FAIL(...)                                                     \
    do {                                                                     \
        atomic_fetch_add_explicit(&g_failures, 1, memory_order_relaxed);     \
        uint64_t seq = atomic_fetch_add_explicit(&g_log_seq, 1,              \
                                                  memory_order_relaxed);     \
        printf("  [FAIL#%llu] %s:%d: ", (unsigned long long)seq,             \
               __FILE__, __LINE__);                                          \
        printf(__VA_ARGS__);                                                 \
        printf("\n");                                                        \
        fflush(stdout);                                                      \
    } while (0)

#define CHECK(cond, ...)                                              \
    do {                                                               \
        if (!(cond)) RECORD_FAIL(__VA_ARGS__);                         \
    } while (0)

static int failures_total(void) {
    return atomic_load_explicit(&g_failures, memory_order_acquire);
}

/* 两态门控：回调在 gate_wait 上阻塞，主线程 gate_release 放行。 */
typedef struct {
    pthread_mutex_t m;
    pthread_cond_t  cv;
    int             released;
} gate_t;

static inline void gate_init(gate_t *g) {
    pthread_mutex_init(&g->m, NULL);
    pthread_cond_init(&g->cv, NULL);
    g->released = 0;
}

static inline void gate_wait(gate_t *g) {
    pthread_mutex_lock(&g->m);
    while (!g->released) pthread_cond_wait(&g->cv, &g->m);
    pthread_mutex_unlock(&g->m);
}

static inline void gate_release(gate_t *g) {
    pthread_mutex_lock(&g->m);
    g->released = 1;
    pthread_cond_broadcast(&g->cv);
    pthread_mutex_unlock(&g->m);
}

static inline void gate_destroy(gate_t *g) {
    pthread_mutex_destroy(&g->m);
    pthread_cond_destroy(&g->cv);
}

/* 尽力把当前线程绑到指定 CPU（WSL2 下有效；失败不影响正确性）。 */
static inline int pin_to_cpu(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    return sched_setaffinity(0, sizeof(set), &set);
}

static inline int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a;
    uint64_t y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

typedef struct {
    size_t   n;
    uint64_t min_ns, p50_ns, p90_ns, p99_ns, max_ns, mean_ns;
} latstat_t;

static inline latstat_t lat_compute(uint64_t *samples, size_t n) {
    latstat_t s;
    memset(&s, 0, sizeof(s));
    s.n = n;
    if (n == 0) return s;
    qsort(samples, n, sizeof(uint64_t), cmp_u64);
    uint64_t sum = 0;
    for (size_t i = 0; i < n; i++) sum += samples[i];
    s.min_ns  = samples[0];
    s.p50_ns  = samples[(n * 50) / 100];
    s.p90_ns  = samples[(n * 90) / 100];
    s.p99_ns  = samples[(n * 99) / 100 < n ? (n * 99) / 100 : n - 1];
    s.max_ns  = samples[n - 1];
    s.mean_ns = sum / n;
    return s;
}

static inline void lat_print(const char *label, const latstat_t *s) {
    printf("LAT %-10s n=%-6zu min=%5llu p50=%5llu p90=%5llu p99=%6llu "
           "max=%8llu mean=%5llu ns\n",
           label, s->n,
           (unsigned long long)s->min_ns, (unsigned long long)s->p50_ns,
           (unsigned long long)s->p90_ns, (unsigned long long)s->p99_ns,
           (unsigned long long)s->max_ns, (unsigned long long)s->mean_ns);
}

/* 自旋等待条件成立，超时返回 0。 */
static inline int wait_until(int (*pred)(void *), void *arg, uint64_t timeout_ns) {
    uint64_t deadline = cbs_now_ns() + timeout_ns;
    while (!pred(arg)) {
        if (cbs_now_ns() >= deadline) return 0;
        struct timespec ts = {0, 200000}; /* 200us */
        nanosleep(&ts, NULL);
    }
    return 1;
}

#endif /* CBS_UTIL_H */

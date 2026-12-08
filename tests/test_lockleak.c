/*
 * lockleak 验收：四份结果分开量
 *   [1] 出错之后再拿锁的返回检查
 *   [2] 混合压测的存活性（一万笔里混入一百笔出错）
 *   [3] 出错计数的可读性
 *   [4] 单笔处理的分位数（P99 <= 40us）
 */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "lockleak.h"

#define P99_BUDGET_US 40.0
#define WATCHDOG_S    15 /* 实现彻底坏掉时也不能让验收本身挂住 */

static acct_t g;

static int64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

/* 在给定绝对截止时间内 join；超时说明锁没被释放、线程还在等。 */
static int join_until(pthread_t t, struct timespec *deadline) {
    return pthread_timedjoin_np(t, NULL, deadline);
}

static void deadline_after(struct timespec *ts, int seconds) {
    clock_gettime(CLOCK_REALTIME, ts);
    ts->tv_sec += seconds;
}

/* 在给定时限内 join；超时说明锁没被释放、线程还在等。 */
static int join_with_timeout(pthread_t t, int seconds) {
    struct timespec ts;
    deadline_after(&ts, seconds);
    return join_until(t, &ts);
}

/* ---------------- [1] 出错之后再拿锁 ---------------- */

typedef struct {
    int same_thread_add; /* 出错线程自己再次拿锁的结果 */
    int other_thread_add; /* 另一线程能否拿到锁并完成一笔 */
} probe_t;

static void *probe_worker(void *arg) {
    probe_t *p = arg;
    acct_add(&g, 10);
    acct_add(&g, -1);                       /* 必走的出错分支 */
    p->same_thread_add = acct_add(&g, 10);  /* 出错之后同一线程再拿锁 */
    return NULL;
}

static void *probe_other(void *arg) {
    probe_t *p = arg;
    p->other_thread_add = acct_add(&g, 10); /* 返回 1 表示拿到锁并成功入账 */
    return NULL;
}

static int measure_lock_after_error(void) {
    acct_init(&g);
    probe_t p = {0, 0};

    pthread_t a, b;
    pthread_create(&a, NULL, probe_worker, &p);
    int joined_a = join_with_timeout(a, 1); /* 出错线程自己卡住也不会拖死测试 */

    int joined_b = -1;
    if (joined_a == 0) {
        pthread_create(&b, NULL, probe_other, &p);
        joined_b = join_with_timeout(b, 1);
    }

    int pass = joined_a == 0 && joined_b == 0 && p.same_thread_add == 1 &&
               p.other_thread_add == 1;
    printf("lockleak[1] lock-after-error: same_thread_add=%d other_thread_add=%d "
           "same_thread_joined=%d (expect 1 1 0) => %s\n",
           p.same_thread_add, p.other_thread_add,
           joined_a == ETIMEDOUT ? -1 : joined_a, pass ? "PASS" : "FAIL");
    if (joined_a == ETIMEDOUT) {
        /* 出错线程仍持锁：用超时 join 避免测试本身卡死。 */
        printf("lockleak[1] first thread is still blocked on the mutex\n");
    }
    if (joined_a == 0 && joined_b == 0) {
        acct_destroy(&g); /* 还有线程可能等在锁上时销毁是未定义行为 */
    }
    return pass;
}

/* ---------------- [2] 混合压测的存活性 ---------------- */

#define NTHREADS   8
#define OPS_TOTAL  10000
#define ERRS_TOTAL 100 /* 每 100 笔里 1 笔出错 */

typedef struct {
    _Atomic int *next;
    long ok_count;
    long err_count;
} stress_t;

static void *stress_worker(void *arg) {
    stress_t *s = arg;
    for (;;) {
        int i = atomic_fetch_add(s->next, 1);
        if (i >= OPS_TOTAL) break;
        long amount = (i % (OPS_TOTAL / ERRS_TOTAL) == 0) ? -1 : 10;
        int rc = acct_add(&g, amount);
        if (rc) s->ok_count++;
        else    s->err_count++;
    }
    return NULL;
}

static int measure_stress(void) {
    acct_init(&g);

    _Atomic int next = 0;
    stress_t st[NTHREADS] = {{0}};
    pthread_t th[NTHREADS];
    int64_t t0 = now_ns();
    for (int i = 0; i < NTHREADS; i++) {
        st[i].next = &next;
        pthread_create(&th[i], NULL, stress_worker, &st[i]);
    }

    int stuck = 0;
    struct timespec deadline;
    deadline_after(&deadline, 5); /* 全体共享一个截止时间，失败也不会拖成长测试 */
    for (int i = 0; i < NTHREADS; i++) {
        if (join_until(th[i], &deadline) == ETIMEDOUT) stuck++;
    }
    int64_t elapsed_us = (now_ns() - t0) / 1000;

    long done = 0, errs = 0;
    for (int i = 0; i < NTHREADS; i++) {
        done += st[i].ok_count + st[i].err_count;
        errs += st[i].err_count;
    }
    if (stuck != 0) {
        /* 还有线程持锁：计数/余额读不出来，先报存活性失败再返回。 */
        printf("lockleak[2] stress: ops=%ld errors=%ld stuck=%d elapsed=%lldus => FAIL\n",
               done, errs, stuck, (long long)elapsed_us);
        return 0; /* 仍被持锁，不能 destroy */
    }
    int readable_after = acct_errors(&g); /* 压测结束之后计数仍然可读 */
    long balance = acct_balance(&g);

    /* 压测之后服务继续可用 */
    int resume = acct_add(&g, 10) == 1 && acct_add(&g, 10) == 1;

    long expect_ok = OPS_TOTAL - ERRS_TOTAL;
    long expect_balance = expect_ok * 10;
    int pass = stuck == 0 && done == OPS_TOTAL && errs == ERRS_TOTAL &&
               readable_after == ERRS_TOTAL && balance == expect_balance &&
               resume;
    printf("lockleak[2] stress: threads=%d ops=%ld errors=%ld stuck=%d "
           "balance=%ld readable_errors=%d resume=%d elapsed=%lldus "
           "(expect ops=%d errors=%ld balance=%ld stuck=0) => %s\n",
           NTHREADS, done, errs, stuck, balance, readable_after, resume,
           (long long)elapsed_us, OPS_TOTAL, (long)ERRS_TOTAL, expect_balance,
           pass ? "PASS" : "FAIL");
    acct_destroy(&g);
    return pass;
}

/* ---------------- [3] 出错计数的可读性 ---------------- */

typedef struct {
    int errors_after_one_error;
    int errors_after_many;
} count_t;

static void *count_worker(void *arg) {
    count_t *c = arg;
    for (int i = 0; i < 5; i++) acct_add(&g, 10);
    acct_add(&g, -1);                 /* 一笔错 */
    c->errors_after_one_error = acct_errors(&g);
    for (int i = 0; i < 5; i++) acct_add(&g, -1); /* 再五笔错 */
    c->errors_after_many = acct_errors(&g);
    return NULL;
}

static int measure_errors_readable(void) {
    acct_init(&g);
    count_t c = {0, 0};
    pthread_t th;
    pthread_create(&th, NULL, count_worker, &c);
    int joined = join_with_timeout(th, 1); /* 计数读不出来就会等在这里 */

    int pass = joined == 0 && c.errors_after_one_error == 1 &&
               c.errors_after_many == 6;
    printf("lockleak[3] errors-readable: after_1=%d after_6=%d read_joined=%d "
           "(expect 1 6 0) => %s\n",
           c.errors_after_one_error, c.errors_after_many,
           joined == ETIMEDOUT ? -1 : joined, pass ? "PASS" : "FAIL");
    if (joined == 0) {
        acct_destroy(&g); /* 线程没退出时销毁锁是未定义行为 */
    }
    return pass;
}

/* ---------------- [4] 单笔处理的分位数 ---------------- */

#define LAT_OPS     100000
#define LAT_ERRORS  1000 /* 1% 走出错分支 */

static int cmp_ns(const void *a, const void *b) {
    int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return (x > y) - (x < y);
}

static double pct_us(const int64_t *sorted, int n, double q) {
    int idx = (int)(q * (double)(n - 1) + 0.5);
    return (double)sorted[idx] / 1000.0;
}

static int measure_latency(void) {
    acct_init(&g);
    int64_t *samples = malloc(sizeof(int64_t) * LAT_OPS);
    if (!samples) return 0;

    for (int i = 0; i < LAT_OPS; i++) {
        long amount = (i % (LAT_OPS / LAT_ERRORS) == 0) ? -1 : 10;
        int64_t t0 = now_ns();
        acct_add(&g, amount);
        samples[i] = now_ns() - t0;
    }

    qsort(samples, LAT_OPS, sizeof(int64_t), cmp_ns);
    double p50  = pct_us(samples, LAT_OPS, 0.50);
    double p95  = pct_us(samples, LAT_OPS, 0.95);
    double p99  = pct_us(samples, LAT_OPS, 0.99);
    double p999 = pct_us(samples, LAT_OPS, 0.999);
    double max  = (double)samples[LAT_OPS - 1] / 1000.0;
    int pass = p99 <= P99_BUDGET_US;

    printf("lockleak[4] latency: ops=%d errors=%d p50=%.3fus p95=%.3fus "
           "p99=%.3fus p99.9=%.3fus max=%.3fus budget=%.0fus => %s\n",
           LAT_OPS, LAT_ERRORS, p50, p95, p99, p999, max, P99_BUDGET_US,
           pass ? "PASS" : "FAIL");
    free(samples);
    acct_destroy(&g);
    return pass;
}

static void watchdog_expired(int sig) {
    (void)sig;
    /* 只在测试进程里用；stdout 未缓冲（setbuf），_exit 不会丢输出。 */
    static const char msg[] =
        "lockleak: watchdog expired (lock still held?) => FAIL\n";
    write(STDOUT_FILENO, msg, sizeof msg - 1);
    _exit(2);
}

int main(void) {
    setbuf(stdout, NULL);
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = watchdog_expired;
    sigaction(SIGALRM, &sa, NULL);
    alarm(WATCHDOG_S); /* 时长覆盖一遍正常测量，坏实现则被它掐断 */
    int m1 = measure_lock_after_error();
    int m2 = measure_stress();
    int m3 = measure_errors_readable();
    int m4 = measure_latency();
    int pass = m1 & m2 & m3 & m4;
    printf("lockleak: overall=%s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 1;
}

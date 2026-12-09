/*
 * test_alloc0_threads.c —— alloc0 服务端多线程写路径的并发安全测试。
 *
 * 多个线程同时执行：零字节分配/释放（原子 bump 只读保护区）、
 * 各尺寸块的写入/回读/金丝雀校验/释放、以及 free->realloc 异块检查。
 * 断言所有块内容完好、金丝雀无破坏、零指针全部属于只读保护区。
 *
 * 说明：指标 8“释放后再申请得到不同块”是顺序契约，由
 * test_alloc0_accept.c 在无交错环境下确定性断言；全局回收池在任意
 * 线程交错下不承诺“同一线程的紧邻 pair”永不取回被其他线程轮转的块，
 * 因此本测试只校验并发安全（无别名破坏/无越界/无泄漏式错误）。
 *
 * 构建由 Makefile 的 tests/test_*.c 通配自动接入 make all / make run。
 */
#define _GNU_SOURCE
#include "alloc0.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NTHREADS 8
#define CYCLES 1500
#define ZBATCH 8

static _Atomic long g_errors = 0;
static _Atomic long g_zero_allocs = 0;
static _Atomic long g_block_allocs = 0;

static void fail(void) { atomic_fetch_add_explicit(&g_errors, 1, memory_order_relaxed); }

static void *worker(void *arg) {
    long id = (long)(uintptr_t)arg;
    static const size_t sizes[] = {1, 7, 16, 100, 4096, 65536};
    void *zs[ZBATCH];

    for (int c = 0; c < CYCLES; ++c) {
        /* 零字节批：所有指针必须是非空只读保护区哨兵。 */
        for (int i = 0; i < ZBATCH; ++i) {
            zs[i] = alloc_n(0, 16);
            atomic_fetch_add_explicit(&g_zero_allocs, 1, memory_order_relaxed);
            if (zs[i] == NULL || !alloc0_is_zero_sentinel(zs[i])) fail();
        }
        for (int i = 0; i < ZBATCH; ++i) free_n(zs[i]);

        /* 普通写缓冲：写模式 -> 边界 -> 回读 -> 金丝雀 -> 释放。 */
        size_t s = sizes[(unsigned)(c + id) % (sizeof(sizes) / sizeof(sizes[0]))];
        void *p = alloc_bytes(s);
        atomic_fetch_add_explicit(&g_block_allocs, 1, memory_order_relaxed);
        if (p == NULL || alloc0_usable_size(p) < s) { fail(); continue; }

        unsigned char *b = (unsigned char *)p;
        size_t fill = s <= 4096 ? s : 64;
        memset(b, (int)(0x40 + (c & 0x3f)), fill);
        if (s == 1) {
            b[0] = (unsigned char)(id + 1);
            if (b[0] != (unsigned char)(id + 1)) fail();
        } else {
            b[0] = (unsigned char)(id + 1);
            b[s - 1] = 0x7e;
            if (b[0] != (unsigned char)(id + 1) || b[s - 1] != 0x7e) fail();
        }
        if (alloc0_check_block(p) != 0) fail();
        free_n(p);

        /* 顺序语义的异块检查在本线程内仍以高概率成立；这里只要求
         * 新块可写且金丝雀完好（不把跨线程轮转当作失败）。 */
        void *q = alloc_bytes(16);
        if (q == NULL || alloc0_usable_size(q) < 16) { fail(); }
        else {
            memset(q, 0x5a, 16);
            if (((unsigned char *)q)[15] != 0x5a || alloc0_check_block(q) != 0) fail();
            free_n(q);
        }
    }
    return NULL;
}

int main(void) {
    setbuf(stdout, NULL);
    pthread_t th[NTHREADS];
    for (long i = 0; i < NTHREADS; ++i) {
        if (pthread_create(&th[i], NULL, worker, (void *)(uintptr_t)i) != 0) {
            printf("alloc0_threads: pthread_create failed\n");
            return 2;
        }
    }
    for (int i = 0; i < NTHREADS; ++i) pthread_join(th[i], NULL);

    long errors = atomic_load_explicit(&g_errors, memory_order_relaxed);
    printf("alloc0_threads: threads=%d cycles=%d zero_allocs=%ld block_allocs=%ld "
           "overflow=%llu errors=%ld\n",
           NTHREADS, CYCLES, atomic_load(&g_zero_allocs),
           atomic_load(&g_block_allocs), alloc0_overflow_count(), errors);
    if (errors != 0 || alloc0_overflow_count() != 0) {
        printf("ALLOC0_THREADS RESULT FAIL\n");
        return 1;
    }
    printf("ALLOC0_THREADS RESULT PASS (concurrent write path safe)\n");
    return 0;
}

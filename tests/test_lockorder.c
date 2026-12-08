#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <pthread.h>
#include "lockorder.h"

/* 拆内层修复的回归测试：
 *  - 单次混合嵌套路径必须走完（修复前在此自死锁，timeout 会杀掉本进程）；
 *  - 多线程高频重复同样的外层+held 内层路径，不得死锁、计数不得丢失。 */

static two_locks_t g_t;

static void *worker(void *arg) {
    long iters = (long)(uintptr_t)arg;
    for (long i = 0; i < iters; i++) {
        nest_locked(&g_t);
        /* 单锁路径也走一遍，验证 A-only 外层入口与对应 held 内层体 */
        lock_a_only(&g_t);
        nest_step_a_held(&g_t); /* 前提：已持有 A */
        unlock_a(&g_t);
    }
    return NULL;
}

int main(void) {
    setbuf(stdout, NULL);
    two_init(&g_t);

    printf("lockorder: before nested\n");
    nest_locked(&g_t);
    printf("lockorder: after nested, work_count=%ld\n", two_work_count(&g_t));
    if (two_work_count(&g_t) != 1) {
        printf("lockorder: FAIL unexpected work_count\n");
        return 1;
    }

    enum { NTH = 8, ITERS = 20000 };
    pthread_t th[NTH];
    for (int i = 0; i < NTH; i++)
        if (pthread_create(&th[i], NULL, worker, (void *)(uintptr_t)ITERS) != 0) {
            printf("lockorder: FAIL pthread_create\n");
            return 1;
        }
    for (int i = 0; i < NTH; i++) pthread_join(th[i], NULL);

    /* 每个 worker：nest_locked 一次 + A-only 段里 nest_step 一次 => 2*ITERS */
    long expect = 1 + (long)NTH * ITERS * 2;
    long got = two_work_count(&g_t);
    printf("lockorder: concurrent done work_count=%ld expect=%ld\n", got, expect);
    two_destroy(&g_t);

    if (got != expect) {
        printf("lockorder: FAIL lost updates\n");
        return 1;
    }
    printf("lockorder: PASS (acyclic hierarchy A->B, split inner locked core)\n");
    return 0;
}

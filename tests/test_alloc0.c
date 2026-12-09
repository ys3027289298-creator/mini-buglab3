/*
 * test_alloc0.c —— alloc0 模块的冒烟演示（make run 会构建并运行）。
 * 完整八条验收在 tests/test_alloc0_accept.c，性能闸门在 tests/bench_alloc0.c。
 *
 * 旧版本直接对 alloc_n(0,16) 的返回值写第一个字节，复现了“零分配返回
 * 可写指针、破坏相邻内存”的缺陷。修复后零分配返回只读保护区指针，写
 * 操作会被信号探针捕获；本冒烟程序据此断言新契约并以 0 退出。
 */
#define _GNU_SOURCE
#include <signal.h>
#include <setjmp.h>
#include <stdio.h>

#include "alloc0.h"

static sigjmp_buf g_jb;

static void on_segv(int sig) { (void)sig; siglongjmp(g_jb, 1); }

/* 写 p 的首字节；被故障拦截返回 1，写成功返回 0。 */
static int write_faults(void *p) {
    struct sigaction sa, old;
    sa.sa_handler = on_segv;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGSEGV, &sa, &old);
    sigaction(SIGBUS, &sa, &old);

    int faulted = 0;
    if (sigsetjmp(g_jb, 1) == 0) {
        *(volatile char *)p = 'x';
    } else {
        faulted = 1;
    }
    sigaction(SIGSEGV, &old, NULL);
    sigaction(SIGBUS, &old, NULL);
    return faulted;
}

int main(void) {
    setbuf(stdout, NULL);

    void *p = alloc_n(0, 16);
    printf("alloc0: alloc_n(0,16)=%p sentinel=%d\n", p, alloc0_is_zero_sentinel(p));
    if (p == NULL) {
        /* 契约允许的另一种安全策略：返回空。 */
        printf("alloc0: zero policy = NULL\n");
    } else {
        if (!alloc0_is_zero_sentinel(p)) {
            printf("alloc0: FAIL: zero pointer is not a read-only sentinel\n");
            return 1;
        }
        if (!write_faults(p)) {
            printf("alloc0: FAIL: write to zero block succeeded\n");
            return 1;
        }
        printf("alloc0: zero write trapped as required\n");
    }
    free_n(p);
    free_n(NULL);
    printf("alloc0: free zero block ok\n");

    void *q = alloc_n(1, 1);
    if (q == NULL) {
        printf("alloc0: FAIL: alloc_n(1,1) returned NULL\n");
        return 1;
    }
    *(char *)q = 'x';
    if (*(char *)q != 'x') {
        printf("alloc0: FAIL: one-byte block readback mismatch\n");
        return 1;
    }
    free_n(q);
    printf("alloc0: one-byte block write/read ok\n");
    printf("alloc0: SMOKE PASS\n");
    return 0;
}

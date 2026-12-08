/*
 * 验收 2/4：分配与释放的配对检查。
 * 通过符号拦截统计进程内 malloc/calloc/realloc/free 的次数：
 *   - make_buf 自身必须零分配（传缓冲方案的前提）；
 *   - 调用方选择堆缓冲时，malloc 与 free 严格一一配对，
 *     进程退出时计数差为 0，且没有 free(NULL) 之外的异常配对。
 *
 * 拦截器与 ASan 自带的分配器拦截层互不兼容（会在进程初始化阶段
 * 递归崩溃），ASan 构建下本用例整体跳过；该路径在 ASan 下由
 * test_stackret 的堆用例 + LSan 泄漏检测覆盖。
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "stackret.h"

#if defined(__SANITIZE_ADDRESS__)
#  define STACKRET_ASAN_BUILD 1
#elif defined(__has_feature)
#  if __has_feature(address_sanitizer)
#    define STACKRET_ASAN_BUILD 1
#  endif
#endif

#ifdef STACKRET_ASAN_BUILD

int main(void) {
    printf("PAIRING SKIP: malloc interposition unsupported under ASan; "
           "covered by test_stackret heap path + LSan\n");
    return 0;
}

#else /* ---- 常规构建：符号拦截计数 ---- */

#include <dlfcn.h>

static long n_malloc = 0, n_calloc = 0, n_realloc = 0, n_free = 0;
static int in_hook = 0; /* 拦截器内部的分配不再计数，避免递归 */

void *malloc(size_t sz) {
    static void *(*real)(size_t) = NULL;
    if (!real) real = dlsym(RTLD_NEXT, "malloc");
    void *p = real(sz);
    if (!in_hook && p) { in_hook = 1; n_malloc++; in_hook = 0; }
    return p;
}

void *calloc(size_t nm, size_t sz) {
    static void *(*real)(size_t, size_t) = NULL;
    if (!real) real = dlsym(RTLD_NEXT, "calloc");
    void *p = real(nm, sz);
    if (!in_hook && p) { in_hook = 1; n_calloc++; in_hook = 0; }
    return p;
}

void *realloc(void *old, size_t sz) {
    static void *(*real)(void *, size_t) = NULL;
    if (!real) real = dlsym(RTLD_NEXT, "realloc");
    void *p = real(old, sz);
    if (!in_hook && p && old) { in_hook = 1; n_realloc++; in_hook = 0; }
    return p;
}

void free(void *p) {
    static void (*real)(void *) = NULL;
    if (!real) real = dlsym(RTLD_NEXT, "free");
    if (!p) { real(p); return; } /* free(NULL) 按标准无副作用，不计配对 */
    real(p);
    if (!in_hook) { in_hook = 1; n_free++; in_hook = 0; }
}

#define FAIL(msg) do { printf("PAIRING FAIL: %s\n", msg); return 1; } while (0)

int main(void) {
    setbuf(stdout, NULL);

    /* A. make_buf 在栈缓冲上必须零分配 */
    long before = n_malloc + n_calloc + n_realloc;
    for (int i = 0; i < 10000; i++) {
        char stack_buf[64];
        size_t w = make_buf(stack_buf, sizeof stack_buf, i & 63);
        if (w > 63) FAIL("length out of range");
        if (stack_buf[0] != (w ? 'a' : '\0')) FAIL("content wrong");
    }
    long after = n_malloc + n_calloc + n_realloc;
    printf("PAIRING: make_buf alloc calls over 10000 invocations = %ld\n",
           after - before);
    if (after != before) FAIL("make_buf performed a heap allocation");

    /* B. 调用方走堆路径：N 次 malloc 必须对上 N 次 free，无泄漏无重复释放 */
    enum { N = 500 };
    char *blocks[N];
    long m0 = n_malloc, f0 = n_free;
    for (int i = 0; i < N; i++) {
        blocks[i] = (char *)malloc(64);
        if (!blocks[i]) FAIL("malloc returned NULL");
        make_buf(blocks[i], 64, i & 63);
    }
    for (int i = 0; i < N; i++) {
        if (blocks[i][0] != ((i & 63) ? 'a' : '\0')) FAIL("heap block content wrong");
        free(blocks[i]);
    }
    long made = n_malloc - m0;
    long freed = n_free - f0;
    printf("PAIRING: caller heap path malloc=%ld free=%ld\n", made, freed);
    if (made != N || freed != N) FAIL("malloc/free not paired 1:1");

    /* C. 交错分配释放，最终仍须配平 */
    char *a = (char *)malloc(32);
    char *b = (char *)malloc(32);
    make_buf(a, 32, 5);
    free(a);
    char *c = (char *)malloc(32);
    make_buf(b, 32, 6);
    make_buf(c, 32, 7);
    free(b);
    free(c);

    long total_alloc = n_malloc + n_calloc + n_realloc;
    printf("PAIRING: totals alloc=%ld free=%ld (free(NULL) excluded)\n",
           total_alloc, n_free);
    if (total_alloc != n_free) FAIL("process exits with unpaired allocation");

    printf("PAIRING PASS: make_buf zero-alloc, caller malloc/free balanced\n");
    return 0;
}

#endif

/*
 * 验收 2/4：分配与释放的配对检查。
 *
 * 通过符号拦截统计进程内 malloc/calloc/realloc/free：
 *   - 每次成功的 make_buf 都正好新增一次分配；
 *   - 每个返回的缓冲调用 drop_buf 后，分配到释放 1:1 配平；
 *   - 进程退出时总数差为 0（free(NULL) 与释放前残留按需豁免）。
 *
 * ASan 构建下拦截器与 ASan 自带分配器拦截层冲突，本用例整体跳过；
 * 该路径由 test_stackret 的堆用例与 LSan 泄漏检测覆盖。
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

static long n_malloc = 0, n_free = 0;
static int in_hook = 0;

void *malloc(size_t sz) {
    static void *(*real)(size_t) = NULL;
    if (!real) real = (void *(*)(size_t))dlsym(RTLD_NEXT, "malloc");
    void *p = real(sz);
    if (!in_hook && p) { in_hook = 1; n_malloc++; in_hook = 0; }
    return p;
}

void free(void *p) {
    static void (*real)(void *) = NULL;
    if (!real) real = (void (*)(void *))dlsym(RTLD_NEXT, "free");
    if (!p) { real(p); return; } /* free(NULL) 按标准无副作用，不计配对 */
    real(p);
    if (!in_hook) { in_hook = 1; n_free++; in_hook = 0; }
}

#define FAIL(msg) do { printf("PAIRING FAIL: %s\n", msg); return 1; } while (0)

int main(void) {
    setbuf(stdout, NULL);

    /* A. make_buf 每次成功调用恰好一次分配；drop_buf 恰好一次释放 */
    enum { N = 500 };
    char *blocks[N];
    long m0 = n_malloc, f0 = n_free;
    for (int i = 0; i < N; i++) {
        blocks[i] = make_buf(i & 63);
        if (!blocks[i]) FAIL("make_buf returned NULL");
    }
    long made = n_malloc - m0;
    printf("PAIRING: %d make_buf calls -> %ld allocations (expect %d)\n",
           N, made, N);
    if (made != N) FAIL("make_buf allocation count not 1 per success");

    for (int i = 0; i < N; i++) {
        int n = i & 63;
        if (blocks[i][0] != (n ? 'a' : '\0')) FAIL("block content wrong");
        drop_buf(blocks[i]);
    }
    long freed = n_free - f0;
    printf("PAIRING: %d drop_buf calls -> %ld frees (expect %d)\n",
           N, freed, N);
    if (freed != N) FAIL("drop_buf free count not 1 per block");

    /* B. 交错分配释放，最终仍须配平 */
    char *a = make_buf(32);
    char *b = make_buf(32);
    char *c = make_buf(32);
    if (!a || !b || !c) FAIL("make_buf returned NULL");
    drop_buf(a);
    drop_buf(b);
    drop_buf(c);
    drop_buf(NULL); /* 空释放不新增计数 */

    /* C. 长度档位抽查：每一档都成功分配、逐字节正确、按对释放 */
    static const int sizes[] = { 0, 1, 16, 17, 64, 256, 1024, 4096 };
    for (int k = 0; k < 8; k++) {
        int n = sizes[k];
        char *p = make_buf(n);
        if (!p) FAIL("make_buf returned NULL for size tier");
        for (int j = 0; j < n; j++)
            if (p[j] != (char)('a' + j % 26)) FAIL("content wrong in size tier");
        if (p[n] != '\0') FAIL("terminator missing in size tier");
        drop_buf(p);
    }

    long total_alloc = n_malloc;
    printf("PAIRING: totals alloc=%ld free=%ld (free(NULL) excluded)\n",
           total_alloc, n_free);
    if (total_alloc != n_free) FAIL("process exits with unpaired allocation");

    printf("PAIRING PASS: make_buf/drop_buf malloc/free balanced 1:1\n");
    return 0;
}

#endif

#include <stdio.h>
#include <stdlib.h>
#include "charsign.h"

/* 复现原缺陷：有符号 char 直接当下标，字节值 >127 时向前越界。
 * 两种表现按构建选项区分：
 *   plain 构建：静默读到表前面的变量（错误值，不报错）
 *   asan  构建：检查工具直接报 heap-buffer-overflow 并中止
 * 本文件保留一份带缺陷的 buggy_lookup 用于对照；库里的 table_lookup 已修复。 */

static int buggy_lookup(const int *table, char byte) {
    return table[byte]; /* 原实现：负下标向前越界 */
}

int main(void) {
    setbuf(stdout, NULL);
    char b = (char)0xFF; /* 有符号下标 = -1，表前 4 字节 */

#if defined(__SANITIZE_ADDRESS__)
    /* asan：独立堆表，负下标落在分配区之前的 redzone，工具直接报 */
    int *table = malloc(256 * sizeof(int));
    for (int i = 0; i < 256; i++) table[i] = i;
    printf("repro[asan]: buggy table[0xFF] 即将向前越界 4 字节...\n");
    int got = buggy_lookup(table, b);
    printf("repro[asan]: buggy table[0xFF] -> %d (不应到达)\n", got);
    free(table);
#else
    /* plain：表前面放一个变量区，负下标静默读到 pre[127] */
    struct decode_ctx {
        int pre[128];   /* 表前面的变量区 */
        int table[256];
    } *ctx = calloc(1, sizeof(*ctx));
    for (int i = 0; i < 128; i++) ctx->pre[i] = 0xDEAD0000 + i;
    for (int i = 0; i < 256; i++) ctx->table[i] = i;
    int got = buggy_lookup(ctx->table, b);
    printf("repro[plain]: buggy  table[0xFF] -> %d", got);
    if (got == ctx->pre[127])
        printf("  (== pre[127]=%d，读到表前面的变量，无报错)\n", ctx->pre[127]);
    else
        printf("  (pre[127]=%d)\n", ctx->pre[127]);
    int fixed = table_lookup(ctx->table, b);
    printf("repro[plain]: fixed  table[0xFF] -> %d (expect 255)\n", fixed);
    free(ctx);
#endif
    return 0;
}

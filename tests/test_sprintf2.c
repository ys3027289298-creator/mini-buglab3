#include <stdio.h>
#include <string.h>
#include <limits.h>
#include "sprintf2.h"

/*
 * sprintf2 契约测试（新容量语义）：
 *  - 旧复现输入（长记录名 + 8 字节栈缓冲）不再写穿；
 *  - 短记录与旧 sprintf 输出逐字节一致；
 *  - 返回值 == 实际写入字节数 == strlen(out)；
 *  - 容量边界、cap=0、非法参数、截断标志。
 */
static int failures = 0;

static void check(const char *what, int ok) {
    printf("sprintf2: %-34s %s\n", what, ok ? "OK" : "FAIL");
    if (!ok) {
        failures++;
    }
}

int main(void) {
    setbuf(stdout, NULL);

    /* 1. 任务中的原始复现：43 字节的行写进 8 字节缓冲（旧实现栈粉碎）。 */
    row_t long_row = {42, "a_reasonably_long_name_for_testing", 3.14159};
    char small[8];
    memset(small, 0x5a, sizeof small);
    int n = row_format(&long_row, small, sizeof small);
    printf("sprintf2: long case wrote=%d cap=%zu out='%s'\n", n, sizeof small, small);
    check("long into cap=8 returns 7", n == 7);
    check("cap=8 keeps exact prefix '42,a_re'", strcmp(small, "42,a_re") == 0);
    check("terminator inside buffer", small[7] == '\0');

    /* 容量外的金丝雀字节必须原样保留（任何越界写都会被发现）。 */
    char guard[24];
    memset(guard, 0x5a, sizeof guard);
    int nguard = row_format(&long_row, guard, 8);
    check("cap=8 write stays in bounds (canary)",
          nguard == 7 && guard[7] == '\0' &&
          (unsigned char)guard[8] == 0x5a && (unsigned char)guard[23] == 0x5a);

    /* 2. 短记录：与旧实现 sprintf 逐字节一致，返回值为实际长度。 */
    row_t short_row = {7, "alice", 12.5};
    char got[128], ref[128];
    int ng = row_format(&short_row, got, sizeof got);
    int nr = sprintf(ref, "%d,%s,%.3f", short_row.id, short_row.name, short_row.score);
    printf("sprintf2: short got='%s' (%d) ref='%s' (%d)\n", got, ng, ref, nr);
    check("short return == strlen(out)", ng == (int)strlen(got));
    check("short return == old expected length", ng == nr);
    check("short output byte-identical to old", strcmp(got, ref) == 0);

    /* 3. 容量边界：完整行 "7,alice,12.500" 共 14 字节。 */
    char buf[16];
    int nfit = row_format(&short_row, buf, 15); /* 14 内容 + NUL */
    check("cap=15 exact fit returns 14", nfit == 14 && strcmp(buf, "7,alice,12.500") == 0);
    int ncut = row_format(&short_row, buf, 14); /* 只放得下 13 内容 */
    check("cap=14 truncates to 13", ncut == 13 && strcmp(buf, "7,alice,12.50") == 0);
    int none = row_format(&short_row, buf, 1);  /* 只有 NUL 的位置 */
    check("cap=1 writes empty string", none == 0 && buf[0] == '\0');
    int zero = row_format(&short_row, buf, 0);
    check("cap=0 returns 0", zero == 0);

    /* 4. 非法参数：只有真正的调用错误才返回 -1；截断不是错误。 */
    check("NULL row returns -1", row_format(NULL, buf, sizeof buf) == -1);
    check("NULL out with cap>0 returns -1", row_format(&short_row, NULL, 16) == -1);

    /* 5. row_format_ex 的截断标志与返回值。 */
    int truncated = -1;
    int ne = row_format_ex(&long_row, small, sizeof small, &truncated);
    check("ex: truncated flag set, len=7", ne == 7 && truncated == 1);
    int truncated2 = 1;
    char big[128];
    int ne2 = row_format_ex(&short_row, big, sizeof big, &truncated2);
    check("ex: short record returns full length", ne2 == nr);
    check("ex: short record not truncated", truncated2 == 0);

    /* 6. 极端标量：INT_MIN / 负零 / 特殊浮点也不越界、不崩溃。 */
    row_t edge = {INT_MIN, "", -0.0};
    char eb[32];
    int en = row_format(&edge, eb, sizeof eb);
    printf("sprintf2: edge wrote=%d out='%s'\n", en, eb);
    check("INT_MIN/empty-name/-0 bounded", en > 0 && en < (int)sizeof eb && eb[en] == '\0');

    /* 普通负 id 必须输出真正的绝对值（曾因误取位模式打成 -4294967295 类）。 */
    row_t neg = {-12345, "n", 1.0};
    char negbuf[64];
    int nneg = row_format(&neg, negbuf, sizeof negbuf);
    printf("sprintf2: negative-id wrote=%d out='%s'\n", nneg, negbuf);
    check("normal negative id exact", nneg == 14 && strcmp(negbuf, "-12345,n,1.000") == 0);

    row_t nan_row = {1, "nan-case", 0.0 / 0.0};
    char nb[64];
    int nn = row_format(&nan_row, nb, sizeof nb);
    printf("sprintf2: nan wrote=%d out='%s'\n", nn, nb);
    check("NaN case bounded and terminated", nn > 0 && nb[nn] == '\0');

    printf("sprintf2: %s, %d failure(s)\n", failures == 0 ? "ALL PASS" : "FAILED", failures);
    return failures == 0 ? 0 : 1;
}

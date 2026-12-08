/*
 * 验收 1/2：tail_at 的全序号逐值比对 + 零/负数/超界边界检查。
 *
 * 参考实现独立于 src/negindex.c，按同一套入口归一化规则直接写：
 *   n < 1  -> 1，n > len -> len，len == 0 -> 返回 0 且不读 v。
 * 任何一个比对不符都会计入 mismatch，进程以非零退出。
 *
 * 同一组调用在 ASan/UBSan 构建下再跑一遍（见 artifacts/04_oob_check），
 * 若仍存在越界读，sanitizer 会直接 abort，退出码非零。
 */
#include <stdio.h>
#include <limits.h>
#include <stddef.h>
#include "negindex.h"

static int ref_tail_at(const int *v, size_t len, int n) {
    if (len == 0)
        return 0;
    if (n < 1)
        n = 1;
    else if ((size_t)n > len)
        n = (int)len;
    return v[len - (size_t)n];
}

static long checks = 0;
static long mismatches = 0;

static void check(const int *v, size_t len, int n) {
    int got = tail_at(v, len, n);
    int want = ref_tail_at(v, len, n);
    checks++;
    if (got != want) {
        mismatches++;
        printf("MISMATCH len=%zu n=%d got=%d want=%d\n", len, n, got, want);
    }
}

int main(void) {
    setbuf(stdout, NULL);

    /* ---- 数据集 1：全序号逐值比对，n 从 0 取到 len（含两端） ---- */
    const size_t lens[] = {1, 2, 7, 8, 16, 31, 64, 128, 257, 1000};
    for (size_t k = 0; k < sizeof(lens) / sizeof(lens[0]); k++) {
        size_t len = lens[k];
        int v[1000];
        for (size_t i = 0; i < len; i++)
            v[i] = (int)(i * 7 - 300); /* 含负数元素，区分“元素为负”和“下标错误” */

        /* 合法序号 1..len：每个位置都必须取到正确元素 */
        for (int n = 1; n <= (int)len; n++)
            check(v, len, n);
        /* 序号 0（原缺陷触发点）与超界序号 len+1 */
        check(v, len, 0);
        check(v, len, (int)len + 1);
    }

    /* ---- 数据集 2：零和负数的边界检查（调用方一侧的合法输入，入口必须挡住） ---- */
    int w[8] = {10, 20, 30, 40, 50, 60, 70, 80};
    int neg_ns[] = {0, -1, -2, -7, -100, INT_MIN, INT_MIN + 1, INT_MAX, 9, 100};
    for (size_t i = 0; i < sizeof(neg_ns) / sizeof(neg_ns[0]); i++)
        check(w, 8, neg_ns[i]);

    /* 极小长度：单元素表，任何序号都只能落到唯一元素 */
    int one[1] = {42};
    int tiny_ns[] = {INT_MIN, INT_MIN + 1, -100, -2, -1, 0, 1, 2, 100, INT_MAX};
    for (size_t i = 0; i < sizeof(tiny_ns) / sizeof(tiny_ns[0]); i++)
        check(one, 1, tiny_ns[i]);

    /* 空表：不得解引用，ASan 下也必须干净通过 */
    int empty_ns[] = {INT_MIN, INT_MIN + 1, -100, -1, 0, 1, 2, INT_MAX};
    for (size_t i = 0; i < sizeof(empty_ns) / sizeof(empty_ns[0]); i++)
        check(NULL, 0, empty_ns[i]);

    /* 原测试场景回归：0 现在归一到 1，取最后一个元素 */
    int legacy = tail_at(w, 8, 0);
    checks++;
    if (legacy != 80) {
        mismatches++;
        printf("MISMATCH legacy n=0 got=%d want=80\n", legacy);
    }

    printf("value/boundary: checks=%ld mismatches=%ld\n", checks, mismatches);
    if (mismatches == 0)
        printf("RESULT: PASS\n");
    else
        printf("RESULT: FAIL\n");
    return mismatches == 0 ? 0 : 1;
}

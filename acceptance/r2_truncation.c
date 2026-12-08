/*
 * 验收 R2：超长样本的截断检查。
 *  - 名称长度从 1 到 20000 的超长记录；
 *  - 对每个长度 × 一组容量（含 1、边界值、恰好放得下）做检查；
 *  - 每次在调用方缓冲前后布置金丝雀，验证：
 *      返回值 == min(完整行长度, cap-1)；
 *      输出是参照行的精确前缀；
 *      NUL 落在缓冲内；
 *      cap 之外（含前后守卫）一个字节都不被改写。
 * 另含一个栈缓冲复现（旧缺陷场景）；本驱动同时会被 ASan 构建运行。
 * 用法: r2_truncation
 * 退出码: 0=全部守卫通过; 1=存在越界/截断错误。
 */
#define _POSIX_C_SOURCE 200809L
#include "sprintf2.h"
#include "acc.h"

#define GUARD 64
#define MAX_NAME 20000

static int violations = 0;
static long long checks = 0;

static void make_long_name(char *buf, int len) {
    /* 确定性可打印模式，便于人工核对前缀。 */
    static const char pat[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    enum { PAT_LEN = (int)sizeof(pat) - 1 }; /* 不含结尾 NUL，共 64 */
    for (int i = 0; i < len; ++i) buf[i] = pat[i % PAT_LEN];
    buf[len] = '\0';
}

/* 单组 (nameLen, cap) 守卫检查。 */
static void check_case(int name_len, size_t cap, const char *name,
                       const char *ref, int full) {
    size_t store_sz = cap + 2 * GUARD;
    unsigned char *store = malloc(store_sz);
    if (!store) { fprintf(stderr, "oom\n"); exit(2); }
    memset(store, 0xAB, store_sz);
    char *out = (char *)(store + GUARD); /* 调用方看到的缓冲从这里开始 */

    row_t r = {4242, name, 87.654};
    int truncated = -1;
    int ret = row_format_ex(&r, out, cap, &truncated);
    checks++;

    int exp_ret = (cap == 0) ? 0 : (full < (int)cap ? full : (int)cap - 1);
    int exp_trunc = (full >= (int)cap) ? 1 : 0;

    int ok = (ret == exp_ret);
    ok = ok && (cap > 0 ? (ret == (int)strlen(out)) : 1);
    ok = ok && (out[ret] == '\0');
    ok = ok && (ret >= 0) && (size_t)ret < cap;
    ok = ok && (memcmp(out, ref, (size_t)ret) == 0);
    ok = ok && (truncated == exp_trunc);
    /* 前守卫：out 之前 GUARD 字节 */
    for (int i = 0; i < GUARD && ok; ++i)
        if (store[i] != 0xAB) ok = 0;
    /* 后守卫：调用方缓冲 out[0..cap-1] 之后 GUARD 字节 */
    for (size_t i = 0; i < GUARD && ok; ++i)
        if (store[GUARD + cap + i] != 0xAB) ok = 0;

    if (!ok) {
        violations++;
        if (violations <= 12) {
            printf("R2 VIOLATION nameLen=%d cap=%zu full=%d ret=%d trunc=%d(exp %d)\n",
                   name_len, cap, full, ret, truncated, exp_trunc);
            printf("  out prefix: '%.80s'\n", out);
        }
    }
    free(store);
}

int main(void) {
    setbuf(stdout, NULL);
    char *name = malloc(MAX_NAME + 1);
    char ref[32768];

    /* 头条场景：任务原始长名 + cap=8（旧实现栈写穿）。 */
    const char *canon = "a_reasonably_long_name_for_testing";
    row_t canon_row = {42, canon, 3.14159};
    char canon_ref[256];
    int canon_full = sprintf(canon_ref, "%d,%s,%.3f", canon_row.id, canon_row.name, canon_row.score);
    char stack8[8];
    memset(stack8, 0x5a, sizeof stack8);
    int n8 = row_format(&canon_row, stack8, sizeof stack8);
    printf("R2 headline: canon full=%d cap=8 ret=%d out='%s' (expect prefix '42,a_re')\n",
           canon_full, n8, stack8);
    if (n8 != 7 || strcmp(stack8, "42,a_re") != 0 || stack8[7] != '\0') {
        violations++;
        printf("R2 VIOLATION headline\n");
    }

    int lengths[] = {1, 2, 7, 8, 15, 16, 31, 32, 63, 64, 100, 127, 128,
                     255, 256, 512, 1000, 4096, 10000, 20000};
    /* cap 均 >=1；cap=0 的语义在 tests/test_sprintf2.c 与 R3 覆盖。 */
    size_t caps[] = {1, 2, 3, 7, 8, 15, 16, 31, 32, 47, 48, 63, 64,
                     95, 96, 127, 128, 191, 192, 255, 256, 511, 512,
                     1024, 2048, 4096};

    for (unsigned li = 0; li < sizeof lengths / sizeof lengths[0]; ++li) {
        int L = lengths[li];
        make_long_name(name, L);
        row_t r = {4242, name, 87.654};
        int full = sprintf(ref, "%d,%s,%.3f", r.id, r.name, r.score);
        if (full >= (int)sizeof ref) { printf("R2 ref buffer too small\n"); return 2; }

        int min_ret = full, max_trunc_seen = 0;
        for (unsigned ci = 0; ci < sizeof caps / sizeof caps[0]; ++ci) {
            size_t C = caps[ci];
            check_case(L, C, name, ref, full);
            int ret = (C == 0) ? 0 : (full < (int)C ? full : (int)C - 1);
            if (ret < min_ret) min_ret = ret;
            if (full >= (int)C) max_trunc_seen = 1;
        }
        /* 边界容量：恰好 full 与 full+1（完整行刚好放下 / 差一字）。 */
        check_case(L, (size_t)full, name, ref, full);        /* cap == full：内容上限 full-1，截断 1 字节 */
        check_case(L, (size_t)full + 1, name, ref, full);    /* cap == full+1：完整放下 */
        checks += 0;
        printf("R2 nameLen=%-5d fullLine=%-6d boundaryCaps=full(%d),full+1(%d) truncation=%s\n",
               L, full, full, full + 1, max_trunc_seen ? "exercised" : "none");
        (void)min_ret;
    }

    /* 栈缓冲复现旧缺陷场景：20000 字符名写进 16 字节栈数组。 */
    make_long_name(name, 20000);
    char stack16[16];
    int sn = row_format(&(row_t){7, name, 1.0}, stack16, sizeof stack16);
    printf("R2 stack repro: 20000-char name into char[16] -> ret=%d out='%.16s' (no crash)\n",
           sn, stack16);
    if (sn != 15 || stack16[15] != '\0') { violations++; printf("R2 VIOLATION stack repro\n"); }

    printf("R2_SUMMARY nameLengths=%d capMatrixChecks=%lld violations=%d\n",
           (int)(sizeof lengths / sizeof lengths[0]), checks, violations);
    printf("RESULT %s (R2 overlong truncation + bounds guards)\n",
           violations == 0 ? "PASS" : "FAIL");
    free(name);
    return violations == 0 ? 0 : 1;
}

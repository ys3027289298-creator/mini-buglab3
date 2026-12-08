/*
 * 验收 R1：真实样本的完整性。
 *  - 逐条读取 acceptance/samples/real_rows.tsv（真实形态样本语料）；
 *  - 以旧实现 sprintf(out, "%d,%s,%.3f", ...) 为逐字节参照；
 *  - 全容量下比对输出字节与返回长度；
 *  - 额外跑 200 万条确定性随机/边界差分，覆盖全 int id、任意名称字节、
 *    各种 double 位模式与舍入边界。
 * 用法: r1_integrity <samples.tsv>
 * 退出码: 0=全部一致; 1=存在不一致。
 */
#define _POSIX_C_SOURCE 200809L
#include "sprintf2.h"
#include "acc.h"

#include <float.h>
#include <math.h>

#define FUZZ_ITERS 2000000

static int check_row(const row_t *r, const char *label,
                     char *ref, char *got, size_t bufsz, int *mismatches) {
    int old_n = sprintf(ref, "%d,%s,%.3f", r->id, r->name, r->score);
    int new_n = row_format(r, got, bufsz);
    int ok = (new_n == old_n) && (new_n == (int)strlen(got)) &&
             (strcmp(ref, got) == 0);
    if (!ok) {
        (*mismatches)++;
        if (*mismatches <= 10) {
            printf("R1 MISMATCH [%s] id=%d name='%.80s' score=%.17g\n",
                   label, r->id, r->name ? r->name : "(null)", r->score);
            printf("  ref n=%d: '%.200s'\n", old_n, ref);
            printf("  got n=%d: '%.200s'\n", new_n, got);
        }
    }
    return ok;
}

int main(int argc, char **argv) {
    setbuf(stdout, NULL);
    const char *path = argc > 1 ? argv[1] : "acceptance/samples/real_rows.tsv";
    acc_sample_t *samples = NULL;
    int ns = acc_load_tsv(path, &samples);
    if (ns < 0) return 2;
    printf("R1 integrity: loaded %d real samples from %s\n", ns, path);

    int mismatches = 0;
    char ref[4096], got[4096];

    /* 0. 硬锚点：修复前二进制在原始复现输入上的实际输出（逐字节记录）。 */
    row_t anchor = {42, "a_reasonably_long_name_for_testing", 3.14159};
    char anchor_got[256];
    int an = row_format(&anchor, anchor_got, sizeof anchor_got);
    const char *anchor_expect = "42,a_reasonably_long_name_for_testing,3.142";
    int anchor_ok = (an == (int)strlen(anchor_expect)) &&
                    (strcmp(anchor_got, anchor_expect) == 0);
    printf("R1 anchor: n=%d '%s' expect='%s' -> %s\n",
           an, anchor_got, anchor_expect, anchor_ok ? "OK" : "FAIL");
    if (!anchor_ok) mismatches++;

    /* 1. 真实样本逐条完整性（给足容量，全部应完整输出且与旧实现一致）。 */
    for (int i = 0; i < ns; ++i) {
        row_t r = {samples[i].id, samples[i].name, samples[i].score};
        check_row(&r, "sample", ref, got, sizeof got, &mismatches);
    }
    printf("R1 real samples checked: %d\n", ns);

    /* 2. 大规模差分：随机 + 边界，全部走全容量。 */
    /* 确定性种子：差分结果可复现。 */
    acc_rng_t rng;
    rng.s = 0x5EED20261209ULL;

    static const double edge_scores[] = {
        0.0, -0.0, 1.0, -1.0, 3.14159, 2.675, 2.685, 0.0005, 0.0015,
        1.0005, 99.9999, -12.3456, 1234567.891234, DBL_MAX, -DBL_MAX,
        DBL_MIN, DBL_TRUE_MIN, 1e308, -1e-308, NAN, -NAN, INFINITY, -INFINITY,
        123456789.123456, 0.0000001, 0.000999999
    };
    int ne = (int)(sizeof edge_scores / sizeof edge_scores[0]);
    char namebuf[256];

    for (int i = 0; i < FUZZ_ITERS; ++i) {
        row_t r;
        r.id = (int)(acc_rand(&rng) & 0xffffffffULL); /* 覆盖整个 int 范围 */
        int nlen = (int)(acc_rand(&rng) % 161);
        for (int j = 0; j < nlen; ++j) {
            uint64_t b = acc_rand(&rng) % 256;
            /* 保留 NUL 结尾；偏好多数字/字母/标点，少量高位字节做 UTF-8/任意字节 */
            if (b == 0) b = (uint64_t)('a' + (acc_rand(&rng) % 26));
            if ((acc_rand(&rng) % 100) < 12) b = 0x80 + (acc_rand(&rng) % 128);
            namebuf[j] = (char)b;
        }
        namebuf[nlen] = '\0';
        r.name = namebuf;

        int kind = i % 10;
        if (kind < 6) {
            r.score = ((double)(acc_rand(&rng) >> 11) / (double)(1ULL << 53))
                      * 2.0e6 - 1.0e6;
        } else if (kind < 8) {
            union { uint64_t u; double d; } bx;
            bx.u = acc_rand(&rng);
            r.score = bx.d;
        } else {
            r.score = edge_scores[acc_rand(&rng) % ne];
        }
        check_row(&r, "fuzz", ref, got, sizeof got, &mismatches);
    }
    printf("R1 differential fuzz checked: %d\n", FUZZ_ITERS);

    int ok = (mismatches == 0) && anchor_ok;
    printf("R1_SUMMARY real_samples=%d fuzz=%d anchor=%d mismatches=%d\n",
           ns, FUZZ_ITERS, anchor_ok ? 1 : 0, mismatches);
    printf("RESULT %s (R1 real-sample integrity)\n", ok ? "PASS" : "FAIL");
    free(samples);
    return ok ? 0 : 1;
}

/*
 * 验收 R3：返回值逐条比对。
 * 对每个真实样本 × 一组容量（含截断边界），逐条记录：
 *   old_len = 旧语义返回的“期望长度”（sprintf 的返回值 = 完整行长度）；
 *   new_ret = 新 row_format 实际返回（实际写入内容字节数）；
 *   strlen  = 返回后 out 的 strlen；
 * 并断言 new_ret == min(old_len, cap-1) 且 new_ret == strlen(out)，
 * 同时核对 row_format_ex 的截断标志。另覆盖非法参数与 cap=0。
 * 用法: r3_return_codes <samples.tsv>
 * 退出码: 0=逐条全部相符; 1=有不符。
 */
#define _POSIX_C_SOURCE 200809L
#include "sprintf2.h"
#include "acc.h"

int main(int argc, char **argv) {
    setbuf(stdout, NULL);
    const char *path = argc > 1 ? argv[1] : "acceptance/samples/real_rows.tsv";
    acc_sample_t *samples = NULL;
    int ns = acc_load_tsv(path, &samples);
    if (ns < 0) return 2;

    long long total = 0, bad = 0;
    char ref[8192], out[8192];

    /* 容量网格：小缓冲压截断，大缓冲求完整，外加 1/2 极端值。 */
    size_t caps[] = {1, 2, 8, 16, 32, 48, 64, 96, 128, 192, 256, 512, 1024, 4096};

    printf("R3 case-by-case return comparison (old expected length -> new actual)\n");
    for (int i = 0; i < ns; ++i) {
        row_t r = {samples[i].id, samples[i].name, samples[i].score};
        int old_len = sprintf(ref, "%d,%s,%.3f", r.id, r.name, r.score);
        for (unsigned ci = 0; ci < sizeof caps / sizeof caps[0]; ++ci) {
            size_t cap = caps[ci];
            /* out 缓冲至少 8192，cap 只决定逻辑容量；这里用独立子缓冲语义：
               直接把 cap 传给 row_format，但 out 实际有 8192 字节——
               函数只写 cap 以内，安全。 */
            memset(out, 0, sizeof out);
            int trunc = 99;
            int new_ret = row_format_ex(&r, out, cap, &trunc);
            int expect_actual = (old_len < (int)cap) ? old_len : (int)cap - 1;
            int expect_trunc = (old_len >= (int)cap) ? 1 : 0;
            int slen = (cap > 0) ? (int)strlen(out) : -1;
            int ok = (new_ret == expect_actual) && (new_ret == slen) &&
                     (trunc == expect_trunc) && (out[new_ret] == '\0') &&
                     (memcmp(out, ref, (size_t)expect_actual) == 0);
            total++;
            if (!ok) bad++;
            printf("R3CASE %04lld sample=%03d id=%-11d cap=%-5zu old=%-5d new=%-4d strlen=%-4d trunc=%d/%d %s\n",
                   total, i, r.id, cap, old_len, new_ret, slen, trunc, expect_trunc,
                   ok ? "OK" : "MISMATCH");
            if (!ok && bad <= 10) {
                printf("  ref='%.120s' out='%.120s'\n", ref, out);
            }
        }
        /* 边界容量：cap == old_len 与 old_len+1，逐条也比对。 */
        size_t bcaps[2] = {(size_t)old_len, (size_t)old_len + 1};
        for (unsigned bi = 0; bi < 2; ++bi) {
            size_t cap = bcaps[bi];
            int trunc = 99;
            int new_ret = row_format_ex(&r, out, cap, &trunc);
            int expect_actual = (old_len < (int)cap) ? old_len : (int)cap - 1;
            int expect_trunc = (old_len >= (int)cap) ? 1 : 0;
            int slen = (int)strlen(out);
            int ok = (new_ret == expect_actual) && (new_ret == slen) &&
                     (trunc == expect_trunc) && (out[new_ret] == '\0') &&
                     (memcmp(out, ref, (size_t)new_ret) == 0);
            total++;
            if (!ok) bad++;
            printf("R3CASE %04lld sample=%03d id=%-11d cap=%-5zu(old+%d) old=%-5d new=%-4d trunc=%d/%d %s\n",
                   total, i, r.id, cap, bi == 0 ? 0 : 1, old_len, new_ret, trunc,
                   expect_trunc, ok ? "OK" : "MISMATCH");
        }
    }

    /* 特殊名称：NULL（glibc 下按 "(null)" 输出）与空串。 */
    row_t nullname = {777, NULL, 1.5};
    int old_nn = sprintf(ref, "%d,%s,%.3f", nullname.id, "(null)", nullname.score);
    int nn = row_format(&nullname, out, sizeof out);
    int ok_null = (nn == old_nn) && (strcmp(out, ref) == 0);
    total++; if (!ok_null) bad++;
    printf("R3CASE %04lld special=NULL-name old=%d new=%d '%s' %s\n",
           total, old_nn, nn, out, ok_null ? "OK" : "MISMATCH");

    /* 非法参数 / 零容量：只有这些情况返回 -1 / 0。 */
    char buf[64];
    row_t any_row = {samples[0].id, samples[0].name, samples[0].score};
    int arg_null_row = row_format(NULL, buf, sizeof buf);
    int arg_null_out = row_format(&any_row, NULL, 16);
    int arg_cap0 = row_format(&(row_t){1, "x", 1.0}, buf, 0);
    struct { const char *what; int got; int expect; } args[] = {
        {"NULL row",       arg_null_row, -1},
        {"NULL out cap>0", arg_null_out, -1},
        {"cap=0",          arg_cap0,     0},
    };
    for (unsigned i = 0; i < sizeof args / sizeof args[0]; ++i) {
        int ok = args[i].got == args[i].expect;
        total++; if (!ok) bad++;
        printf("R3CASE %04lld args=%-16s got=%d expect=%d %s\n",
               total, args[i].what, args[i].got, args[i].expect, ok ? "OK" : "MISMATCH");
    }

    printf("R3_SUMMARY cases=%lld mismatches=%lld\n", total, bad);
    printf("RESULT %s (R3 return-value point-by-point)\n", bad == 0 ? "PASS" : "FAIL");
    free(samples);
    return bad == 0 ? 0 : 1;
}

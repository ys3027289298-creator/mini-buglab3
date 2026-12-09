/*
 * 验收 1：全值域往返比对（uint32_t 的 2^32 个值一个不漏）。
 *  - 编码字节与独立参考实现（整除/取模路径，非移位）逐字节比对；
 *  - 解码值与原值比对；
 *  - 反向再扫一遍：把每个 32 位模式当作线上四字节，解码后重新编码，
 *    必须还原出完全相同的四个字节。
 * 任一不符即记错误，最后输出汇总，错误数非零时退出码为 1。
 */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include "endian.h"

/* 独立参考编码：走整除/取模，不使用被测函数的移位表达式 */
static void ref_put(uint8_t *o, uint32_t v) {
    o[0] = (uint8_t)(v / 16777216u);
    o[1] = (uint8_t)((v / 65536u) % 256u);
    o[2] = (uint8_t)((v / 256u) % 256u);
    o[3] = (uint8_t)(v % 256u);
}

/* 独立参考解码：走乘法求和，不使用被测函数的移位表达式 */
static uint32_t ref_get(const uint8_t *i) {
    return (uint32_t)i[0] * 16777216u + (uint32_t)i[1] * 65536u +
           (uint32_t)i[2] * 256u + (uint32_t)i[3];
}

int main(void) {
    setbuf(stdout, NULL);
    uint8_t buf[4], ref[4];
    uint64_t total = 0, enc_err = 0, dec_err = 0, rev_err = 0;
    uint32_t first_enc_bad = 0, first_dec_bad = 0, first_rev_bad = 0;

    /* 正向：每个 uint32 值编码 -> 字节比对 -> 解码 -> 往返比对 */
    for (uint64_t x = 0; x <= 0xffffffffULL; x++) {
        uint32_t v = (uint32_t)x;
        put_be32(buf, v);
        ref_put(ref, v);
        if (buf[0] != ref[0] || buf[1] != ref[1] ||
            buf[2] != ref[2] || buf[3] != ref[3]) {
            if (!enc_err) first_enc_bad = v;
            enc_err++;
        }
        uint32_t got = get_be32(buf);
        if (got != v) {
            if (!dec_err) first_dec_bad = v;
            dec_err++;
        }
        total++;
    }

    /* 反向：每个 32 位模式视为线上四字节，解码再编码，字节必须还原 */
    for (uint64_t x = 0; x <= 0xffffffffULL; x++) {
        uint32_t wire = (uint32_t)x;
        uint8_t in[4];
        ref_put(in, wire);           /* 由数值生成线上字节，仅作输入夹具 */
        uint32_t v = get_be32(in);
        if (v != ref_get(in)) {
            if (!rev_err) first_rev_bad = wire;
            rev_err++;
            continue;
        }
        put_be32(buf, v);
        if (buf[0] != in[0] || buf[1] != in[1] ||
            buf[2] != in[2] || buf[3] != in[3]) {
            if (!rev_err) first_rev_bad = wire;
            rev_err++;
        }
    }

    uint64_t errors = enc_err + dec_err + rev_err;
    const char *outpath = getenv("VERIFY_OUT");
    FILE *f = outpath ? fopen(outpath, "w") : stdout;
    if (!f) { perror("fopen"); return 2; }
    fprintf(f, "验收1 全值域往返比对\n");
    fprintf(f, "扫描值域: 0..0xFFFFFFFF (%llu 个值, 正向+反向各一遍)\n",
            (unsigned long long)total);
    fprintf(f, "编码字节错误(对比整除/取模参考实现): %llu", (unsigned long long)enc_err);
    if (enc_err) fprintf(f, " 首坏值=0x%08x", first_enc_bad);
    fprintf(f, "\n");
    fprintf(f, "解码往返错误 get(put(v))!=v: %llu", (unsigned long long)dec_err);
    if (dec_err) fprintf(f, " 首坏值=0x%08x", first_dec_bad);
    fprintf(f, "\n");
    fprintf(f, "反向还原错误 put(get(wire))!=wire: %llu", (unsigned long long)rev_err);
    if (rev_err) fprintf(f, " 首坏模式=0x%08x", first_rev_bad);
    fprintf(f, "\n");
    fprintf(f, "结论: %s\n", errors == 0 ? "PASS" : "FAIL");
    if (f != stdout) fclose(f);
    return errors == 0 ? 0 : 1;
}

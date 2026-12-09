/*
 * 验收 3：四字节顺序的协议表核对。
 * 协议规定网络序（大端）：偏移 0 是最高有效字节，偏移 3 是最低有效字节。
 *  - 固定协议表逐行核对硬编码期望值；
 *  - 单 bit 定位核对：仅置第 k 位时，必须落在 byte[3 - k/8] 的 (k%8) 位，
 *    32 个 bit 位全覆盖；
 *  - 字节序方向核对：四个字节互不相等的模式，严格满足 b0>b1>b2>b3 的
 *    数值递增序列（0x04030201 与 0x01020304 两个方向都查）。
 */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include "endian.h"

struct row { uint32_t v; uint8_t b[4]; };

int main(void) {
    setbuf(stdout, NULL);
    const struct row table[] = {
        {0x00000000u, {0x00, 0x00, 0x00, 0x00}},
        {0x00000001u, {0x00, 0x00, 0x00, 0x01}},
        {0x000000ffu, {0x00, 0x00, 0x00, 0xff}},
        {0x00000100u, {0x00, 0x00, 0x01, 0x00}},
        {0x0000ffffu, {0x00, 0x00, 0xff, 0xff}},
        {0x00010000u, {0x00, 0x01, 0x00, 0x00}},
        {0x01000000u, {0x01, 0x00, 0x00, 0x00}},
        {0x01020304u, {0x01, 0x02, 0x03, 0x04}},
        {0x04030201u, {0x04, 0x03, 0x02, 0x01}},
        {0x12345678u, {0x12, 0x34, 0x56, 0x78}},
        {0xdeadbeefu, {0xde, 0xad, 0xbe, 0xef}},
        {0x80000000u, {0x80, 0x00, 0x00, 0x00}},
        {0x7fffffffu, {0x7f, 0xff, 0xff, 0xff}},
        {0xffffffffu, {0xff, 0xff, 0xff, 0xff}},
    };
    const size_t n = sizeof(table) / sizeof(table[0]);
    uint64_t table_err = 0, bit_err = 0, order_err = 0;
    size_t first_bad = (size_t)-1;

    /* 协议表逐行核对（含解码回读） */
    for (size_t i = 0; i < n; i++) {
        uint8_t buf[4];
        put_be32(buf, table[i].v);
        int ok = 1;
        for (int j = 0; j < 4; j++)
            if (buf[j] != table[i].b[j]) ok = 0;
        if (get_be32(buf) != table[i].v) ok = 0;
        if (!ok) {
            if (table_err == 0) first_bad = i;
            table_err++;
        }
    }

    /* 单 bit 定位：bit k -> byte 3-k/8, bit-in-byte k%8 */
    for (int k = 0; k < 32; k++) {
        uint32_t v = (uint32_t)1u << k;
        uint8_t buf[4];
        put_be32(buf, v);
        int expect_byte = 3 - k / 8;
        uint8_t expect_mask = (uint8_t)(1u << (k % 8));
        for (int j = 0; j < 4; j++) {
            uint8_t want = (j == expect_byte) ? expect_mask : 0x00;
            if (buf[j] != want) bit_err++;
        }
        if (get_be32(buf) != v) bit_err++;
    }

    /* 字节序方向核对 */
    uint32_t dirs[2] = {0x01020304u, 0x04030201u};
    for (int d = 0; d < 2; d++) {
        uint8_t buf[4];
        put_be32(buf, dirs[d]);
        if (!(buf[0] > buf[1] && buf[1] > buf[2] && buf[2] > buf[3]) &&
            !(buf[0] < buf[1] && buf[1] < buf[2] && buf[2] < buf[3]))
            order_err++;
        /* 大端定义：线序字节就是从高到低 */
        if ((uint32_t)buf[0] != (dirs[d] >> 24)) order_err++;
        if ((uint32_t)buf[3] != (dirs[d] & 0xff)) order_err++;
    }

    uint64_t errors = table_err + bit_err + order_err;
    const char *outpath = getenv("VERIFY_OUT");
    FILE *f = outpath ? fopen(outpath, "w") : stdout;
    if (!f) { perror("fopen"); return 2; }
    fprintf(f, "验收3 四字节顺序协议表核对 (网络序/大端)\n");
    fprintf(f, "协议表行数: %zu\n", n);
    fprintf(f, "协议表行错误(字节+回读): %llu", (unsigned long long)table_err);
    if (first_bad != (size_t)-1) fprintf(f, " 首坏行=%zu", first_bad);
    fprintf(f, "\n");
    fprintf(f, "单bit定位错误(32 bit x 4 byte + 回读): %llu\n",
            (unsigned long long)bit_err);
    fprintf(f, "字节序方向错误: %llu\n", (unsigned long long)order_err);
    fprintf(f, "协议样例:\n");
    for (size_t i = 0; i < n; i++) {
        uint8_t buf[4];
        put_be32(buf, table[i].v);
        fprintf(f, "  0x%08x -> [%02x %02x %02x %02x] %s\n",
                table[i].v, buf[0], buf[1], buf[2], buf[3],
                (buf[0] == table[i].b[0] && buf[3] == table[i].b[3]) ? "ok" : "BAD");
    }
    fprintf(f, "结论: %s\n", errors == 0 ? "PASS" : "FAIL");
    if (f != stdout) fclose(f);
    return errors == 0 ? 0 : 1;
}

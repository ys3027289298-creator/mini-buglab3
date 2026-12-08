/*
 * hdr_accept.c —— 数据集 1/2 的原生验收器（链接真实的 src/bitfield.c）。
 *
 *   数据集 1：全值域往返比对。ver/type 各 4 位，枚举全部 16x16=256 对，
 *            逐对 pack -> unpack，核对字节与字段；另对全部 256 个字节做
 *            独立的移位掩码参考拆解，与 hdr8_unpack 比对。
 *   数据集 2：超宽值拒绝检查。对每个字段枚举越界输入，要求返回
 *            HDR8_ERR_RANGE 且输出字节保持哨兵值（不写入 = 不溢出相邻字段）；
 *            另测双字段同时越界与空指针参数。
 *
 * 用法：hdr_accept <artifacts_dir>
 * 退出码：0 全部通过；非 0 有验收失败。
 */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>

#include "bitfield.h"

static int g_failures = 0;

static void check(int cond, const char *msg) {
    if (!cond) {
        printf("ACCEPT-FAIL: %s\n", msg);
        ++g_failures;
    }
}

static void write_dataset1(const char *dir) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/dataset1_full_domain_roundtrip.csv", dir);
    FILE *f = fopen(path, "w");
    if (!f) {
        perror("open dataset1");
        exit(2);
    }
    fprintf(f, "ver,type,packed_byte_hex,pack_status,"
               "unpack_ver,unpack_type,unpack_status,roundtrip_ok\n");

    int rows_ok = 0;
    for (unsigned ver = 0; ver < 16u; ++ver) {
        for (unsigned type = 0; type < 16u; ++type) {
            uint8_t byte = 0;
            hdr8_status_t ps = hdr8_pack(ver, type, &byte);
            unsigned uv = 0xFFFFu, ut = 0xFFFFu;
            hdr8_status_t us = hdr8_unpack(byte, &uv, &ut);
            int ok = (ps == HDR8_OK) && (us == HDR8_OK) &&
                     (uv == ver) && (ut == type) &&
                     (byte == (uint8_t)((ver << 4) | type));
            if (ok) {
                ++rows_ok;
            }
            fprintf(f, "%u,%u,0x%02X,%d,%u,%u,%d,%d\n",
                    ver, type, (unsigned)byte, (int)ps,
                    uv, ut, (int)us, ok);
        }
    }
    fclose(f);

    /* 对全部 256 个字节做参考拆解比对（独立于被测函数写出的同一公式） */
    int byte_rows_ok = 0;
    for (unsigned b = 0; b < 256u; ++b) {
        unsigned uv = 0, ut = 0;
        hdr8_status_t st = hdr8_unpack((uint8_t)b, &uv, &ut);
        unsigned ref_ver = (b & 0xF0u) >> 4;
        unsigned ref_type = b & 0x0Fu;
        if (st == HDR8_OK && uv == ref_ver && ut == ref_type) {
            ++byte_rows_ok;
        }
    }

    printf("dataset1: wrote %s (roundtrip %d/256 ok, byte-decode %d/256 ok)\n",
           path, rows_ok, byte_rows_ok);
    check(rows_ok == 256, "dataset1: not all 256 pairs roundtrip");
    check(byte_rows_ok == 256, "dataset1: not all 256 bytes decode");
}

static void write_dataset2(const char *dir) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/dataset2_overwidth_rejection.csv", dir);
    FILE *f = fopen(path, "w");
    if (!f) {
        perror("open dataset2");
        exit(2);
    }
    fprintf(f, "case,field,input_value,other_field_value,"
               "expected_status,actual_status,out_before_hex,out_after_hex,"
               "status_rejected,out_untouched,no_overflow_rejected\n");

    /* 覆盖：刚超界 16、常见边界 31/32/63/64、字节顶 255、
     * 跨字节 256/65535、32 位顶 UINT_MAX。 */
    static const unsigned bad[] = {
        16u, 17u, 18u, 31u, 32u, 33u, 63u, 64u,
        127u, 128u, 255u, 256u, 257u, 1024u, 4095u, 4096u,
        65535u, 65536u, 0x7fffffffu, 0xffffffffu
    };
    enum { BAD_N = sizeof(bad) / sizeof(bad[0]) };

    int cases = 0, rejected_ok = 0, untouched_ok = 0;

    /* 每个越界值分别打到 ver / type，另一字段给合法值 0 */
    for (unsigned i = 0; i < BAD_N; ++i) {
        for (int which = 0; which < 2; ++which) {
            const char *field = (which == 0) ? "ver" : "type";
            uint8_t out = 0xA5u;
            hdr8_status_t st;
            if (which == 0) {
                st = hdr8_pack(bad[i], 0u, &out);
            } else {
                st = hdr8_pack(0u, bad[i], &out);
            }
            int rej = (st == HDR8_ERR_RANGE);
            int untouched = (out == 0xA5u);
            int nooverflow = rej && untouched; /* 拒绝即不可能溢出相邻字段 */
            ++cases;
            rejected_ok += rej;
            untouched_ok += untouched;
            fprintf(f, "single_invalid,%s,%u,0,%d,%d,0xA5,0x%02X,%d,%d,%d\n",
                    field, bad[i], (int)HDR8_ERR_RANGE, (int)st,
                    (unsigned)out, rej, untouched, nooverflow);
            check(rej, "dataset2: over-width value was not rejected");
            check(untouched, "dataset2: rejected pack modified out byte");
        }
    }

    /* 两个字段同时越界 */
    {
        uint8_t out = 0x5Au;
        hdr8_status_t st = hdr8_pack(16u, 256u, &out);
        int rej = (st == HDR8_ERR_RANGE);
        int untouched = (out == 0x5Au);
        ++cases;
        rejected_ok += rej;
        untouched_ok += untouched;
        fprintf(f, "both_invalid,ver+type,ver=16/type=256,-,%d,%d,"
                   "0x5A,0x%02X,%d,%d,%d\n",
                (int)HDR8_ERR_RANGE, (int)st, (unsigned)out,
                rej, untouched, rej && untouched);
        check(rej && untouched, "dataset2: both-invalid case failed");
    }

    /* 空输出指针：参数错误，且不应崩溃 */
    {
        hdr8_status_t st = hdr8_pack(1u, 2u, NULL);
        int ok = (st == HDR8_ERR_ARG);
        ++cases;
        fprintf(f, "null_out,out_ptr,-,-,%d,%d,-,-,%d,-,-\n",
                (int)HDR8_ERR_ARG, (int)st, ok);
        check(ok, "dataset2: null out not reported as HDR8_ERR_ARG");
    }
    {
        unsigned v = 0, t = 0;
        hdr8_status_t st = hdr8_unpack(0x39u, NULL, &t);
        int ok1 = (st == HDR8_ERR_ARG);
        st = hdr8_unpack(0x39u, &v, NULL);
        int ok2 = (st == HDR8_ERR_ARG);
        if (ok1 && ok2) {
            ++cases;
            fprintf(f, "null_unpack_ptr,ver/type,-,-,%d,%d/-%d,-,-,%d,-,-\n",
                    (int)HDR8_ERR_ARG, (int)ok1, (int)st, ok1 && ok2);
        } else {
            ++cases;
            fprintf(f, "null_unpack_ptr,ver/type,-,-,%d,FAIL,-,-,0,-,-\n",
                    (int)HDR8_ERR_ARG);
        }
        check(ok1 && ok2, "dataset2: null unpack pointer not rejected");
        (void)t;
    }

    fclose(f);
    printf("dataset2: wrote %s (cases=%d, range_rejected=%d, "
           "out_untouched=%d)\n", path, cases, rejected_ok, untouched_ok);
    /* 非越界用例恰好 2 个：空输出指针、空拆解指针；其余都应被 range 拒绝
     * 且拒绝时输出字节不被改写。 */
    check(rejected_ok == cases - 2, "dataset2: not all range cases rejected");
    check(untouched_ok == cases - 2, "dataset2: rejected pack modified out");
}

int main(int argc, char **argv) {
    const char *dir = (argc > 1) ? argv[1] : "artifacts";
    write_dataset1(dir);
    write_dataset2(dir);
    if (g_failures != 0) {
        printf("hdr_accept: %d CHECK(S) FAILED\n", g_failures);
        return 1;
    }
    printf("hdr_accept: all acceptance checks passed\n");
    return 0;
}

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <limits.h>
#include "sizemul.h"

/* 差分验证：alloc_array 的回绕判定必须与 64 位真值完全一致。
 * 64 位乘法在这里只作为测试预言（oracle），生产代码 sizemul.c 内不使用。 */
static int oracle_overflow(unsigned n, unsigned elem) {
    if (n == 0 || elem == 0) return 0;
    return (uint64_t)n * (uint64_t)elem > UINT_MAX;
}

int main(void) {
    setbuf(stdout, NULL);
    unsigned long total = 0, mism = 0;

    /* 1) 固定边界值做笛卡尔积 */
    const unsigned bv[] = {0, 1, 2, 3, 255, 256, 65535, 65536, 65537,
                           UINT_MAX / 3, UINT_MAX / 3 + 1,
                           UINT_MAX - 1, UINT_MAX};
    const int nb = (int)(sizeof(bv) / sizeof(bv[0]));
    for (int a = 0; a < nb; a++) {
        for (int b = 0; b < nb; b++) {
            alloc_status_t st;
            void *p = alloc_array(bv[a], bv[b], &st);
            int want = oracle_overflow(bv[a], bv[b]);
            int got = (st == ALLOC_OVERFLOW);
            total++;
            if (want != got) {
                mism++;
                printf("MISMATCH boundary n=%u elem=%u want=%d got=%d\n",
                       bv[a], bv[b], want, got);
            }
            free(p);
        }
    }

    /* 2) 确定性伪随机大规模差分（约两百万对） */
    uint64_t rng = 0x123456789abcdef0ULL;
    for (unsigned long k = 0; k < 2000000; k++) {
        rng = rng * 6364136223846793005ULL + 1442695040888963407ULL;
        unsigned n = (unsigned)(rng >> 32);
        rng = rng * 6364136223846793005ULL + 1442695040888963407ULL;
        unsigned elem = (unsigned)(rng >> 32);
        int want = oracle_overflow(n, elem);

        alloc_status_t st;
        if (want) {
            /* 预言判定溢出：实现必须拒绝，且不许返回任何块 */
            void *p = alloc_array(n, elem, &st);
            total++;
            if (st != ALLOC_OVERFLOW || p != NULL) {
                mism++;
                printf("MISMATCH rand-overflow n=%u elem=%u st=%d p=%p\n",
                       n, elem, st, p);
            }
            free(p);
        } else if (n != 0 && elem != 0) {
            /* 不溢出时只对小尺寸真实分配，验证块不少于申报字节数 */
            unsigned bytes = n * elem;
            if (bytes <= 4096) {
                void *p = alloc_array(n, elem, &st);
                total++;
                if (st != ALLOC_OK || !p) {
                    mism++;
                    printf("MISMATCH rand-ok n=%u elem=%u st=%d\n", n, elem, st);
                } else {
                    /* 写满申报字节，ASan/正常构建都应无越界 */
                    memset(p, 0xA5, bytes);
                }
                free(p);
            } else {
                total++; /* 大尺寸仅做判定比对，见下 */
                void *p = alloc_array(n, elem, &st);
                if (st == ALLOC_OVERFLOW) {
                    mism++;
                    printf("MISMATCH rand-large-falseover n=%u elem=%u\n",
                           n, elem);
                }
                free(p);
            }
        }
    }

    printf("sizemul cross-check: cases=%lu mismatches=%lu verdict=%s\n",
           total, mism, mism == 0 ? "PASS" : "FAIL");
    return mism ? 1 : 0;
}

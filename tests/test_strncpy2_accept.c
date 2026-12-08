/* strncpy2 验收：四份数据分开量。
 * 1) 逐条内容比对      2) 长度区间截断检查
 * 3) 字段复用残留检查  4) 填一万条的分位数（P99 <= 5ms）
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "strncpy2.h"

/* 结构体按数组存，字节数不能变（12 + 4 = 16） */
_Static_assert(sizeof(rec2_t) == 16, "rec2_t size changed");

#define FILL_N 10000

static int cmp_u64(const void *a, const void *b) {
    unsigned long long x = *(const unsigned long long *)a;
    unsigned long long y = *(const unsigned long long *)b;
    return (x > y) - (x < y);
}

static unsigned long long now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long long)ts.tv_sec * 1000000000ull + (unsigned long long)ts.tv_nsec;
}

/* 生成长度为 len 的名字（内容可预期，便于逐条比对） */
static void make_name(char *buf, size_t len, unsigned seed) {
    for (size_t i = 0; i < len; i++)
        buf[i] = (char)('a' + (seed + i) % 26);
    buf[len] = '\0';
}

int main(void) {
    setbuf(stdout, NULL);
    int fails = 0;

    /* ---- 1) 逐条内容比对：0..11 字节的名字逐条写、逐条读回比对 ---- */
    {
        rec2_t recs[12];
        char want[12][13];
        int bad = 0;
        for (size_t len = 0; len <= 11; len++) {
            make_name(want[len], len, (unsigned)len);
            rec2_set(&recs[len], want[len], (int)len);
        }
        for (size_t len = 0; len <= 11; len++) {
            const char *got = rec2_name(&recs[len]);
            if (strcmp(got, want[len]) != 0 || recs[len].id != (int)len) {
                printf("  [content] len=%zu want='%s' got='%s'\n", len, want[len], got);
                bad++;
            }
        }
        printf("[1] per-record content: %zu records, %d mismatch -> %s\n",
               (size_t)12, bad, bad ? "FAIL" : "PASS");
        fails += bad;
    }

    /* ---- 2) 长度区间截断检查：<=11 原样，>11 截断到 11 且带结尾符 ---- */
    {
        const size_t lens[] = {0, 1, 5, 11, 12, 13, 64, 255};
        char src[256], want[12];
        rec2_t r;
        int bad = 0;
        for (size_t k = 0; k < sizeof lens / sizeof lens[0]; k++) {
            size_t len = lens[k];
            make_name(src, len, (unsigned)k);
            size_t wlen = len <= 11 ? len : 11;   /* 期望：截断到 11 */
            memcpy(want, src, wlen);
            want[wlen] = '\0';
            memset(&r, 0x5a, sizeof r);           /* 先填脏值 */
            rec2_set(&r, src, 1);
            const char *got = rec2_name(&r);
            if (strcmp(got, want) != 0 || strlen(got) != wlen || r.name[11] != '\0') {
                printf("  [trunc] in=%zu want_len=%zu got_len=%zu got='%s'\n",
                       len, wlen, strlen(got), got);
                bad++;
            }
        }
        printf("[2] truncation sweep: %zu lengths, %d bad -> %s\n",
               sizeof lens / sizeof lens[0], bad, bad ? "FAIL" : "PASS");
        fails += bad;
    }

    /* ---- 3) 字段复用残留检查：同一字段反复填不同长度，短名字不得继承残留 ---- */
    {
        rec2_t r;
        const char *seq[] = {"abcdefghijklmnop", "abc", "klmnopqrst", "x",
                             "123456789012345", "hello", "zzzzzzzzzzz", ""};
        int bad = 0;
        memset(&r, 0x5a, sizeof r);
        for (size_t round = 0; round < 1000; round++) {
            for (size_t k = 0; k < sizeof seq / sizeof seq[0]; k++) {
                const char *s = seq[k];
                size_t wlen = strlen(s) <= 11 ? strlen(s) : 11;
                rec2_set(&r, s, (int)k);
                const char *got = rec2_name(&r);
                if (strlen(got) != wlen || strncmp(got, s, wlen) != 0) {
                    printf("  [reuse] round=%zu k=%zu got='%s' (len=%zu, want %zu)\n",
                           round, k, got, strlen(got), wlen);
                    bad++;
                }
                /* 短名字之后的字节必须为零，不得有上一次残留 */
                for (size_t i = wlen + 1; i < sizeof r.name; i++) {
                    if (r.name[i] != '\0') { bad++; break; }
                }
            }
        }
        printf("[3] field reuse residue: %zu fills, %d bad -> %s\n",
               (size_t)1000 * (sizeof seq / sizeof seq[0]), bad, bad ? "FAIL" : "PASS");
        fails += bad;
    }

    /* ---- 4) 填一万条的分位数：逐次计时，P99 不超过 5ms ---- */
    {
        static rec2_t recs[FILL_N];
        static unsigned long long lat[FILL_N];
        char name[32];
        for (int i = 0; i < FILL_N; i++) {
            make_name(name, (size_t)(i % 20), (unsigned)i);  /* 长度 0..19 混合，含截断 */
            unsigned long long t0 = now_ns();
            rec2_set(&recs[i], name, i);
            lat[i] = now_ns() - t0;
        }
        qsort(lat, FILL_N, sizeof lat[0], cmp_u64);
        unsigned long long p50 = lat[FILL_N / 2];
        unsigned long long p99 = lat[(FILL_N * 99) / 100];
        unsigned long long max = lat[FILL_N - 1];
        unsigned long long budget = 5ull * 1000 * 1000;  /* 5ms */
        int bad = p99 > budget;
        printf("[4] fill %d records: p50=%llu ns, p99=%llu ns, max=%llu ns, budget=%llu ns -> %s\n",
               FILL_N, p50, p99, max, budget, bad ? "FAIL" : "PASS");
        fails += bad;
    }

    printf("strncpy2 accept: %s\n", fails ? "FAIL" : "PASS");
    return fails ? 1 : 0;
}

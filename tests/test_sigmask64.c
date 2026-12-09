#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

#include "sigmask64.h"

static int fails;

#define CHECK(cond)                                                  \
    do {                                                             \
        if (!(cond)) {                                               \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            fails++;                                                 \
        }                                                            \
    } while (0)

static uint64_t bit_of(int no) { return 1ULL << (no - 1); }

/* 1..k 全部置位的掩码；k=64 时避免移位 64 的未定义行为 */
static uint64_t low_bits(int k) {
    return k >= 64 ? ~0ULL : ((1ULL << k) - 1ULL);
}

static double now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

/* 判据 1、3、8：屏蔽 1..64 每个号只有那一位被置上，解除后清掉，零位不被置上 */
static void test_single_bit(void) {
    for (int n = 1; n <= 64; n++) {
        uint64_t m = 0;
        CHECK(sm64_block(&m, n) == 0);
        CHECK(m == bit_of(n));
        for (int j = 1; j <= 64; j++)
            CHECK(sm64_is_blocked(m, j) == (j == n));
        CHECK(sm64_unblock(&m, n) == 0);
        CHECK(m == 0);
    }
}

/* 判据 2：超出 1..64 的编号必须返回失败，且掩码不变（含报告中的 70 号） */
static void test_out_of_range(void) {
    const int bad[] = {0, -1, -64, INT_MIN, 65, 66, 70, 100, INT_MAX};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        uint64_t m = 0;
        CHECK(sm64_block(&m, bad[i]) == -1);
        CHECK(m == 0);
        m = bit_of(9); /* 掩码非零时越界调用同样不得改动 */
        CHECK(sm64_block(&m, bad[i]) == -1);
        CHECK(m == bit_of(9));
        CHECK(sm64_unblock(&m, bad[i]) == -1);
        CHECK(m == bit_of(9));
        CHECK(sm64_is_blocked(m, bad[i]) == 0);
    }
}

/* 判据 5：1..64 每个号各屏蔽再解除一次之后掩码回到零 */
static void test_roundtrip_zero(void) {
    uint64_t m = 0;
    for (int n = 1; n <= 64; n++) {
        CHECK(sm64_block(&m, n) == 0);
        CHECK(sm64_unblock(&m, n) == 0);
    }
    CHECK(m == 0);
    /* 全部屏蔽再全部解除，同样回到零 */
    for (int n = 1; n <= 64; n++) CHECK(sm64_block(&m, n) == 0);
    CHECK(m == ~0ULL);
    for (int n = 1; n <= 64; n++) CHECK(sm64_unblock(&m, n) == 0);
    CHECK(m == 0);
}

/* 判据 6：屏蔽数从 1 改到 64，每一档都满足前三条 */
static void test_every_count(void) {
    for (int k = 1; k <= 64; k++) {
        uint64_t m = 0;
        for (int n = 1; n <= k; n++) CHECK(sm64_block(&m, n) == 0);
        CHECK(m == low_bits(k));
        for (int j = 1; j <= 64; j++)
            CHECK(sm64_is_blocked(m, j) == (j <= k));
        for (int n = 1; n <= k; n++) CHECK(sm64_unblock(&m, n) == 0);
        CHECK(m == 0);
    }
}

/* 判据 7：两个掩码做与或，结果与逐位运算一致 */
static void test_and_or(void) {
    uint64_t a = 0, b = 0;
    const int abits[] = {1, 3, 9, 40, 64};
    const int bbits[] = {9, 41, 64};
    for (size_t i = 0; i < sizeof abits / sizeof abits[0]; i++)
        CHECK(sm64_block(&a, abits[i]) == 0);
    for (size_t i = 0; i < sizeof bbits / sizeof bbits[0]; i++)
        CHECK(sm64_block(&b, bbits[i]) == 0);
    uint64_t aand = a & b, aor = a | b;
    for (int n = 1; n <= 64; n++) {
        int ba = sm64_is_blocked(a, n), bb = sm64_is_blocked(b, n);
        CHECK(sm64_is_blocked(aand, n) == (ba && bb));
        CHECK(sm64_is_blocked(aor, n) == (ba || bb));
    }
}

/* 判据 4：屏蔽与解除各不超过十纳秒（取大量调用的平均值） */
static void test_latency(void) {
    enum { N = 1 << 20 };
    uint64_t m = 0;
    double t0 = now_ns();
    for (int i = 0; i < N; i++) sm64_block(&m, (i & 63) + 1);
    double t1 = now_ns();
    for (int i = 0; i < N; i++) sm64_unblock(&m, (i & 63) + 1);
    double t2 = now_ns();
    double block_ns = (t1 - t0) / N, unblock_ns = (t2 - t1) / N;
    printf("sigmask64: block %.2f ns/op, unblock %.2f ns/op\n",
           block_ns, unblock_ns);
    CHECK(m == 0);
    CHECK(block_ns < 10.0);
    CHECK(unblock_ns < 10.0);
}

int main(void) {
    setbuf(stdout, NULL);
    test_single_bit();
    test_out_of_range();
    test_roundtrip_zero();
    test_every_count();
    test_and_or();
    test_latency();
    if (fails) {
        printf("sigmask64: %d check(s) failed\n", fails);
        return 1;
    }
    printf("sigmask64: all checks passed\n");
    return 0;
}

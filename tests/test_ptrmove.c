/*
 * test_ptrmove.c —— 指针按步数 × 元素宽度移动的八条验收全量断言。
 *
 * 对应工单验收：
 *   1. 移 N 步位置 == 起点 + N*宽度；
 *   2. N=0 不移动；
 *   3. 起点改变后步长项 N*宽度 不变；
 *   4. 读到的值属于那一步的元素（逐字节 oracle）；
 *   5. 单次移动 <= 5ns —— 由 tests/bench_ptrmove.c 的 -O2 闸门负责；
 *   6. 连续移 1,000,000 步后位置 == 起点 + 总步数*宽度；
 *   7. 宽度 1..32 每一档都满足 1/2/3；
 *   8. 步数 0..1,000,000 每一档都满足 1/2（对每个宽度全量扫）。
 *
 * 退出码：0 全部通过；非 0 有断言失败。
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ptrmove.h"

#define MAX_STEPS 1000000u
#define MAX_WIDTH 32u
#define SMALL_ELEMS 4096u

static unsigned long long g_checks = 0;
static unsigned long long g_failures = 0;
static unsigned g_printed = 0;

static void fail_at(const char *file, int line, const char *fmt, ...) {
    g_failures++;
    if (g_printed < 40) {
        va_list ap;
        va_start(ap, fmt);
        printf("  FAIL %s:%d: ", file, line);
        vprintf(fmt, ap);
        printf("\n");
        va_end(ap);
        g_printed++;
    }
}

#define CHECK(cond, ...)                                                      \
    do {                                                                      \
        g_checks++;                                                           \
        if (!(cond)) {                                                        \
            fail_at(__FILE__, __LINE__, __VA_ARGS__);                         \
        }                                                                     \
    } while (0)

/* 与 server/dataset.py 的确定性元素布局保持一致：
 * 元素 i 的前 min(w,8) 字节是 i 的小端编码（w<8 时自然截断），
 * 第 8..w-1 字节是宽度相关的固定尾标 0xA0+b。 */
static unsigned char pat_byte(unsigned i, unsigned w, unsigned b) {
    (void)w; /* 宽度决定元素字节数与尾标区间；单字节规则与 w 无关 */
    if (b < 8) {
        /* 用 64 位移位：b 可到 7，在 32 位的 unsigned 上移 56 位是 UB */
        return (unsigned char)(((uint64_t)i >> (8u * b)) & 0xFFu);
    }
    return (unsigned char)((0xA0u + b) & 0xFFu);
}

static void fill_pattern(unsigned char *buf, unsigned elems, unsigned w) {
    for (unsigned i = 0; i < elems; i++) {
        for (unsigned b = 0; b < w; b++) {
            buf[(size_t)i * w + b] = pat_byte(i, w, b);
        }
    }
}

int main(void) {
    setbuf(stdout, NULL);

    /* ---------- 工单开头的标志性例子：int* 三步 12 字节，char* 三步 3 字节 ---------- */
    printf("== [0] 标志性例子：宽度 4/1，步数 3 ==\n");
    {
        uint64_t pos = 0;
        CHECK(pm_position(0, 4, 3, &pos) == 0, "pm_position w4 n3 rc");
        CHECK(pos == 12, "int 指针移 3 步应前进 12 字节，实际 %llu",
              (unsigned long long)pos);
        CHECK(pm_position(0, 1, 3, &pos) == 0, "pm_position w1 n3 rc");
        CHECK(pos == 3, "char 指针移 3 步应前进 3 字节，实际 %llu",
              (unsigned long long)pos);

        int ia[16];
        char ic[16];
        for (int i = 0; i < 16; i++) { ia[i] = i; ic[i] = (char)i; }
        void *pi = pm_move(ia, sizeof(int), 3);
        void *pc = pm_move(ic, sizeof(char), 3);
        CHECK(pi == (void *)&ia[3], "pm_move(int,3) 应等于 &ia[3]");
        CHECK(pc == (void *)&ic[3], "pm_move(char,3) 应等于 &ic[3]");
        CHECK((char *)pi - (char *)ia == 12, "int 实际字节差 %ld",
              (long)((char *)pi - (char *)ia));
        CHECK((char *)pc - (char *)ic == 3, "char 实际字节差 %ld",
              (long)((char *)pc - (char *)ic));
        CHECK(*(int *)pi == 3, "int 目标处元素值应为 3，实际 %d", *(int *)pi);
        CHECK((unsigned char)*((char *)pc) == 3, "char 目标处元素值应为 3");
    }

    /* ---------- 验收 1+8：每个宽度下，步数 0..1,000,000 全量满足 位置=起点+N*w ---------- */
    printf("== [1] 全量网格：宽度 1..32 × 步数 0..1,000,000（验收 1/8）==\n");
    for (unsigned w = 1; w <= MAX_WIDTH; w++) {
        for (unsigned long n = 0; n <= MAX_STEPS; n++) {
            uint64_t pos = 0xDEADBEEFCAFEULL;
            int rc = pm_position(0, w, (size_t)n, &pos);
            uint64_t expect = (uint64_t)n * (uint64_t)w;
            CHECK(rc == 0, "w=%u n=%lu rc=%d", w, n, rc);
            CHECK(pos == expect, "w=%u n=%lu pos=%llu expect=%llu", w, n,
                  (unsigned long long)pos, (unsigned long long)expect);
        }
        if ((w % 8) == 0) printf("  width=%2u 扫描完成（1,000,001 档）\n", w);
    }

    /* ---------- 验收 2：移零步不移动（多个起点） ---------- */
    printf("== [2] N=0 不移动（验收 2）==\n");
    {
        const uint64_t starts[] = {0, 1, 16, 0x1000, 123456789ULL,
                                  UINT64_MAX - 100};
        for (unsigned w = 1; w <= MAX_WIDTH; w++) {
            for (size_t s = 0; s < sizeof(starts) / sizeof(starts[0]); s++) {
                uint64_t pos = 0;
                CHECK(pm_position(starts[s], w, 0, &pos) == 0,
                      "w=%u start=%llu n=0 rc", w,
                      (unsigned long long)starts[s]);
                CHECK(pos == starts[s], "w=%u start=%llu n=0 位置应等于起点，"
                                        "实际 %llu", w,
                      (unsigned long long)starts[s],
                      (unsigned long long)pos);
            }
        }
    }

    /* ---------- 验收 3：起点改变，步长项 N*宽度 不变 ---------- */
    printf("== [3] 起点不变性（验收 3）==\n");
    {
        const uint64_t s1 = 0;
        const uint64_t s2 = 0x2000;
        const uint64_t s3 = 987654321ULL;
        const unsigned long ns[] = {0, 1, 2, 3, 7, 64, 1000, 4096, MAX_STEPS};
        for (unsigned w = 1; w <= MAX_WIDTH; w++) {
            for (size_t k = 0; k < sizeof(ns) / sizeof(ns[0]); k++) {
                unsigned long n = ns[k];
                uint64_t p1 = 0, p2 = 0, p3 = 0;
                CHECK(pm_position(s1, w, (size_t)n, &p1) == 0, "p1 rc");
                CHECK(pm_position(s2, w, (size_t)n, &p2) == 0, "p2 rc");
                CHECK(pm_position(s3, w, (size_t)n, &p3) == 0, "p3 rc");
                uint64_t d1 = p1 - s1;
                uint64_t d2 = p2 - s2;
                uint64_t d3 = p3 - s3;
                uint64_t want = (uint64_t)n * w;
                CHECK(d1 == want && d2 == want && d3 == want,
                      "w=%u n=%lu 步长项应恒为 %llu，实际 %llu/%llu/%llu", w, n,
                      (unsigned long long)want, (unsigned long long)d1,
                      (unsigned long long)d2, (unsigned long long)d3);
            }
        }
        /* 指针层面：换两个不同基址，同一 w/N 的字节差相同。 */
        unsigned char b1[256], b2[256];
        const unsigned long ns2[] = {0, 1, 3, 17};
        for (unsigned w = 1; w <= MAX_WIDTH; w++) {
            for (size_t k = 0; k < sizeof(ns2) / sizeof(ns2[0]); k++) {
                unsigned long n = ns2[k];
                ptrdiff_t d1 = (unsigned char *)pm_move(b1, w, (size_t)n) - b1;
                ptrdiff_t d2 = (unsigned char *)pm_move(b2, w, (size_t)n) - b2;
                CHECK(d1 == (ptrdiff_t)n * w && d1 == d2,
                      "基址无关性 w=%u n=%lu d1=%ld d2=%ld", w, n, (long)d1,
                      (long)d2);
            }
        }
    }

    /* ---------- 验收 4：读出的值属于那一步的元素（全步长 × 全宽度逐字节） ---------- */
    printf("== [4] 读回一致性：宽度 1..32 × 4096 步逐字节核对（验收 4）==\n");
    for (unsigned w = 1; w <= MAX_WIDTH; w++) {
        size_t bytes = (size_t)SMALL_ELEMS * w + 64;
        unsigned char *buf = malloc(bytes);
        CHECK(buf != NULL, "malloc small w=%u", w);
        if (!buf) continue;
        fill_pattern(buf, SMALL_ELEMS, w);
        unsigned char out[64];
        for (unsigned n = 0; n < SMALL_ELEMS; n++) {
            memset(out, 0xCC, sizeof(out));
            int rc = pm_read_elem(buf, bytes, 0, w, n, out, sizeof(out));
            CHECK(rc == (int)w, "read w=%u n=%u rc=%d", w, n, rc);
            for (unsigned b = 0; b < w; b++) {
                unsigned char want = pat_byte(n, w, b);
                CHECK(out[b] == want,
                      "读到的字节不属于该元素 w=%u n=%u b=%u got=%02x want=%02x",
                      w, n, b, out[b], want);
            }
        }
        /* 带非零字节起点：C 读取结果必须等于缓冲中 start+N*w 处的原始字节。 */
        const uint64_t starts[] = {1, 16, 37};
        const unsigned ns[] = {0, 1, 3, 64, 1000, SMALL_ELEMS - 1};
        for (size_t si = 0; si < sizeof(starts) / sizeof(starts[0]); si++) {
            for (size_t ni = 0; ni < sizeof(ns) / sizeof(ns[0]); ni++) {
                unsigned n = ns[ni];
                uint64_t start = starts[si];
                int rc = pm_read_elem(buf, bytes, start, w, n, out, sizeof(out));
                CHECK(rc == (int)w, "start-read w=%u s=%llu n=%u rc=%d", w,
                      (unsigned long long)start, n, rc);
                size_t off = (size_t)start + (size_t)n * w;
                CHECK(memcmp(out, buf + off, w) == 0,
                      "起点偏移读与缓冲原始字节不符 w=%u s=%llu n=%u off=%zu",
                      w, (unsigned long long)start, n, off);
            }
        }
        free(buf);
    }

    /* ---------- 验收 6+7：每个宽度连续移 1,000,000 步，位置与总账相符 ---------- */
    printf("== [5] 连续 1,000,000 步 × 宽度 1..32（验收 6/7）==\n");
    for (unsigned w = 1; w <= MAX_WIDTH; w++) {
        size_t big_bytes = (size_t)(MAX_STEPS + 1) * w;
        unsigned char *big = malloc(big_bytes);
        CHECK(big != NULL, "malloc big w=%u bytes=%zu", w, big_bytes);
        if (!big) continue;
        /* 只填充最后一个元素（第 1,000,000 步落点）用于读回核对。 */
        for (unsigned b = 0; b < w; b++) {
            big[(size_t)MAX_STEPS * w + b] = pat_byte(MAX_STEPS, w, b);
        }

        uint64_t one_shot = 0;
        CHECK(pm_position(0, w, MAX_STEPS, &one_shot) == 0,
              "1M one-shot rc w=%u", w);
        CHECK(one_shot == (uint64_t)MAX_STEPS * w,
              "1M 一步算位置 w=%u pos=%llu", w,
              (unsigned long long)one_shot);

        /* 真正连续移动一百万次，每次一步（依赖链，编译器无法消去）。 */
        unsigned char *cur = big;
        for (unsigned long k = 0; k < MAX_STEPS; k++) {
            cur = (unsigned char *)pm_move(cur, w, 1);
        }
        ptrdiff_t walked = (ptrdiff_t)(cur - big);
        CHECK(walked == (ptrdiff_t)MAX_STEPS * (ptrdiff_t)w,
              "连续 1M 步后位置不符 w=%u walked=%ld expect=%ld", w, (long)walked,
              (long)((ptrdiff_t)MAX_STEPS * (ptrdiff_t)w));

        unsigned char out[64];
        int rc = pm_read_elem(big, big_bytes, 0, w, MAX_STEPS, out, sizeof(out));
        CHECK(rc == (int)w, "1M 落点读回 rc w=%u rc=%d", w, rc);
        for (unsigned b = 0; b < w; b++) {
            CHECK(out[b] == pat_byte(MAX_STEPS, w, b),
                  "1M 落点元素内容不符 w=%u b=%u", w, b);
        }
        free(big);
        if ((w % 8) == 0) printf("  width=%2u 一百万步连续移动+读回通过\n", w);
    }

    /* ---------- 边界与非法参数：正确实现必须干净拒绝，而不是静默错读 ---------- */
    printf("== [6] 溢出 / 越界 / 非法参数防护 ==\n");
    {
        uint64_t pos = 0;
        CHECK(pm_position(0, 0, 3, &pos) == -1, "width=0 必须拒绝");
        CHECK(pm_position(0, 4, 3, NULL) == -1, "pos=NULL 必须拒绝");
        CHECK(pm_position(UINT64_MAX, 32, MAX_STEPS, &pos) == -1,
              "start+product 溢出必须拒绝");
        CHECK(pm_position(UINT64_MAX, 32, 10, &pos) == -1,
              "start+320 溢出必须拒绝");
        CHECK(pm_position(100, 32, (size_t)UINT64_MAX, &pos) == -1,
              "steps*width 乘法溢出必须拒绝");

        unsigned char buf[16];
        unsigned char out[32];
        CHECK(pm_read_elem(NULL, sizeof buf, 0, 4, 0, out, sizeof out) == -1,
              "base=NULL 必须拒绝");
        CHECK(pm_read_elem(buf, sizeof buf, 0, 4, 0, NULL, sizeof out) == -1,
              "out=NULL 必须拒绝");
        CHECK(pm_read_elem(buf, sizeof buf, 0, 4, 0, out, 3) == -1,
              "out_cap<width 必须拒绝");
        CHECK(pm_read_elem(buf, 8, 0, 4, 2, out, sizeof out) == -1,
              "目标区间越界必须拒绝（[8,12) vs len=8）");
        CHECK(pm_read_elem(buf, sizeof buf, 15, 4, 0, out, sizeof out) == -1,
              "start=15 读 4 字节越界必须拒绝");
        CHECK(pm_read_elem(buf, sizeof buf, 0, 4, 0, out, sizeof out) == 4,
              "合法读取应返回宽度 4");
        CHECK(pm_read_elem(buf, sizeof buf, 0, 1, 15, out, sizeof out) == 1,
              "char 第 15 步在 16 字节缓冲内合法");
    }

    printf("\n============================================================\n");
    if (g_failures == 0) {
        printf("PTRMOVE ACCEPTANCE: ALL PASSED  checks=%llu failures=0\n",
               g_checks);
        return 0;
    }
    printf("PTRMOVE ACCEPTANCE: FAILED  checks=%llu failures=%llu\n", g_checks,
           g_failures);
    return 1;
}

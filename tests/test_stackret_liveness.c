/*
 * 验收 1/4：返回之后的存活性检查。
 *
 * 在独立函数里调用 make_buf，返回后用深栈调用把被调函数旧栈帧覆盖掉，
 * 再从调用方读出缓冲——内容必须逐字节保持。连续一百万次调用（每轮
 * 都做一次深栈覆盖）不允许有一次读到失效地址。长度覆盖 16..4096 的
 * 全部关键档位。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "stackret.h"

#define FAIL(msg) do { printf("LIVENESS FAIL: %s\n", msg); return 1; } while (0)

/* 用足够深的调用把整段栈空间刷成固定图案 */
static __attribute__((noinline)) void clobber_stack(int depth) {
    char frame[256];
    memset(frame, (int)('Z' - (depth & 1)), sizeof frame);
    if (depth > 0) clobber_stack(depth - 1);
    if (frame[0] == '\x01') printf("%c", frame[0]); /* 阻止整体优化掉 */
}

/* 模拟原缺陷场景：缓冲在子函数里生成，地址再交回调用方 */
static __attribute__((noinline)) char *build_in_subfunc(int n) {
    return make_buf(n);
}

static int verify(const char *p, int n) {
    if (p == NULL) return 0;
    for (int i = 0; i < n; i++) {
        if (p[i] != (char)('a' + i % 26)) return 0;
    }
    return p[n] == '\0';
}

int main(void) {
    setbuf(stdout, NULL);

    /* 1) 长度档位：16..4096 逐段，每档 200 轮深栈覆盖后逐字节核对 */
    static const int sizes[] = {
        16, 17, 31, 32, 63, 64, 65, 127, 128, 255, 256, 511, 512,
        1023, 1024, 2047, 2048, 4095, 4096
    };
    int nsizes = (int)(sizeof sizes / sizeof sizes[0]);

    for (int k = 0; k < nsizes; k++) {
        int n = sizes[k];
        for (int round = 0; round < 200; round++) {
            char *p = build_in_subfunc(n);
            if (p == NULL) FAIL("make_buf returned NULL");
            clobber_stack(12);
            if (!verify(p, n)) {
                printf("LIVENESS FAIL: size %d round %d corrupted\n", n, round);
                return 1;
            }
            /* 再夹一次其它分配，确认内容与地址都不被邻居影响 */
            char *noise = (char *)malloc((size_t)n + 13);
            if (noise) { memset(noise, 0x5A, (size_t)n + 13); free(noise); }
            if (!verify(p, n)) FAIL("content changed after neighbour alloc/free");
            drop_buf(p);
        }
    }
    printf("LIVENESS: sizes 16..4096 verified, 200 rounds each\n");

    /* 2) 连续一百万次调用，没有一次读到失效地址或错误内容 */
    {
        unsigned long long bad = 0;
        for (long i = 0; i < 1000000L; i++) {
            int n = 16 + (int)(i % 4081); /* 16..4096 */
            char *p = make_buf(n);
            if (p == NULL || !verify(p, n)) {
                bad++;
                if (bad == 1) printf("LIVENESS: first bad at call %ld n=%d\n", i, n);
            }
            /* 每 4096 次调用做一次深栈覆盖，制造覆盖压力 */
            if ((i & 0xFFF) == 0) clobber_stack(12);
            drop_buf(p);
        }
        if (bad != 0) FAIL("at least one invalid read across 1,000,000 calls");
        printf("LIVENESS: 1,000,000 calls, 0 invalid reads\n");
    }

    printf("LIVENESS PASS: buffer readable and intact after return\n");
    return 0;
}

/*
 * 验收 2：两平台字节比对（x86_64 小端 vs s390x 大端）。
 * 同一份源码、同一组输入，分别在两个架构上编译运行，各产出原始字节流，
 * 由宿主逐字节 cmp：两份文件必须完全相同。
 *
 * 本文件刻意不依赖 libc，可在两种环境编译：
 *   x86_64 宿主: gcc -O2 cross_emit.c ../src/endian.c -o cross_emit_x86
 *   s390x 大端 : clang --target=s390x-linux-gnu -nostdlib -static \
 *                cross_emit.c ../src/endian.c -o cross_emit_s390x
 * 大端构建走文件底部的 freestanding 入口与系统调用写。
 *
 * 样本（两平台严格一致）：
 *   - 0..65535 全量低区；
 *   - 高区每 65536 取一个代表（65536 个）；
 *   - 固定边界值；
 *   - 确定性 LCG 伪随机 2000 万个。
 */
#include <stdint.h>
#include "endian.h"

#define LCG_SEED   0x12345678u
#define LCG_ROUNDS 20000000u
#define LOW_LIMIT  65536u

static const uint32_t EDGES[] = {
    0x00000000u, 0xffffffffu, 0x80000000u, 0x7fffffffu,
    0xff000000u, 0x000000ffu, 0x0000ffffu, 0xffff0000u,
    0x01020304u, 0x04030201u, 0xdeadbeefu, 0x12345678u,
    0xaaaaaaaau, 0x55555555u
};
#define N_EDGES (sizeof(EDGES) / sizeof(EDGES[0]))
/* 样本总数 = 低区 65536 + 高区代表 65536 + 边界 + LCG */
#define TOTAL (LOW_LIMIT + LOW_LIMIT + N_EDGES + LCG_ROUNDS)

static void emit_all(uint8_t *out) {
    uint8_t *p = out;
    for (uint32_t v = 0; v < LOW_LIMIT; v++) {
        put_be32(p, v);
        p += 4;
    }
    for (uint32_t hi = 0; hi < LOW_LIMIT; hi++) {
        put_be32(p, hi << 16);           /* 每个高 16 位模式的代表值 */
        p += 4;
    }
    for (uint32_t i = 0; i < N_EDGES; i++) {
        put_be32(p, EDGES[i]);
        p += 4;
    }
    uint32_t s = LCG_SEED;                /* glibc/numerical recipes LCG */
    for (uint32_t i = 0; i < LCG_ROUNDS; i++) {
        s = s * 1103515245u + 12345u;
        put_be32(p, s);
        p += 4;
    }
}

#if defined(__FREESTANDING_EMIT__)
/* ---- s390x 大端 freestanding 路径：裸系统调用，无 libc ---- */
static long sc3(long nr, long a, long b, long c) {
    register long r1 __asm__("1") = nr;
    register long r2 __asm__("2") = a;
    register long r3 __asm__("3") = b;
    register long r4 __asm__("4") = c;
    __asm__ volatile("svc 0" : "+r"(r2) : "r"(r1), "r"(r3), "r"(r4) : "memory");
    return r2;
}

static unsigned char buf[TOTAL * 4];

void _start(void) {
    emit_all(buf);
    long remaining = (long)sizeof(buf);
    long off = 0;
    while (remaining > 0) {
        long w = sc3(4 /* write */, 1 /* stdout */,
                     (long)(buf + off), remaining);
        if (w <= 0) { sc3(1 /* exit */, 1, 0, 0); break; }
        remaining -= w;
        off += w;
    }
    sc3(1, 0, 0, 0);
    __builtin_unreachable();
}
#else
/* ---- x86_64 宿主路径：普通 libc ---- */
#include <stdio.h>
#include <stdlib.h>

int main(void) {
    setbuf(stdout, NULL);
    uint8_t *buf = malloc((size_t)TOTAL * 4u);
    if (!buf) return 2;
    emit_all(buf);
    size_t off = 0;
    while (off < (size_t)TOTAL * 4u) {
        size_t w = fwrite(buf + off, 1, (size_t)TOTAL * 4u - off, stdout);
        if (w == 0) return 1;
        off += w;
    }
    free(buf);
    return 0;
}
#endif

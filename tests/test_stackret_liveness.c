/*
 * 验收 1/4：返回之后的存活性检查。
 * make_buf 在独立函数里被调用，返回后用深栈调用覆盖其旧栈帧，
 * 再通过调用方缓冲读取——内容必须逐字节保持。O0/O2 行为一致。
 */
#include <stdio.h>
#include <string.h>
#include "stackret.h"

#define FAIL(msg) do { printf("LIVENESS FAIL: %s\n", msg); return 1; } while (0)

/* 用足够深的调用把整段栈空间刷成固定图案 */
static void clobber_stack(int depth) {
    char frame[256];
    memset(frame, (int)('Z' - (depth & 1)), sizeof frame);
    if (depth > 0) clobber_stack(depth - 1);
    /* 阻止编译器把填充整体优化掉 */
    if (frame[0] == '\x01') printf("%c", frame[0]);
}

/* 模拟原缺陷场景里“另一个函数返回缓冲”的边界 */
static char *build_in_subfunc(char *out, size_t cap, int n, size_t *written) {
    *written = make_buf(out, cap, n);
    return out;
}

int main(void) {
    setbuf(stdout, NULL);

    for (int round = 0; round < 200; round++) {
        char buf[64];
        size_t w;
        char *p = build_in_subfunc(buf, sizeof buf, 8, &w);
        if (p != buf) FAIL("returned address is not the caller buffer");
        if (w != 8) FAIL("wrong written length");

        clobber_stack(12);

        /* 原缺陷的症状：优化下首字节被算成 0，这里必须稳定为 'a' */
        if (p[0] != 'a' || p[7] != 'h') FAIL("content lost after stack clobber");
        if (p[8] != '\0') FAIL("terminator lost after stack clobber");
        if (strcmp(p, "abcdefgh") != 0) FAIL("full content mismatch after clobber");
    }

    /* 长缓冲（上限）也必须存活 */
    char big[64];
    size_t w = make_buf(big, sizeof big, 63);
    if (w != 63) FAIL("cap-fill length wrong");
    clobber_stack(12);
    for (size_t i = 0; i < 63; i++) {
        if (big[i] != (char)('a' + (int)(i % 26))) FAIL("cap-fill content mismatch");
    }
    if (big[63] != '\0') FAIL("cap-fill terminator wrong");

    printf("LIVENESS PASS: buffer readable and intact after return, 200 rounds\n");
    return 0;
}

/*
 * 附：旧实现（memcpy 直接拷整数内存布局）跨架构行为演示。
 * 同一组值 0x01020304 / 0xdeadbeef / 0x12345678：
 *   小端 x86_64 写出 04 03 02 01 ef be ad de 78 56 34 12（且本地往返即坏）
 *   大端 s390x  写出 01 02 03 04 de ad be ef 12 34 56 78（恰好等于协议序）
 * 两端字节不一致 —— 这就是“换一台大端机器写同样的值就露”。
 * 本文件只用于演示根因，不参与验收判定。
 */
#include <stdint.h>

void old_put_be32(uint8_t *out, uint32_t v) {
    __builtin_memcpy(out, &v, 4);
}

uint32_t old_get_be32(const uint8_t *in) {
    return ((uint32_t)in[0] << 24) | ((uint32_t)in[1] << 16) |
           ((uint32_t)in[2] << 8)  | (uint32_t)in[3];
}

#if defined(__FREESTANDING_EMIT__)
static long sc3(long nr, long a, long b, long c) {
    register long r1 __asm__("1") = nr;
    register long r2 __asm__("2") = a;
    register long r3 __asm__("3") = b;
    register long r4 __asm__("4") = c;
    __asm__ volatile("svc 0" : "+r"(r2) : "r"(r1), "r"(r3), "r"(r4) : "memory");
    return r2;
}
static unsigned char out[16];

void _start(void) {
    uint32_t vals[3] = {0x01020304u, 0xdeadbeefu, 0x12345678u};
    for (int i = 0; i < 3; i++) old_put_be32(out + i * 4, vals[i]);
    long n = 12, off = 0;
    while (n > 0) {
        long w = sc3(4, 1, (long)(out + off), n);
        n -= w;
        off += w;
    }
    sc3(1, 0, 0, 0);
    __builtin_unreachable();
}
#else
#include <stdio.h>

int main(void) {
    setbuf(stdout, NULL);
    uint32_t vals[3] = {0x01020304u, 0xdeadbeefu, 0x12345678u};
    for (int i = 0; i < 3; i++) {
        uint8_t b[4];
        old_put_be32(b, vals[i]);
        printf("old put 0x%08x -> %02x %02x %02x %02x  get-back=0x%08x %s\n",
               vals[i], b[0], b[1], b[2], b[3], old_get_be32(b),
               old_get_be32(b) == vals[i] ? "roundtrip-OK" : "ROUNDTRIP-BROKEN");
    }
    return 0;
}
#endif

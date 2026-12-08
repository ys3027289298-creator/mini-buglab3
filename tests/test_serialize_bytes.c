#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "serialize.h"

/* 字节数与协议表比对：序列化输出的长度必须正好是协议规定的 16 字节，
 * 且每个字段落在协议表的偏移上；填充字节（tag 与 a 之间的 3 字节）必须为 0。
 * 这份结果单独输出，不与往返、对齐、分位数合并。 */
int main(void) {
    setbuf(stdout, NULL);
    int failures = 0;

    uint8_t wire[BIG_PROTO_BYTES + 8];
    memset(wire, 0xEE, sizeof wire);      /* 哨兵：越过 16 字节就会被看到 */

    big_t v = { 'T', (int)0xDEADBEEFu, (long)0x0123456789ABCDEFL };
    size_t n = big_pack(&v, wire);

    printf("serialize-bytes: pack-len=%zu proto-len=%u %s\n",
           n, BIG_PROTO_BYTES, n == BIG_PROTO_BYTES ? "ok" : "FAIL");
    if (n != BIG_PROTO_BYTES) failures++;

    printf("serialize-bytes: wire=");
    for (size_t i = 0; i < n; i++) printf("%02x", wire[i]);
    printf("\n");

    /* 协议表规定的固定偏移：tag=0, a=4, b=8。
     * 生产代码的偏移由编译器给，这里是独立的协议期望值，用来比对。 */
    const size_t spec_off[SER_FIELD_COUNT] = { 0u, 4u, 8u };

    for (size_t i = 0; i < SER_FIELD_COUNT; i++) {
        if (ser_fields[i].offset != spec_off[i]) {
            printf("serialize-bytes: %s offset drift: compiler=%zu protocol=%zu FAIL\n",
                   ser_fields[i].name, ser_fields[i].offset, spec_off[i]);
            failures++;
        }
    }

    /* 抓包金标：这是协议表规定的整条线格式，独立于任何 offsetof 结果。
     * 线上抓到的字节与此不一致即为缺陷。 */
    static const uint8_t golden[BIG_PROTO_BYTES] = {
        'T', 0x00, 0x00, 0x00,              /* tag + 三个填充字节 */
        0xEF, 0xBE, 0xAD, 0xDE,            /* a，小端 */
        0xEF, 0xCD, 0xAB, 0x89, 0x67, 0x45, 0x23, 0x01  /* b，小端 */
    };
    if (memcmp(wire, golden, BIG_PROTO_BYTES) != 0) {
        printf("serialize-bytes: golden mismatch FAIL\n"); failures++;
    } else {
        printf("serialize-bytes: golden match ok\n");
    }

    /* 逐字节对协议表：0 号是 tag；a 在 offsetof(a)；b 在 offsetof(b) */
    if (wire[offsetof(big_t, tag)] != (uint8_t)v.tag) {
        printf("serialize-bytes: tag offset mismatch\n"); failures++;
    }
    if (wire[offsetof(big_t, a)]     != 0xEF ||
        wire[offsetof(big_t, a) + 1] != 0xBE ||
        wire[offsetof(big_t, a) + 2] != 0xAD ||
        wire[offsetof(big_t, a) + 3] != 0xDE) {
        printf("serialize-bytes: a offset mismatch\n"); failures++;
    }
    if (wire[offsetof(big_t, b)]     != 0xEF ||
        wire[offsetof(big_t, b) + 7] != 0x01) {
        printf("serialize-bytes: b offset mismatch\n"); failures++;
    }

    /* tag 与 a 之间、结构体尾部若有填充字节，必须是 0 */
    for (size_t i = offsetof(big_t, tag) + 1; i < offsetof(big_t, a); i++) {
        if (wire[i] != 0) { printf("serialize-bytes: pad byte %zu not zero\n", i); failures++; }
    }
    /* 越过协议长度之外的哨兵必须原样 */
    for (size_t i = BIG_PROTO_BYTES; i < BIG_PROTO_BYTES + 8; i++) {
        if (wire[i] != 0xEE) { printf("serialize-bytes: overrun at %zu\n", i); failures++; }
    }

    printf("serialize-bytes: %s (%d failures)\n", failures ? "FAIL" : "ok", failures);
    return failures ? 1 : 0;
}

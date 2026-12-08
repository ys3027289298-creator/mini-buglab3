#include "serialize.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* 协议表还规定了各字段的宽度，编译期一起钉住 */
_Static_assert(sizeof(char) == 1, "protocol: tag must be 1 byte");
_Static_assert(sizeof(int) == 4,  "protocol: a must be 4 bytes");
_Static_assert(sizeof(long) == 8, "protocol: b must be 8 bytes");

#define FIELD_SIZE(t, m) sizeof(((t *)0)->m)

const ser_field_t ser_fields[SER_FIELD_COUNT] = {
    { "tag", offsetof(big_t, tag), FIELD_SIZE(big_t, tag), _Alignof(char) },
    { "a",   offsetof(big_t, a),   FIELD_SIZE(big_t, a),   _Alignof(int)  },
    { "b",   offsetof(big_t, b),   FIELD_SIZE(big_t, b),   _Alignof(long) },
};

static void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint32_t get_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void put_le64(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)((v >> (8 * i)) & 0xFFu);
}

static uint64_t get_le64(const uint8_t *p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v |= (uint64_t)p[i] << (8 * i);
    return v;
}

size_t big_pack(const big_t *rec, uint8_t out[BIG_PROTO_BYTES]) {
    /* 整块先清零：结构体里字段间的填充字节不进入线格式 */
    memset(out, 0, BIG_PROTO_BYTES);

    /* 每个字段只写进它自己的 offsetof 位置，绝不落到填充字节上 */
    out[offsetof(big_t, tag)] = (uint8_t)rec->tag;
    put_le32(out + offsetof(big_t, a), (uint32_t)rec->a);
    put_le64(out + offsetof(big_t, b), (uint64_t)rec->b);
    return BIG_PROTO_BYTES;
}

void big_unpack(big_t *rec, const uint8_t in[BIG_PROTO_BYTES]) {
    rec->tag = (char)in[offsetof(big_t, tag)];
    rec->a = (int)(int32_t)get_le32(in + offsetof(big_t, a));
    rec->b = (long)(int64_t)get_le64(in + offsetof(big_t, b));
}

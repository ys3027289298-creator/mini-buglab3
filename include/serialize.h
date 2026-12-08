#ifndef SERIALIZE_H
#define SERIALIZE_H

#include <stddef.h>
#include <stdint.h>
#include "offsetof2.h"

/* 协议字段表的一项：偏移、宽度、对齐全部由编译器给出。
 * 表里不存任何手算的偏移常量。 */
typedef struct {
    const char *name;
    size_t      offset;   /* offsetof(big_t, ...) */
    size_t      size;     /* sizeof 字段 */
    size_t      align;    /* 该字段类型要求的对齐 */
} ser_field_t;

#define SER_FIELD_COUNT 3u
extern const ser_field_t ser_fields[SER_FIELD_COUNT];

/* 把 big_t 按协议表写成 BIG_PROTO_BYTES 字节，返回实际写入的字节数。
 * 字段之间的填充字节固定写 0，字段本身写在 offsetof 给出的位置。 */
size_t big_pack(const big_t *rec, uint8_t out[BIG_PROTO_BYTES]);

/* 从 BIG_PROTO_BYTES 字节还原出全部字段。 */
void big_unpack(big_t *rec, const uint8_t in[BIG_PROTO_BYTES]);

#endif

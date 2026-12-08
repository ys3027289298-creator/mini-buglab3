#ifndef HDR8_H
#define HDR8_H

#include <stdint.h>

/*
 * 帧头字节 —— 协议线格式（固定 1 字节，与平台、编译器、位域内存排布无关）：
 *
 *      bit  7  6  5  4 |  3  2  1  0
 *           [ version 4 ] | [ type 4 ]
 *
 *   version : 高半字节 (bits 7..4)，合法值域 0..15
 *   type    : 低半字节 (bits 3..0)，合法值域 0..15
 *
 * 旧实现用 struct { uint8_t ver:4; uint8_t type:4; } 的内存布局拆包：
 * 先声明的字段落在高位还是低位由 ABI / 编译器决定（小端 GCC 先声明者占
 * 低半字节，大端 GCC 先声明者占高半字节），而拼装用的是显式移位
 * (ver<<4)|type，于是同一字节在两个平台上解出的字段互相对调。
 *
 * 现在头文件不提供任何位域结构体；拼装与拆解两个方向都只做显式移位和
 * 掩码，移位量是编译期常量、操作数为无符号类型，因此在所有平台上一致。
 */

#define HDR8_BITS_PER_FIELD 4u
#define HDR8_FIELD_MAX      ((1u << HDR8_BITS_PER_FIELD) - 1u) /* 15 */

#define HDR8_VER_SHIFT      4u
#define HDR8_TYPE_SHIFT     0u

#define HDR8_VER_MASK       (HDR8_FIELD_MAX << HDR8_VER_SHIFT) /* 0xF0 */
#define HDR8_TYPE_MASK      (HDR8_FIELD_MAX << HDR8_TYPE_SHIFT) /* 0x0F */

_Static_assert(HDR8_FIELD_MAX == 0x0Fu, "each hdr8 field is 4 bits");
_Static_assert(HDR8_VER_MASK == 0xF0u, "version occupies the high nibble");
_Static_assert(HDR8_TYPE_MASK == 0x0Fu, "type occupies the low nibble");

typedef enum {
    HDR8_OK = 0,         /* 拼装 / 拆解成功 */
    HDR8_ERR_RANGE = 1,  /* ver 或 type 超出 4 位值域（>15），已拒绝 */
    HDR8_ERR_ARG = 2     /* 输出指针为空 */
} hdr8_status_t;

/*
 * 服务端拼装帧头：把 (ver, type) 按协议线格式写入 *out。
 * 任一字段大于 HDR8_FIELD_MAX 时返回 HDR8_ERR_RANGE，且不修改 *out ——
 * 既不截断，也不会溢出到相邻半字节（相邻字段）。
 */
hdr8_status_t hdr8_pack(unsigned ver, unsigned type, uint8_t *out);

/*
 * 拆解帧头：从协议字节 b 取出 version（高半字节）与 type（低半字节）。
 * 单字节的两个半字节天然落在 0..15 内，因此除空指针外不会失败。
 */
hdr8_status_t hdr8_unpack(uint8_t b, unsigned *ver, unsigned *type);

#endif /* HDR8_H */

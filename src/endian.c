#include "endian.h"

/*
 * 帧头四字节按网络序（大端）编解码。
 * 读和写走同一套规则：手工移位逐字节拼装，不引用整数的内存布局，
 * 因此无论机器是大端还是小端，写出来的字节流完全一致。
 * 字节布局（与协议表一致）：
 *   out[0] = 最高有效字节 (v >> 24)
 *   out[1] =          (v >> 16) & 0xff
 *   out[2] =          (v >> 8)  & 0xff
 *   out[3] = 最低有效字节 v       & 0xff
 */
void put_be32(uint8_t *out, uint32_t v) {
    out[0] = (uint8_t)(v >> 24);
    out[1] = (uint8_t)(v >> 16);
    out[2] = (uint8_t)(v >> 8);
    out[3] = (uint8_t)(v);
}

uint32_t get_be32(const uint8_t *in) {
    return ((uint32_t)in[0] << 24) | ((uint32_t)in[1] << 16) |
           ((uint32_t)in[2] << 8)  | (uint32_t)in[3];
}
